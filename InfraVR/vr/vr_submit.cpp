#include "vr_session.h"

#include "../core/log.h"
#include "../engine/game.h"
#include "../engine/source_materials.h"
#include "../hooks/hooks_manager.h"
#include "../render/calibration_overlay.h"
#include "../render/d3d9_proxy.h"
#include "../render/d3d9_proxy_internal.h"
#include "../render/subtitles_overlay.h"

#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace
{
	bool   s_MenuRepositionedWithValidPose = false;
	Vector s_LastMenuHmdPos{ 0.0f, 0.0f, 0.0f };

	void LogOpenVrErrorThrottled(std::atomic<unsigned long long>& lastLogMs, const char* what, int errCode)
	{
		const unsigned long long nowMs = GetTickCount64();
		unsigned long long prev = lastLogMs.load(std::memory_order_relaxed);
		if (nowMs - prev >= 5000ULL &&
			lastLogMs.compare_exchange_strong(prev, nowMs, std::memory_order_acq_rel))
		{
			VRLog::Warn("OpenVR %s failed (error %d).", what, errCode);
		}
	}
}

void VR::RenderThreadPresent(bool eyesRendered)
{
	if (!m_IsInitialized.load(std::memory_order_acquire) || !m_Game || !m_Game->m_Initialized.load(std::memory_order_acquire))
		return;

	m_RenderThreadId.store(GetCurrentThreadId(), std::memory_order_release);

	const unsigned long mainTid = m_MainThreadId.load(std::memory_order_acquire);
	const unsigned long long nowMs = GetTickCount64();
	const unsigned long long lastRvMs = m_LastRenderViewTickMs.load(std::memory_order_acquire);
	if (!eyesRendered && !IsQueuedRendering() && mainTid != 0 && mainTid == GetCurrentThreadId() &&
		(lastRvMs == 0ULL || (nowMs - lastRvMs) > 30ULL) &&
		(nowMs - m_LastMainUpdateTickMs.load(std::memory_order_relaxed)) > 4ULL)
	{
		MainThreadUpdate();
	}

	VRFrameData frame;
	VRFrameData lastSubmittedCopy;
	bool renderedNewFrame = false;
	{
		std::lock_guard<std::mutex> lock(m_FrameMutex);
		if (eyesRendered && !m_PendingFrames.empty())
		{
			frame = m_PendingFrames.front();
			m_PendingFrames.pop_front();
			renderedNewFrame = true;
			if (frame.hmdPoseValid)
				m_LastSubmittedFrame = frame;
		}
		lastSubmittedCopy = m_LastSubmittedFrame;
	}

	{
		VRPerf::ScopedTimer perfSubmit(VRPerf::SubmitAndWait);
		SubmitVRTextures(renderedNewFrame, frame, lastSubmittedCopy);

		vr::IVRCompositor* pCompositor = vr::VRCompositor();
		if (pCompositor)
		{
			// Zero-initialize poses and verify WaitGetPoses succeeds before overwriting m_RenderPoses.
			vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount]{};
			const vr::EVRCompositorError waitErr = pCompositor->WaitGetPoses(poses, vr::k_unMaxTrackedDeviceCount, nullptr, 0);

			if (waitErr == vr::VRCompositorError_None)
			{
				std::lock_guard<std::mutex> lock(m_RenderPosesMutex);
				std::memcpy(m_RenderPoses, poses, sizeof(m_RenderPoses));
			}
			else
			{
				static bool s_LoggedWaitErr = false;
				if (!s_LoggedWaitErr)
				{
					s_LoggedWaitErr = true;
					VRLog::Warn("IVRCompositor::WaitGetPoses returned error %d.", static_cast<int>(waitErr));
				}
			}
		}
	}
}

void VR::CreateVRTextures()
{
	int windowWidth = 0, windowHeight = 0;
	if (IMatRenderContext* rndrContext = m_Game->m_MaterialSystem->GetRenderContext())
	{
		rndrContext->GetWindowSize(windowWidth, windowHeight);
		rndrContext->Release();
	}

	uint32_t currentAA = 8u;
	{
		std::lock_guard<std::mutex> cfgLock(m_ConfigMutex);
		m_AntiAliasingLocked = m_AntiAliasing;
		m_HasLockedAntiAliasing = true;
		currentAA = m_AntiAliasing;
	}

	VRLog::Info("Creating VR eye targets (%ux%u, MSAA %ux).", m_RenderWidth, m_RenderHeight, currentAA);

	{
		ScopedMaterialSystemLock matLock(m_Game->m_MaterialSystem);
		m_Game->m_MaterialSystem->isGameRunning = false;
		m_Game->m_MaterialSystem->BeginRenderTargetAllocation();
		m_Game->m_MaterialSystem->isGameRunning = true;

		m_CreatingTextureID.store(Texture_LeftEye, std::memory_order_release);
		m_LeftEyeTexture = m_Game->m_MaterialSystem->CreateNamedRenderTargetTextureEx(
			"leftEye0", m_RenderWidth, m_RenderHeight, RT_SIZE_NO_CHANGE,
			m_Game->m_MaterialSystem->GetBackBufferFormat(), MATERIAL_RT_DEPTH_SEPARATE, TEXTUREFLAGS_NOMIP);

		m_CreatingTextureID.store(Texture_RightEye, std::memory_order_release);
		m_RightEyeTexture = m_Game->m_MaterialSystem->CreateNamedRenderTargetTextureEx(
			"rightEye0", m_RenderWidth, m_RenderHeight, RT_SIZE_NO_CHANGE,
			m_Game->m_MaterialSystem->GetBackBufferFormat(), MATERIAL_RT_DEPTH_SEPARATE, TEXTUREFLAGS_NOMIP);

		m_CreatingTextureID.store(Texture_Blank, std::memory_order_release);
		m_BlankTexture = m_Game->m_MaterialSystem->CreateNamedRenderTargetTextureEx(
			"blankTexture", m_RenderWidth, m_RenderHeight, RT_SIZE_NO_CHANGE,
			m_Game->m_MaterialSystem->GetBackBufferFormat(), MATERIAL_RT_DEPTH_SHARED, TEXTUREFLAGS_NOMIP);

		if (m_SubtitlesOverlayHandle != vr::k_ulOverlayHandleInvalid)
		{
			m_CreatingTextureID.store(Texture_Subtitles, std::memory_order_release);
			m_SubtitlesTexture = m_Game->m_MaterialSystem->CreateNamedRenderTargetTextureEx(
				"vrSubtitles",
				InfraRender::SubtitlesOverlay::kTexWidth,
				InfraRender::SubtitlesOverlay::kTexHeight,
				RT_SIZE_NO_CHANGE,
				IMAGE_FORMAT_RGBA8888,
				MATERIAL_RT_DEPTH_NONE,
				TEXTUREFLAGS_CLAMPS | TEXTUREFLAGS_CLAMPT | TEXTUREFLAGS_NOMIP);
		}

		m_CreatingTextureID.store(Texture_None, std::memory_order_release);
		if (m_LeftEyeTexture)
			Hooks::InstallTextureDownloadHook(m_LeftEyeTexture);
		m_Game->m_MaterialSystem->EndRenderTargetAllocation();
	}

	IDirect3DSurface9* leftSurf = nullptr;
	IDirect3DSurface9* rightSurf = nullptr;
	{
		std::lock_guard<std::mutex> vrLock(D3D9ProxyInternal::GetVrSurfaceMutex());
		leftSurf = m_D9LeftEyeSurface;
		rightSurf = m_D9RightEyeSurface;
		const bool created = (m_LeftEyeTexture != nullptr && m_RightEyeTexture != nullptr &&
		                      leftSurf != nullptr && rightSurf != nullptr);
		m_CreatedVRTextures.store(created, std::memory_order_release);
	}
	if (!m_CreatedVRTextures.load(std::memory_order_acquire))
		VRLog::Error("VR eye render target allocation incomplete (LTex=%p RTex=%p LSurf=%p RSurf=%p).",
			m_LeftEyeTexture, m_RightEyeTexture, leftSurf, rightSurf);

	if (auto bridge = D3D9Proxy::AcquireActiveBridge())
		bridge->WaitDeviceIdle();
}

void VR::SubmitVRTextures(bool renderedNewFrame, const VRFrameData& frame, const VRFrameData& lastSubmittedFrame)
{
	D3D9Proxy::BridgeLease bridge = D3D9Proxy::AcquireActiveBridge();
	if (!bridge)
		return;

	m_RenderedNewFrame.store(renderedNewFrame, std::memory_order_release);

	bool hasEyeSurfaces = false;
	bool hasValidVkInitially = false;
	ComPtr<IDirect3DTexture9> subRawTex;
	{
		std::lock_guard<std::mutex> vrLock(D3D9ProxyInternal::GetVrSurfaceMutex());
		hasEyeSurfaces = (m_D9LeftEyeSurface != nullptr && m_D9RightEyeSurface != nullptr);
		hasValidVkInitially = m_VKLeftEye.IsValidVulkan() && m_VKRightEye.IsValidVulkan();
		subRawTex = m_D9SubtitlesRawTexture;
	}
	bool hasValidEyeTextures = false;

	static bool s_HasRenderedFirstVRFrame = false;
	if (!hasEyeSurfaces)
		s_HasRenderedFirstVRFrame = false;
	else if (renderedNewFrame && hasValidVkInitially)
		s_HasRenderedFirstVRFrame = true;

	const VRRenderSnapshot snap = ReadRenderSnapshot();
	const bool inActiveGameplay = snap.inActiveGameplay;
	const bool conVisible = snap.conVisible;
	const unsigned long long lastRvMs = m_LastRenderViewTickMs.load(std::memory_order_acquire);
	const bool noRecent3DView = !renderedNewFrame && (lastRvMs == 0 || (GetTickCount64() - lastRvMs) > 350ULL);
	bool showMenuOverlay = (!s_HasRenderedFirstVRFrame && !renderedNewFrame) ||
	                       noRecent3DView ||
	                       snap.subMenuVisible ||
	                       snap.computer2DOverlay ||
	                       (!inActiveGameplay && conVisible);

	const bool splashReady = m_SplashController.IsActive() && s_HasRenderedFirstVRFrame;
	if (splashReady && !snap.subMenuVisible && !snap.computer2DOverlay && !conVisible)
		showMenuOverlay = false;

	vr::IVROverlay* pOverlay = vr::VROverlay();
	vr::IVRCompositor* pCompositor = vr::VRCompositor();

	// Gate submitEyes on hasEyeSurfaces (not IsValidVulkan) so PrepareSurfaceForSubmit can recover invalid handles.
	const bool submitEyes = (pCompositor != nullptr) && (!noRecent3DView || splashReady) && (renderedNewFrame || s_HasRenderedFirstVRFrame) && hasEyeSurfaces;

	ComPtr<IDirect3DSurface9> rawBackBuffer;
	ComPtr<IDirect3DSurface9> resolvedSubtitlesSurf;
	ComPtr<IDirect3DSurface9> calGpuSurf;
	ComPtr<IDirect3DSurface9> preparedLeftSurf;
	ComPtr<IDirect3DSurface9> preparedRightSurf;
	ComPtr<IDirect3DSurface9> preparedBlankSurf;
	SharedTextureHolder leftHolder{};
	SharedTextureHolder rightHolder{};
	SharedTextureHolder blankHolder{};
	SharedTextureHolder backBufferHolder{};
	SharedTextureHolder subHolder{};
	SharedTextureHolder calHolder{};
	bool preparedBackBuffer = false;
	bool preparedLeft = false;
	bool preparedRight = false;
	bool preparedBlank = false;
	bool preparedSubtitles = false;
	bool preparedCalOverlay = false;
	bool showSubtitlesOverlay = false;
	InfraRender::CalibrationOverlay::RenderFrameState calState{};
	static bool s_HasSubDir = false;
	vr::HmdMatrix34_t subtitlesTransform{};

	if (m_SubtitlesOverlayHandle != vr::k_ulOverlayHandleInvalid &&
	    subRawTex && bridge->GetRawDevice() && inActiveGameplay && !showMenuOverlay &&
	    InfraRender::SubtitlesOverlay::HasVisibleCaptions())
	{
		bridge->FlushRenderingCommands();
		bool hasCaptions = false;
		resolvedSubtitlesSurf.Attach(InfraRender::SubtitlesOverlay::ProcessAlphaOnRenderThread(
			bridge->GetRawDevice(), subRawTex.Get(), hasCaptions));
		if (hasCaptions && resolvedSubtitlesSurf)
		{
			preparedSubtitles = bridge->PrepareSurfaceForSubmit(resolvedSubtitlesSurf.Get(), subHolder);
		}
		if (hasCaptions && resolvedSubtitlesSurf && preparedSubtitles && subHolder.IsValidVulkan())
		{
			showSubtitlesOverlay = true;
			vr::TrackedDevicePose_t subHmdPose{};
			{
				std::lock_guard<std::mutex> lock(m_RenderPosesMutex);
				subHmdPose = m_RenderPoses[vr::k_unTrackedDeviceIndex_Hmd];
			}
			static Vector s_SubSmoothedDir{ 0.0f, 0.0f, -1.0f };
			static auto   s_SubPrevTime = std::chrono::steady_clock::now();
			const auto subNow = std::chrono::steady_clock::now();
			const float subDt = std::clamp(std::chrono::duration<float>(subNow - s_SubPrevTime).count(), 0.001f, 0.1f);
			s_SubPrevTime = subNow;

			const bool subPoseOk = subHmdPose.bPoseIsValid && IsFiniteHmdMatrix34(subHmdPose.mDeviceToAbsoluteTracking);
			const Vector hmdPos = subPoseOk
				? Vector{ subHmdPose.mDeviceToAbsoluteTracking.m[0][3], subHmdPose.mDeviceToAbsoluteTracking.m[1][3], subHmdPose.mDeviceToAbsoluteTracking.m[2][3] }
				: Vector{ 0.0f, 1.5f, 0.0f };
			Vector targetDir = subPoseOk
				? Vector{
					-subHmdPose.mDeviceToAbsoluteTracking.m[0][2],
					std::clamp(-subHmdPose.mDeviceToAbsoluteTracking.m[1][2], -0.45f, 0.45f),
					-subHmdPose.mDeviceToAbsoluteTracking.m[2][2] }
				: Vector{ 0.0f, 0.0f, -1.0f };
			if (!VRMath::IsFiniteVec(targetDir) || VectorLength(targetDir) < 0.001f)
				targetDir = Vector{ 0.0f, 0.0f, -1.0f };
			else
				VectorNormalize(targetDir);

			if (!s_HasSubDir || !VRMath::IsFiniteVec(s_SubSmoothedDir))
			{
				s_SubSmoothedDir = targetDir;
				s_HasSubDir = true;
			}
			else
			{
				const float alpha = 1.0f - std::exp(-subDt * 7.5f);
				s_SubSmoothedDir = s_SubSmoothedDir + (targetDir - s_SubSmoothedDir) * alpha;
				if (!VRMath::IsFiniteVec(s_SubSmoothedDir) || VectorLength(s_SubSmoothedDir) < 0.001f)
					s_SubSmoothedDir = targetDir;
				else
					VectorNormalize(s_SubSmoothedDir);
			}

			const Vector worldPos = hmdPos + (s_SubSmoothedDir * std::clamp(snap.subtitlesDistance, 0.5f, 3.0f)) +
			                        Vector{ 0.0f, std::clamp(snap.subtitlesHeight, -1.0f, 1.0f), 0.0f };
			subtitlesTransform = BuildOverlayBillboardTransform(worldPos, s_SubSmoothedDir);
		}
	}
	if (!showSubtitlesOverlay)
		s_HasSubDir = false;

	if (pOverlay && m_CalibrationOverlayHandle != vr::k_ulOverlayHandleInvalid && bridge->GetRawDevice())
	{
		calGpuSurf.Attach(InfraRender::CalibrationOverlay::PrepareGpuSurfaceOnRenderThread(
			bridge->GetRawDevice(), calState));
		if (calGpuSurf && calState.wantVisible)
		{
			bridge->FlushRenderingCommands();
			preparedCalOverlay = bridge->PrepareSurfaceForSubmit(calGpuSurf.Get(), calHolder);
		}
	}

	if (submitEyes)
	{
		{
			std::lock_guard<std::mutex> vrLock(D3D9ProxyInternal::GetVrSurfaceMutex());
			if (m_D9LeftEyeSurface && m_D9RightEyeSurface)
			{
				preparedLeftSurf = m_D9LeftEyeSurface;
				preparedRightSurf = m_D9RightEyeSurface;
				leftHolder = m_VKLeftEye;
				rightHolder = m_VKRightEye;
			}
		}
		if (preparedLeftSurf && preparedRightSurf)
		{
			preparedLeft = bridge->PrepareSurfaceForSubmit(preparedLeftSurf.Get(), leftHolder);
			preparedRight = preparedLeft && bridge->PrepareSurfaceForSubmit(preparedRightSurf.Get(), rightHolder);
			{
				std::lock_guard<std::mutex> vrLock(D3D9ProxyInternal::GetVrSurfaceMutex());
				if (m_D9LeftEyeSurface == preparedLeftSurf.Get())
					m_VKLeftEye = leftHolder;
				if (m_D9RightEyeSurface == preparedRightSurf.Get())
					m_VKRightEye = rightHolder;
			}
			hasValidEyeTextures = preparedLeft && preparedRight &&
				leftHolder.IsValidVulkan() &&
				rightHolder.IsValidVulkan();
			if (renderedNewFrame && hasValidEyeTextures)
				s_HasRenderedFirstVRFrame = true;
			else if (!hasValidEyeTextures)
				s_HasRenderedFirstVRFrame = false;
		}
	}
	if ((!submitEyes || !hasValidEyeTextures) && (pCompositor != nullptr))
	{
		{
			std::lock_guard<std::mutex> vrLock(D3D9ProxyInternal::GetVrSurfaceMutex());
			if (m_D9BlankSurface != nullptr)
			{
				preparedBlankSurf = m_D9BlankSurface;
				blankHolder = m_VKBlankTexture;
			}
		}
		if (preparedBlankSurf)
		{
			preparedBlank = bridge->PrepareSurfaceForSubmit(preparedBlankSurf.Get(), blankHolder);
			{
				std::lock_guard<std::mutex> vrLock(D3D9ProxyInternal::GetVrSurfaceMutex());
				if (m_D9BlankSurface == preparedBlankSurf.Get())
					m_VKBlankTexture = blankHolder;
			}
		}
	}

	const bool needBackBuffer = showMenuOverlay || ((pCompositor != nullptr) && !(submitEyes && hasValidEyeTextures) && !preparedBlank);
	if (needBackBuffer && bridge->GetRawDevice())
	{
		if (SUCCEEDED(bridge->GetRawDevice()->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &rawBackBuffer)) && rawBackBuffer)
		{
			preparedBackBuffer = bridge->PrepareSurfaceForSubmit(rawBackBuffer.Get(), backBufferHolder);
		}
	}

	if (showMenuOverlay)
	{
		vr::TrackedDevicePose_t hmdPose{};
		{
			std::lock_guard<std::mutex> lock(m_RenderPosesMutex);
			hmdPose = m_RenderPoses[vr::k_unTrackedDeviceIndex_Hmd];
		}

		const bool hmdPoseFinite = hmdPose.bPoseIsValid && IsFiniteHmdMatrix34(hmdPose.mDeviceToAbsoluteTracking);
		bool needReposition = m_RequestMenuOverlayReposition.exchange(false, std::memory_order_acq_rel);
		if (pOverlay && m_MainMenuHandle != vr::k_ulOverlayHandleInvalid)
		{
			if (!pOverlay->IsOverlayVisible(m_MainMenuHandle) || (!s_MenuRepositionedWithValidPose && hmdPoseFinite))
				needReposition = true;
		}

		if (hmdPoseFinite)
		{
			const Vector curPos = {
				hmdPose.mDeviceToAbsoluteTracking.m[0][3],
				hmdPose.mDeviceToAbsoluteTracking.m[1][3],
				hmdPose.mDeviceToAbsoluteTracking.m[2][3]
			};
			if (!VRMath::IsFiniteVec(s_LastMenuHmdPos) || VectorLength(curPos - s_LastMenuHmdPos) > 0.45f)
				needReposition = true;
		}

		if (needReposition)
			RepositionOverlays(hmdPose);
	}

	bridge->FlushRenderingCommands();

	// Perform any CPU-side raw overlay upload outside DXVK's Vulkan submission queue lock.
	bool calFallbackTexOk = false;
	if (pOverlay && m_CalibrationOverlayHandle != vr::k_ulOverlayHandleInvalid &&
		calState.wantVisible && calState.needTextureUpload &&
		!(preparedCalOverlay && calHolder.IsValidVulkan()))
	{
		calFallbackTexOk = InfraRender::CalibrationOverlay::FallbackUploadRaw(pOverlay, m_CalibrationOverlayHandle);
	}

	struct SubmissionQueueGuard
	{
		D3D9Proxy::Bridge* b;
		explicit SubmissionQueueGuard(D3D9Proxy::Bridge* bridgePtr) : b(bridgePtr) { b->LockSubmissionQueue(); }
		~SubmissionQueueGuard() { b->ReleaseSubmissionQueue(); }
		SubmissionQueueGuard(const SubmissionQueueGuard&) = delete;
		SubmissionQueueGuard& operator=(const SubmissionQueueGuard&) = delete;
	};

	vr::EVROverlayError menuOverlayErr = vr::VROverlayError_None;
	vr::EVROverlayError subOverlayErr = vr::VROverlayError_None;
	vr::EVROverlayError calOverlayErr = vr::VROverlayError_None;
	vr::EVRCompositorError submitErr = vr::VRCompositorError_None;
	const char* submitFailWhat = nullptr;
	bool didSubmitFrameToCompositor = false;
	bool calCommitShown = false;
	bool calCommitHidden = false;

	{
		SubmissionQueueGuard queueLock(bridge.Get());

		if (showMenuOverlay)
		{
			const int windowWidth = snap.windowW;
			const int windowHeight = snap.windowH;
			const uint32_t refW = (backBufferHolder.m_VulkanData.m_nWidth > 0)
				? backBufferHolder.m_VulkanData.m_nWidth
				: m_RenderWidth;
			const uint32_t refH = (backBufferHolder.m_VulkanData.m_nHeight > 0)
				? backBufferHolder.m_VulkanData.m_nHeight
				: m_RenderHeight;

			vr::VRTextureBounds_t bounds{ 0.0f, 0.0f, 1.0f, 1.0f };
			if (refW > 0 && refH > 0)
			{
				bounds.uMax = std::clamp(static_cast<float>(windowWidth) / static_cast<float>(refW), 0.1f, 1.0f);
				bounds.vMax = std::clamp(static_cast<float>(windowHeight) / static_cast<float>(refH), 0.1f, 1.0f);
			}

			if (preparedBackBuffer && backBufferHolder.IsValidVulkan())
			{
				if (pOverlay && m_MainMenuHandle != vr::k_ulOverlayHandleInvalid)
				{
					pOverlay->SetOverlayTexelAspect(m_MainMenuHandle, 1.0f);
					pOverlay->SetOverlayTextureBounds(m_MainMenuHandle, &bounds);
					menuOverlayErr = pOverlay->SetOverlayTexture(m_MainMenuHandle, &backBufferHolder.m_VRTexture);
					pOverlay->ShowOverlay(m_MainMenuHandle);
				}
			}
		}
		else
		{
			if (pOverlay && m_MainMenuHandle != vr::k_ulOverlayHandleInvalid && pOverlay->IsOverlayVisible(m_MainMenuHandle))
				pOverlay->HideOverlay(m_MainMenuHandle);
			s_MenuRepositionedWithValidPose = false;
		}

		if (pOverlay && m_SubtitlesOverlayHandle != vr::k_ulOverlayHandleInvalid)
		{
			if (showSubtitlesOverlay)
			{
				const vr::ETrackingUniverseOrigin subOrigin = pCompositor
					? pCompositor->GetTrackingSpace()
					: vr::TrackingUniverseStanding;
				pOverlay->SetOverlayTransformAbsolute(m_SubtitlesOverlayHandle, subOrigin, &subtitlesTransform);
				pOverlay->SetOverlayWidthInMeters(m_SubtitlesOverlayHandle, std::clamp(snap.subtitlesWidth, 0.3f, 2.5f));
				subOverlayErr = pOverlay->SetOverlayTexture(m_SubtitlesOverlayHandle, &subHolder.m_VRTexture);
				pOverlay->ShowOverlay(m_SubtitlesOverlayHandle);
			}
			else if (pOverlay->IsOverlayVisible(m_SubtitlesOverlayHandle))
			{
				pOverlay->HideOverlay(m_SubtitlesOverlayHandle);
			}
		}

		if (pOverlay && m_CalibrationOverlayHandle != vr::k_ulOverlayHandleInvalid)
		{
			if (calState.wantVisible)
			{
				if (calState.widthChanged || !calState.currentlyShown)
					pOverlay->SetOverlayWidthInMeters(m_CalibrationOverlayHandle, calState.widthM);
				if (calState.transformChanged || !calState.currentlyShown)
					pOverlay->SetOverlayTransformAbsolute(m_CalibrationOverlayHandle, calState.origin, &calState.transform);

				bool texOk = calState.hasSubmittedTexture;
				if (calState.needTextureUpload)
				{
					if (preparedCalOverlay && calHolder.IsValidVulkan())
					{
						calOverlayErr = pOverlay->SetOverlayTexture(m_CalibrationOverlayHandle, &calHolder.m_VRTexture);
						texOk = (calOverlayErr == vr::VROverlayError_None);
					}
					else
					{
						texOk = calFallbackTexOk;
					}
				}

				if (texOk)
				{
					if (!calState.currentlyShown)
						pOverlay->ShowOverlay(m_CalibrationOverlayHandle);
					if (calState.needTextureUpload || !calState.currentlyShown || calState.widthChanged || calState.transformChanged)
						calCommitShown = true;
				}
			}
			else if (calState.currentlyShown)
			{
				pOverlay->HideOverlay(m_CalibrationOverlayHandle);
				calCommitHidden = true;
			}
		}

		if (pCompositor)
		{
			auto recordSubmit = [&](vr::EVRCompositorError err, const char* label) {
				if (err != vr::VRCompositorError_None && submitErr == vr::VRCompositorError_None)
				{
					submitErr = err;
					submitFailWhat = label;
				}
			};
			if (submitEyes && hasValidEyeTextures)
			{
				const VRFrameData& poseFrame = renderedNewFrame ? frame : lastSubmittedFrame;
				if (poseFrame.hmdPoseValid && IsQueuedRendering())
				{
					vr::VRTextureWithPose_t leftTex{};
					vr::VRTextureWithPose_t rightTex{};
					static_cast<vr::Texture_t&>(leftTex) = leftHolder.m_VRTexture;
					static_cast<vr::Texture_t&>(rightTex) = rightHolder.m_VRTexture;
					leftTex.mDeviceToAbsoluteTracking = poseFrame.hmdPose;
					rightTex.mDeviceToAbsoluteTracking = poseFrame.hmdPose;
					recordSubmit(pCompositor->Submit(vr::Eye_Left, &leftTex, &(m_TextureBounds)[0], vr::Submit_TextureWithPose),
						"IVRCompositor::Submit(Left, WithPose)");
					recordSubmit(pCompositor->Submit(vr::Eye_Right, &rightTex, &(m_TextureBounds)[1], vr::Submit_TextureWithPose),
						"IVRCompositor::Submit(Right, WithPose)");
				}
				else
				{
					recordSubmit(pCompositor->Submit(vr::Eye_Left, &leftHolder.m_VRTexture, &(m_TextureBounds)[0], vr::Submit_Default),
						"IVRCompositor::Submit(Left)");
					recordSubmit(pCompositor->Submit(vr::Eye_Right, &rightHolder.m_VRTexture, &(m_TextureBounds)[1], vr::Submit_Default),
						"IVRCompositor::Submit(Right)");
				}
				m_RenderedNewFrame.store(false, std::memory_order_release);
				didSubmitFrameToCompositor = true;
			}
			else if (preparedBlank && blankHolder.IsValidVulkan())
			{
				recordSubmit(pCompositor->Submit(vr::Eye_Left, &blankHolder.m_VRTexture, &(m_TextureBounds)[0], vr::Submit_Default),
					"IVRCompositor::Submit(Left, Blank)");
				recordSubmit(pCompositor->Submit(vr::Eye_Right, &blankHolder.m_VRTexture, &(m_TextureBounds)[1], vr::Submit_Default),
					"IVRCompositor::Submit(Right, Blank)");
				didSubmitFrameToCompositor = true;
			}
			else if (preparedBackBuffer && backBufferHolder.IsValidVulkan())
			{
				recordSubmit(pCompositor->Submit(vr::Eye_Left, &backBufferHolder.m_VRTexture, nullptr, vr::Submit_Default),
					"IVRCompositor::Submit(Left, BackBuffer)");
				recordSubmit(pCompositor->Submit(vr::Eye_Right, &backBufferHolder.m_VRTexture, nullptr, vr::Submit_Default),
					"IVRCompositor::Submit(Right, BackBuffer)");
				didSubmitFrameToCompositor = true;
			}
		}
	}

	if (pCompositor && didSubmitFrameToCompositor)
		pCompositor->PostPresentHandoff();

	if (calCommitShown)
	{
		InfraRender::CalibrationOverlay::CommitRenderState(
			calState.uploadedGen, true, true, calState.widthM, calState.origin, calState.transform);
	}
	else if (calCommitHidden)
	{
		InfraRender::CalibrationOverlay::CommitHiddenState();
	}

	if (menuOverlayErr != vr::VROverlayError_None)
	{
		static std::atomic<unsigned long long> s_LastMenuOvErrMs{ 0ULL };
		LogOpenVrErrorThrottled(s_LastMenuOvErrMs, "IVROverlay::SetOverlayTexture(Menu)", static_cast<int>(menuOverlayErr));
	}
	if (subOverlayErr != vr::VROverlayError_None)
	{
		static std::atomic<unsigned long long> s_LastSubOvErrMs{ 0ULL };
		LogOpenVrErrorThrottled(s_LastSubOvErrMs, "IVROverlay::SetOverlayTexture(Subtitles)", static_cast<int>(subOverlayErr));
	}
	if (calOverlayErr != vr::VROverlayError_None)
	{
		static std::atomic<unsigned long long> s_LastCalOvErrMs{ 0ULL };
		LogOpenVrErrorThrottled(s_LastCalOvErrMs, "IVROverlay::SetOverlayTexture(Calibration)", static_cast<int>(calOverlayErr));
	}
	if (submitErr != vr::VRCompositorError_None && submitFailWhat)
	{
		static std::atomic<unsigned long long> s_LastSubmitErrMs{ 0ULL };
		LogOpenVrErrorThrottled(s_LastSubmitErrMs, submitFailWhat, static_cast<int>(submitErr));
	}

	bool restoreLeft = false;
	bool restoreRight = false;
	bool restoreBlank = false;
	{
		std::lock_guard<std::mutex> vrLock(D3D9ProxyInternal::GetVrSurfaceMutex());
		restoreLeft = preparedLeft && preparedLeftSurf && (m_D9LeftEyeSurface == preparedLeftSurf.Get());
		restoreRight = preparedRight && preparedRightSurf && (m_D9RightEyeSurface == preparedRightSurf.Get());
		restoreBlank = preparedBlank && preparedBlankSurf && (m_D9BlankSurface == preparedBlankSurf.Get());
	}
	if (restoreLeft)
		bridge->RestoreSurfaceAfterSubmit(preparedLeftSurf.Get(), leftHolder);
	if (restoreRight)
		bridge->RestoreSurfaceAfterSubmit(preparedRightSurf.Get(), rightHolder);
	if (restoreBlank)
		bridge->RestoreSurfaceAfterSubmit(preparedBlankSurf.Get(), blankHolder);
	if (preparedBackBuffer && rawBackBuffer)
		bridge->RestoreSurfaceAfterSubmit(rawBackBuffer.Get(), backBufferHolder);
	if (preparedSubtitles && resolvedSubtitlesSurf)
		bridge->RestoreSurfaceAfterSubmit(resolvedSubtitlesSurf.Get(), subHolder);
	if (preparedCalOverlay && calGpuSurf)
		bridge->RestoreSurfaceAfterSubmit(calGpuSurf.Get(), calHolder);
}

void VR::RepositionOverlays(const vr::TrackedDevicePose_t& hmdPose)
{
	const bool poseFinite = hmdPose.bPoseIsValid && IsFiniteHmdMatrix34(hmdPose.mDeviceToAbsoluteTracking);
	const vr::HmdMatrix34_t hmdMat = hmdPose.mDeviceToAbsoluteTracking;
	const Vector hmdPosition = poseFinite
		? Vector{ hmdMat.m[0][3], hmdMat.m[1][3], hmdMat.m[2][3] }
		: Vector{ 0.0f, 1.5f, 0.0f };
	Vector hmdForward = poseFinite
		? Vector{ -hmdMat.m[0][2], 0.0f, -hmdMat.m[2][2] }
		: Vector{ 0.0f, 0.0f, -1.0f };

	if (poseFinite)
	{
		s_MenuRepositionedWithValidPose = true;
		s_LastMenuHmdPos = hmdPosition;
	}

	vr::HmdMatrix34_t menuTransform = {
		1.0f, 0.0f, 0.0f, 0.0f,
		0.0f, 1.0f, 0.0f, 1.0f,
		0.0f, 0.0f, 1.0f, 1.0f
	};

	vr::IVRCompositor* pCompositor = vr::VRCompositor();
	if (!pCompositor)
		return;
	const vr::ETrackingUniverseOrigin trackingOrigin = pCompositor->GetTrackingSpace();

	hmdForward[1] = 0.0f;
	if (!VRMath::IsFiniteVec(hmdForward) || VectorLength(hmdForward) < 0.001f)
		hmdForward = { 0.0f, 0.0f, -1.0f };
	else
		VectorNormalize(hmdForward);

	const Vector menuNewPos = (hmdForward * 1.4f) + hmdPosition;
	menuTransform.m[0][3] = menuNewPos.x;
	menuTransform.m[1][3] = menuNewPos.y - 0.15f;
	menuTransform.m[2][3] = menuNewPos.z;

	const float hmdRotationRadians = poseFinite ? std::atan2(hmdMat.m[0][2], hmdMat.m[2][2]) : 0.0f;
	menuTransform.m[0][0] = std::cos(hmdRotationRadians);
	menuTransform.m[0][2] = std::sin(hmdRotationRadians);
	menuTransform.m[1][1] = 1.0f;
	menuTransform.m[2][0] = -std::sin(hmdRotationRadians);
	menuTransform.m[2][2] = std::cos(hmdRotationRadians);

	vr::IVROverlay* pOverlay = vr::VROverlay();
	if (pOverlay && m_MainMenuHandle != vr::k_ulOverlayHandleInvalid)
	{
		pOverlay->SetOverlayTransformAbsolute(m_MainMenuHandle, trackingOrigin, &menuTransform);
		pOverlay->SetOverlayWidthInMeters(m_MainMenuHandle, 1.6f);
	}
}
