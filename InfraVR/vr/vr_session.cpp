#include "vr_session.h"

#include "../audio/vr_audio.h"
#include "../core/log.h"
#include "../engine/cvar.h"
#include "../engine/game.h"
#include "../hooks/hooks_manager.h"
#include "../render/calibration_overlay.h"
#include "../render/d3d9_proxy.h"
#include "../render/d3d9_proxy_internal.h"
#include "../render/subtitles_overlay.h"
#include "../hands/vr_hands.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <string>

namespace VRInputInternal
{
	void ResetTransitionState(VR* vr, bool enteringMenu);
}

VR::VR(Game* game)
	: m_Game(game)
{
	VRLog::SetCurrentPhase("vr_session_ctor");

	m_System = D3D9Proxy::EnsureOpenVRInitialized();
	if (!m_System)
	{
		VRLog::Warn("OpenVR runtime unavailable; INFRA staying in 2D desktop flatscreen mode.");
		D3D9Proxy::SetFlatFallbackMode();
		return;
	}

	m_Input = vr::VRInput();
	m_AntiAliasing = 8;

	{
		const VRConfig earlyCfg = VRConfigUtil::GetEarlyOrGlobalConfig();
		m_MaxEyeResolution.store(
			static_cast<uint32_t>(std::clamp(earlyCfg.maxEyeResolution, 1280, 4096)),
			std::memory_order_release);
	}

	float renderScale = 1.0f;
	D3D9Proxy::GetConfiguredVRRenderTargetSize(&m_RenderWidth, &m_RenderHeight, &renderScale);
	m_RenderScale.store(renderScale, std::memory_order_release);
	if (m_RenderWidth == 0 || m_RenderHeight == 0)
		m_System->GetRecommendedRenderTargetSize(&m_RenderWidth, &m_RenderHeight);

	float l_left = 0.0f, l_right = 0.0f, l_top = 0.0f, l_bottom = 0.0f;
	m_System->GetProjectionRaw(vr::EVREye::Eye_Left, &l_left, &l_right, &l_top, &l_bottom);

	float r_left = 0.0f, r_right = 0.0f, r_top = 0.0f, r_bottom = 0.0f;
	m_System->GetProjectionRaw(vr::EVREye::Eye_Right, &r_left, &r_right, &r_top, &r_bottom);

	const bool rawProjFinite =
		ComputeProjectionBounds(
			l_left, l_right, l_top, l_bottom,
			r_left, r_right, r_top, r_bottom,
			m_TextureBounds, m_TanHalfFovX, m_TanHalfFovY);
	if (!rawProjFinite)
	{
		VRLog::Warn("OpenVR GetProjectionRaw returned invalid FOV; falling back to symmetric 90 deg.");
	}

	m_Aspect = m_TanHalfFovX / m_TanHalfFovY;
	m_Fov = 2.0f * std::atan(m_TanHalfFovX) * VRMath::kRadToDeg;

	InstallApplicationManifest("manifest.vrmanifest");
	SetActionManifest("action_manifest.json");

	ParseConfigFile();

	const ULONGLONG startWait = GetTickCount64();
	while (!D3D9Proxy::HasActiveBridge())
	{
		if (InfraVRStartup::IsShutdownRequested())
		{
			D3D9Proxy::SetFlatFallbackMode();
			return;
		}
		if (D3D9Proxy::IsFlatFallbackMode())
		{
			VRLog::Warn("D3D9 proxy entered 2D flatscreen fallback during VR setup.");
			D3D9Proxy::SetFlatFallbackMode();
			return;
		}
		if (GetTickCount64() - startWait > 30000ULL)
		{
			VRLog::Error("Timed out waiting for D3D9Proxy bridge after 30s; switching to 2D fallback.");
			D3D9Proxy::SetFlatFallbackMode();
			return;
		}
		Sleep(10);
	}

	m_Overlay = vr::VROverlay();
	if (m_Overlay)
	{
		const vr::EVROverlayError menuOvErr = m_Overlay->CreateOverlay("MenuOverlayKey", "MenuOverlay", &m_MainMenuHandle);
		if (menuOvErr != vr::VROverlayError_None || m_MainMenuHandle == vr::k_ulOverlayHandleInvalid)
		{
			VRLog::Warn("OpenVR CreateOverlay(MenuOverlayKey) failed (%d).", static_cast<int>(menuOvErr));
		}
		else
		{
			m_Overlay->SetOverlayInputMethod(m_MainMenuHandle, vr::VROverlayInputMethod_None);
			m_Overlay->SetOverlayFlag(m_MainMenuHandle, vr::VROverlayFlags_SendVRDiscreteScrollEvents, false);

			const vr::HmdVector2_t mouseScaleMenu = { static_cast<float>(m_RenderWidth), static_cast<float>(m_RenderHeight) };
			m_Overlay->SetOverlayCurvature(m_MainMenuHandle, 0.0f);
			m_Overlay->SetOverlayMouseScale(m_MainMenuHandle, &mouseScaleMenu);
		}

		{
			const vr::EVROverlayError subOvErr = m_Overlay->CreateOverlay("InfraVRSubtitlesKey", "InfraVRSubtitles", &m_SubtitlesOverlayHandle);
			if (subOvErr != vr::VROverlayError_None || m_SubtitlesOverlayHandle == vr::k_ulOverlayHandleInvalid)
			{
				VRLog::Warn("OpenVR CreateOverlay(InfraVRSubtitlesKey) failed (%d).", static_cast<int>(subOvErr));
			}
			else
			{
				m_Overlay->SetOverlayInputMethod(m_SubtitlesOverlayHandle, vr::VROverlayInputMethod_None);
				m_Overlay->SetOverlayCurvature(m_SubtitlesOverlayHandle, 0.08f);
				m_Overlay->SetOverlaySortOrder(m_SubtitlesOverlayHandle, 1u);
			}
		}

		{
			const vr::EVROverlayError calOvErr = m_Overlay->CreateOverlay(
				"InfraVRCalibrationStudioKey", "InfraVRCalibrationStudio", &m_CalibrationOverlayHandle);
			if (calOvErr != vr::VROverlayError_None || m_CalibrationOverlayHandle == vr::k_ulOverlayHandleInvalid)
			{
				VRLog::Warn("OpenVR CreateOverlay(InfraVRCalibrationStudioKey) failed (%d).", static_cast<int>(calOvErr));
			}
			else
			{
				m_Overlay->SetOverlayInputMethod(m_CalibrationOverlayHandle, vr::VROverlayInputMethod_None);
				m_Overlay->SetOverlayCurvature(m_CalibrationOverlayHandle, 0.0f);
				m_Overlay->SetOverlaySortOrder(m_CalibrationOverlayHandle, 2u);
				m_Overlay->SetOverlayAlpha(m_CalibrationOverlayHandle, 0.95f);
				m_Overlay->HideOverlay(m_CalibrationOverlayHandle);
			}
		}

		InitStartupSplash();
	}

	UpdatePredictedPoses();
	{
		std::lock_guard<std::mutex> lock(m_RenderPosesMutex);
		std::memcpy(m_RenderPoses, m_Poses, sizeof(m_RenderPoses));
	}
	UpdateActionsAndControllers();

	m_IsInitialized.store(true, std::memory_order_release);
	m_IsVREnabled.store(true, std::memory_order_release);
	VRLog::Info("VR session ready (%ux%u, MSAA %ux, Controller=%s, LeftHanded=%s, RealCrouch=%s).",
		m_RenderWidth, m_RenderHeight, m_AntiAliasing,
		m_LoadedControllerType.c_str(),
		m_LeftHanded ? "true" : "false", m_RealCrouch ? "true" : "false");
}

bool VR::DrainBackgroundFocusHook()
{
	return UninstallBackgroundFocus();
}

void VR::ShutdownDestructiveResources()
{
	m_IsInitialized.store(false, std::memory_order_release);
	m_IsVREnabled.store(false, std::memory_order_release);
	m_CreatedVRTextures.store(false, std::memory_order_release);

	DestroyStartupSplash();

	if (m_MainMenuHandle != vr::k_ulOverlayHandleInvalid)
	{
		if (vr::IVROverlay* pOverlay = vr::VROverlay())
			pOverlay->DestroyOverlay(m_MainMenuHandle);
		m_MainMenuHandle = vr::k_ulOverlayHandleInvalid;
	}
	if (m_SubtitlesOverlayHandle != vr::k_ulOverlayHandleInvalid)
	{
		if (vr::IVROverlay* pOverlay = vr::VROverlay())
			pOverlay->DestroyOverlay(m_SubtitlesOverlayHandle);
		m_SubtitlesOverlayHandle = vr::k_ulOverlayHandleInvalid;
	}
	if (m_CalibrationOverlayHandle != vr::k_ulOverlayHandleInvalid)
	{
		if (vr::IVROverlay* pOverlay = vr::VROverlay())
			pOverlay->DestroyOverlay(m_CalibrationOverlayHandle);
		m_CalibrationOverlayHandle = vr::k_ulOverlayHandleInvalid;
	}

	InfraRender::CalibrationOverlay::Shutdown();
	InfraRender::SubtitlesOverlay::Shutdown();
	m_ControllerGhostRenderer.Shutdown();

	// Detach tracked MSAA/resolved eye surface maps on the active device BEFORE releasing our strong
	// COM refs below, preventing a dying surface from resurrecting via m_MsaaEyeRts.
	if (auto bridge = D3D9Proxy::AcquireActiveBridge())
		bridge->ReleaseTrackedVrResources();

	IDirect3DSurface9* relLeft = nullptr;
	IDirect3DSurface9* relRight = nullptr;
	IDirect3DSurface9* relBlank = nullptr;
	IDirect3DTexture9* relSubTex = nullptr;
	{
		std::lock_guard<std::mutex> vrLock(D3D9ProxyInternal::GetVrSurfaceMutex());
		relLeft = m_D9LeftEyeSurface;
		relRight = m_D9RightEyeSurface;
		relBlank = m_D9BlankSurface;
		relSubTex = m_D9SubtitlesRawTexture;
		m_D9LeftEyeSurface = nullptr;
		m_D9RightEyeSurface = nullptr;
		m_D9BlankSurface = nullptr;
		m_D9SubtitlesRawTexture = nullptr;
		m_VKLeftEye = SharedTextureHolder{};
		m_VKRightEye = SharedTextureHolder{};
		m_VKBlankTexture = SharedTextureHolder{};
	}
	if (relLeft)   relLeft->Release();
	if (relRight)  relRight->Release();
	if (relBlank)  relBlank->Release();
	if (relSubTex) relSubTex->Release();
}

VR::~VR()
{
	DrainBackgroundFocusHook();
	ShutdownDestructiveResources();

	if (m_System)
	{
		D3D9Proxy::NotifyVRSessionShutdown();
		m_System = nullptr;
	}
}

bool VR::SetActionManifest(const char* fileName)
{
	const std::wstring wFile = fileName
		? std::wstring(fileName, fileName + std::strlen(fileName))
		: std::wstring();
	const std::filesystem::path fullPath = VRLog::ResolveGameRelativePathW(L"VR\\SteamVRActionManifest\\" + wFile);
	const std::string utf8Path = fullPath.u8string();

	bool ok = true;
	if (!m_Input || m_Input->SetActionManifestPath(utf8Path.c_str()) != vr::VRInputError_None)
	{
		VRLog::Error("SetActionManifestPath failed for '%s'.", utf8Path.c_str());
		ok = false;
	}

	if (m_Input)
	{
		m_Input->GetActionHandle("/actions/main/in/Walk", &m_ActionWalk);
		m_Input->GetActionHandle("/actions/main/in/Turn", &m_ActionTurn);
		m_Input->GetActionHandle("/actions/main/in/LeftTrigger", &m_ActionLeftTrigger);
		m_Input->GetActionHandle("/actions/main/in/RightTrigger", &m_ActionRightTrigger);
		m_Input->GetActionHandle("/actions/main/in/LeftGrip", &m_ActionLeftGrip);
		m_Input->GetActionHandle("/actions/main/in/RightGrip", &m_ActionRightGrip);
		m_Input->GetActionHandle("/actions/main/in/EquipCamera", &m_ActionEquipCamera);
		m_Input->GetActionHandle("/actions/main/in/EquipFlashlight", &m_ActionEquipFlashlight);
		m_Input->GetActionHandle("/actions/main/in/CameraZoom", &m_ActionCameraZoom);
		m_Input->GetActionHandle("/actions/main/in/Pause", &m_ActionPause);
		m_Input->GetActionHandle("/actions/main/in/LeftStickClick", &m_ActionLeftStickClick);
		m_Input->GetActionHandle("/actions/main/in/RightStickClick", &m_ActionRightStickClick);
		m_Input->GetActionHandle("/actions/main/in/LeftTrackpad", &m_ActionLeftTrackpad);
		m_Input->GetActionHandle("/actions/main/in/RightTrackpad", &m_ActionRightTrackpad);
		m_Input->GetActionHandle("/actions/main/in/ReloadFlashlight", &m_ActionReloadFlashlight);
		m_Input->GetActionHandle("/actions/main/in/ReloadCamera", &m_ActionReloadCamera);
		m_Input->GetActionHandle("/actions/main/in/FlipFlashlightGrip", &m_ActionFlipFlashlightGrip);

		m_Input->GetActionHandle("/actions/base/in/skeleton_lefthand", &m_ActionSkeletonLeft);
		m_Input->GetActionHandle("/actions/base/in/skeleton_righthand", &m_ActionSkeletonRight);
		m_Input->GetActionHandle("/actions/base/out/vibration_left", &m_ActionVibrationLeft);
		m_Input->GetActionHandle("/actions/base/out/vibration_right", &m_ActionVibrationRight);

		// Dedicated /actions/menu navigation & selection handles
		m_Input->GetActionHandle("/actions/menu/in/MenuSelect", &m_MenuSetSelect);
		m_Input->GetActionHandle("/actions/menu/in/MenuConfirm", &m_MenuSetConfirm);
		m_Input->GetActionHandle("/actions/menu/in/MenuBack", &m_MenuSetBack);
		m_Input->GetActionHandle("/actions/menu/in/MenuPause", &m_MenuSetPause);
		m_Input->GetActionHandle("/actions/menu/in/MenuNavigate", &m_MenuSetNavigate);
		m_Input->GetActionHandle("/actions/menu/in/MenuNavigateAlt", &m_MenuSetNavigateAlt);
		m_Input->GetActionHandle("/actions/menu/in/MenuUp", &m_MenuSetUp);
		m_Input->GetActionHandle("/actions/menu/in/MenuDown", &m_MenuSetDown);
		m_Input->GetActionHandle("/actions/menu/in/MenuLeft", &m_MenuSetLeft);
		m_Input->GetActionHandle("/actions/menu/in/MenuRight", &m_MenuSetRight);

		m_Input->GetActionSetHandle("/actions/main", &m_ActionSet);
		m_Input->GetActionSetHandle("/actions/menu", &m_MenuActionSet);
		m_Input->GetActionSetHandle("/actions/base", &m_BaseActionSet);
		m_ActiveActionSets[0] = {};
		m_ActiveActionSets[0].ulActionSet = m_BaseActionSet;
		m_ActiveActionSets[0].nPriority = 0;
		m_ActiveActionSets[1] = {};
		m_ActiveActionSets[1].ulActionSet = m_ActionSet;
		m_ActiveActionSets[1].nPriority = 0;
		m_ActiveActionSets[2] = {};
		m_ActiveActionSets[2].ulActionSet = m_MenuActionSet;
		m_ActiveActionSets[2].nPriority = 1;
	}

	return ok;
}

bool VR::ShouldUseMenuActionSet() const
{
	if (m_MenuActionSet == vr::k_ulInvalidActionSetHandle)
		return false;
	if (!m_Game || !m_Game->m_Initialized.load(std::memory_order_acquire) ||
		!m_Game->m_EngineClient || !m_Game->m_VguiSurface)
	{
		return false;
	}
	const bool isPausedMenu = m_Game->m_EngineClient->IsInGame() && m_Game->m_EngineClient->IsPaused();
	return m_Game->m_VguiSurface->IsCursorVisible() || m_In3DViewControlMenu || isPausedMenu;
}

void VR::InstallApplicationManifest(const char* fileName)
{
	const std::wstring wFile = fileName
		? std::wstring(fileName, fileName + std::strlen(fileName))
		: std::wstring();
	const std::filesystem::path fullPath = VRLog::ResolveGameRelativePathW(L"VR\\" + wFile);
	if (vr::IVRApplications* apps = vr::VRApplications())
		apps->AddApplicationManifest(fullPath.u8string().c_str(), true);
}

void VR::PushRenderedFrame()
{
	size_t dropped = 0;
	{
		std::lock_guard<std::mutex> lock(m_FrameMutex);
		// Under mat_queue_mode 2 (multithreaded rendering), CMatQueuedRenderContext keeps at most
		// 1 frame executing on the render thread plus 1 frame just recorded on the main thread (depth <= 2).
		// Capping at 2 prevents an orphaned frame from shifting pose-to-pixel pairing by +1 frame.
		m_PendingFrames.push_back(m_CurrentFrame);
		while (m_PendingFrames.size() > 2u)
		{
			m_PendingFrames.pop_front();
			++dropped;
		}
	}
	if (dropped > 0 && VRLog::IsFileLoggingEnabled())
	{
		static unsigned long long s_LastDropLogMs = 0ULL;
		const unsigned long long nowMs = GetTickCount64();
		if (nowMs - s_LastDropLogMs >= 5000ULL)
		{
			s_LastDropLogMs = nowMs;
			VRLog::Info("PushRenderedFrame trimmed %zu stale pending VR frame(s) to keep FIFO locked.", dropped);
		}
	}
}

bool VR::PeekNextRenderedFrame(VRFrameData& outFrame)
{
	std::lock_guard<std::mutex> lock(m_FrameMutex);
	if (!m_PendingFrames.empty())
	{
		outFrame = m_PendingFrames.front();
		return true;
	}
	if (m_LastSubmittedFrame.hmdPoseValid)
	{
		outFrame = m_LastSubmittedFrame;
		return true;
	}
	return false;
}

bool VR::HasPendingFrame()
{
	std::lock_guard<std::mutex> lock(m_FrameMutex);
	return !m_PendingFrames.empty();
}

void VR::ClearPendingFrames()
{
	{
		std::lock_guard<std::mutex> lock(m_FrameMutex);
		m_PendingFrames.clear();
		m_LastSubmittedFrame.hmdPoseValid = false;
	}
	if (auto bridge = D3D9Proxy::AcquireActiveBridge())
		bridge->ResetEyesRenderedFlag();
}

bool VR::PeekPendingFramePose(vr::HmdMatrix34_t& outPose)
{
	{
		std::lock_guard<std::mutex> lock(m_FrameMutex);
		if (!m_PendingFrames.empty() && m_PendingFrames.front().hmdPoseValid &&
		    IsFiniteHmdMatrix34(m_PendingFrames.front().hmdPose))
		{
			outPose = m_PendingFrames.front().hmdPose;
			return true;
		}
		if (m_LastSubmittedFrame.hmdPoseValid &&
		    IsFiniteHmdMatrix34(m_LastSubmittedFrame.hmdPose))
		{
			outPose = m_LastSubmittedFrame.hmdPose;
			return true;
		}
	}
	{
		std::lock_guard<std::mutex> lock(m_RenderPosesMutex);
		const vr::TrackedDevicePose_t& hmd = m_RenderPoses[vr::k_unTrackedDeviceIndex_Hmd];
		if (hmd.bPoseIsValid && IsFiniteHmdMatrix34(hmd.mDeviceToAbsoluteTracking))
		{
			outPose = hmd.mDeviceToAbsoluteTracking;
			return true;
		}
	}
	return false;
}

namespace
{
	bool HasCommandLineFlag(const wchar_t* flag) noexcept
	{
		if (!flag || !flag[0])
			return false;
		const wchar_t* cmd = GetCommandLineW();
		if (!cmd)
			return false;
		const size_t flagLen = std::wcslen(flag);
		const wchar_t* p = cmd;
		while (*p)
		{
			while (*p == L' ' || *p == L'\t' || *p == L'"')
				++p;
			if (!*p)
				break;
			const wchar_t* start = p;
			while (*p && *p != L' ' && *p != L'\t' && *p != L'"')
				++p;
			const size_t tokLen = static_cast<size_t>(p - start);
			if (tokLen == flagLen && _wcsnicmp(start, flag, flagLen) == 0)
				return true;
		}
		return false;
	}
}

void VR::InitStartupSplash()
{
	if (m_SkipIntro || HasCommandLineFlag(L"-skipvrintro") || HasCommandLineFlag(L"--skipvrintro"))
	{
		VRLog::Info("Skipping VR startup splash intro (SkipIntro / -skipvrintro).");
		m_SplashController.Destroy();
		return;
	}
	m_SplashController.Init();
}

void VR::ReleaseStartupSplashGpuResources()
{
	m_SplashController.ReleaseGpuResources();
}

void VR::ReleaseCalibrationControllerGpuResources()
{
	m_ControllerGhostRenderer.ReleaseGpuResources();
}

void VR::RenderCalibrationControllersDirect(IDirect3DDevice9* dev, const VRFrameData& frame)
{
	if (!dev || !frame.showCalibrationControllers || !frame.hmdPoseValid)
		return;

	InfraRender::ControllerGhostRenderer::FrameParams params{};
	params.hmdPose       = frame.hmdPose;
	params.hmdPoseValid  = frame.hmdPoseValid;
	params.ctrlPose[0]   = frame.leftCtrlPose;
	params.ctrlValid[0]  = frame.leftCtrlValid;
	params.ctrlPose[1]   = frame.rightCtrlPose;
	params.ctrlValid[1]  = frame.rightCtrlValid;
	params.eyeIpd        = frame.eyeIpd;
	params.eyeIpdScale   = frame.eyeIpdScale;
	params.eyeZ          = frame.eyeZ;
	params.tanHalfFovX   = m_TanHalfFovX;
	params.tanHalfFovY   = m_TanHalfFovY;

	IDirect3DSurface9* leftSurf = nullptr;
	IDirect3DSurface9* rightSurf = nullptr;
	{
		std::lock_guard<std::mutex> vrLock(D3D9ProxyInternal::GetVrSurfaceMutex());
		leftSurf = m_D9LeftEyeSurface;
		rightSurf = m_D9RightEyeSurface;
		if (leftSurf)
			leftSurf->AddRef();
		if (rightSurf)
			rightSurf->AddRef();
	}
	if (leftSurf && rightSurf)
		m_ControllerGhostRenderer.RenderDirect(dev, leftSurf, rightSurf, m_RenderWidth, m_RenderHeight, params);
	if (leftSurf)
		leftSurf->Release();
	if (rightSurf)
		rightSurf->Release();
}

void VR::RenderStartupSplashDirect(IDirect3DDevice9* dev)
{
	IDirect3DSurface9* leftSurf = nullptr;
	IDirect3DSurface9* rightSurf = nullptr;
	{
		std::lock_guard<std::mutex> vrLock(D3D9ProxyInternal::GetVrSurfaceMutex());
		leftSurf = m_D9LeftEyeSurface;
		rightSurf = m_D9RightEyeSurface;
		if (leftSurf)
			leftSurf->AddRef();
		if (rightSurf)
			rightSurf->AddRef();
	}
	if (leftSurf && rightSurf)
		m_SplashController.RenderDirect(dev, this, leftSurf, rightSurf, m_RenderWidth, m_RenderHeight);
	if (leftSurf)
		leftSurf->Release();
	if (rightSurf)
		rightSurf->Release();
}

void VR::DestroyStartupSplash()
{
	m_SplashController.Destroy();
}

void VR::MainThreadUpdate()
{
	if (!m_IsInitialized.load(std::memory_order_acquire) || !m_Game || !m_Game->m_Initialized.load(std::memory_order_acquire))
		return;

	m_MainThreadId.store(GetCurrentThreadId(), std::memory_order_release);
	m_LastMainUpdateTickMs.store(GetTickCount64(), std::memory_order_relaxed);

	PollConfigReload();
	InstallBackgroundFocus();

	if (m_System)
	{
		vr::VREvent_t vrEv{};
		while (m_System->PollNextEvent(&vrEv, sizeof(vrEv)))
		{
			if (vrEv.eventType == vr::VREvent_Quit)
			{
				VRLog::Info("Received SteamVR VREvent_Quit; shutting down cleanly.");
				m_System->AcknowledgeQuit_Exiting();
				if (m_Game)
					m_Game->ClientCmd_Unrestricted("quit");
			}
		}
	}

	if (m_IsVREnabled && D3D9Proxy::HasActiveBridge())
	{
		const bool inGame = m_Game->m_EngineClient->IsInGame();
		if (!inGame)
		{
			ClearPendingFrames();
		}
	}

	if (IsQueuedRendering())
	{
		UpdatePredictedPoses();
	}
	else
	{
		std::lock_guard<std::mutex> lock(m_RenderPosesMutex);
		std::memcpy(m_Poses, m_RenderPoses, sizeof(m_Poses));
	}

	UpdateActionsAndControllers();
	UpdateTracking();

	const vr::TrackedDevicePose_t& hmdPose = m_Poses[vr::k_unTrackedDeviceIndex_Hmd];
	m_CurrentFrame.hmdPose = hmdPose.mDeviceToAbsoluteTracking;
	m_CurrentFrame.hmdPoseValid = hmdPose.bPoseIsValid && IsFiniteHmdMatrix34(hmdPose.mDeviceToAbsoluteTracking);

	// 4. One-time VR engine settings once the eye render targets exist
	static uint32_t            s_LastAppliedAA = 999;
	static bool                s_LastAppliedPostProc = false;
	static bool                s_ActiveQueuedMode = false;
	static bool                s_LastAppliedMt = true;
	static bool                s_HasAppliedMtOnce = false;
	static WaterReflectionMode s_LastAppliedWaterMode = WaterReflectionMode::Full;
	static bool                s_HasAppliedWaterOnce = false;
	uint32_t currentAA = 4u;
	WaterReflectionMode currentWaterMode = WaterReflectionMode::WorldOnly;
	{
		std::lock_guard<std::mutex> cfgLock(m_ConfigMutex);
		currentAA = m_AntiAliasing;
		currentWaterMode = m_WaterReflections;
	}
	if (m_CreatedVRTextures.load(std::memory_order_acquire) &&
	    (s_LastAppliedAA != currentAA ||
	     s_LastAppliedPostProc != m_VRPostProcessing ||
	     !s_HasAppliedMtOnce ||
	     s_LastAppliedMt != m_MultiThreadedRendering ||
	     !s_HasAppliedWaterOnce ||
	     s_LastAppliedWaterMode != currentWaterMode))
	{
		s_LastAppliedAA = currentAA;
		s_LastAppliedPostProc = m_VRPostProcessing;
		s_LastAppliedMt = m_MultiThreadedRendering;
		s_HasAppliedMtOnce = true;
		s_LastAppliedWaterMode = currentWaterMode;
		s_HasAppliedWaterOnce = true;

		const bool allowMt = m_MultiThreadedRendering;
		s_ActiveQueuedMode = allowMt;

		std::string cmd = allowMt ? "mat_queue_mode 2; " : "mat_queue_mode 0; ";
		cmd += "infra_use_selection_outline 1; glow_outline_effect_enable 1; developer 0; hideconsole; joystick 0; -jlook; mat_texture_list 0; ";
		if (currentWaterMode == WaterReflectionMode::Cheap)
			cmd += "r_WaterDrawReflection 0; r_simpleworldmodel_waterreflections_fullscreen 0; ";
		else
			cmd += "r_WaterDrawReflection 1; r_simpleworldmodel_waterreflections_fullscreen 0; ";
		if (m_VRPostProcessing)
			cmd += "mat_postprocess_enable 1; mat_motion_blur_enabled 0; mat_dof_enabled 0; mat_dynamic_tonemapping 0; mat_disable_bloom 0; mat_bloomscale 1; ";
		else
			cmd += "mat_postprocess_enable 0; mat_motion_blur_enabled 0; mat_dof_enabled 0; mat_dynamic_tonemapping 0; mat_disable_bloom 1; mat_bloomscale 0; ";
		cmd += "mat_picmip -1; mat_forceaniso 16; r_rootlod 0; r_lod -1; r_occlusion 0; "
		       "engine_no_focus_sleep 0; fps_max 0; r_threaded_particles 1; r_threaded_renderables 1; cl_threaded_bone_setup 1; snd_mix_async 1; r_queued_decals 0; r_queued_ropes 0";
		m_Game->ClientCmd_Unrestricted(cmd.c_str());
	}

	static VRCvar::RawConVarView* s_MatTextureListVar = nullptr;
	if (s_ActiveQueuedMode)
	{
		if (!s_MatTextureListVar && VRCvar::IsAvailable())
			s_MatTextureListVar = VRCvar::FindVar("mat_texture_list");
		if (s_MatTextureListVar && VRCvar::ReadIntDirect(s_MatTextureListVar, 0) != 0)
		{
			VRCvar::WriteRawInt(s_MatTextureListVar, 0);
			m_Game->ClientCmd_Unrestricted("mat_texture_list 0");
		}
	}

	static VRCvar::RawConVarView* s_OcclusionVar = nullptr;
	if (m_CreatedVRTextures.load(std::memory_order_acquire))
	{
		if (!s_OcclusionVar && VRCvar::IsAvailable())
			s_OcclusionVar = VRCvar::FindVar("r_occlusion");
		if (s_OcclusionVar && VRCvar::ReadIntDirect(s_OcclusionVar, 0) != 0)
			VRCvar::WriteRawInt(s_OcclusionVar, 0);
	}

	const bool conVisible = m_Game->m_EngineClient->Con_IsVisible();
	const bool inActiveGameplay = m_Game->m_EngineClient->IsInGame() &&
	                              !m_Game->m_EngineClient->IsLevelMainMenuBackground() &&
	                              !m_Game->m_EngineClient->IsPaused();
	if (inActiveGameplay && conVisible)
		m_Game->ClientCmd_Unrestricted("hideconsole");

	const bool subMenuVisible = Is2DSubMenuVisible();
	const bool cursorVisible = m_Game->m_VguiSurface && m_Game->m_VguiSurface->IsCursorVisible();
	const bool isPaused = m_Game->m_EngineClient->IsPaused();
	const float sincePauseSec = std::chrono::duration<float>(std::chrono::steady_clock::now() - m_PauseOpenedAt).count();
	const bool phoneMenuActive = m_PhoneEquipped || (m_PauseOpenRequested && sincePauseSec < 2.5f);
	m_InGameComputerActive = m_Game->m_EngineClient->IsInGame() &&
	                         !m_In3DViewControlMenu &&
	                         !m_Game->m_EngineClient->IsLevelMainMenuBackground() &&
	                         !subMenuVisible &&
	                         !isPaused &&
	                         cursorVisible &&
	                         !phoneMenuActive;
	if (!m_InGameComputerActive)
	{
		m_ComputerHasQuad = false;
		m_ComputerLaserActive = false;
		m_ComputerCursorU = 0.5f;
		m_ComputerCursorV = 0.5f;
		m_ComputerStickUntilMs = 0ULL;
		if (!m_In3DViewControlMenu)
			m_ActiveVGuiScreen = nullptr;
	}
	m_CachedSnapConVisible = conVisible;
	m_CachedSnapSubMenuVisible = subMenuVisible;
	m_CachedSnapInActiveGameplay = inActiveGameplay;
	{
		int windowWidth = 1920, windowHeight = 1080;
		if (IMatRenderContext* rndrContext = m_Game->m_MaterialSystem->GetRenderContext())
		{
			rndrContext->GetWindowSize(windowWidth, windowHeight);
			rndrContext->Release();
		}
		m_CachedSnapWindowW = (windowWidth > 0) ? windowWidth : 1920;
		m_CachedSnapWindowH = (windowHeight > 0) ? windowHeight : 1080;
	}
	{
		VRRenderSnapshot snap{};
		snap.conVisible = m_CachedSnapConVisible;
		snap.subMenuVisible = m_CachedSnapSubMenuVisible;
		snap.computer2DOverlay = m_InGameComputerActive && !m_InGameViewEntity && (m_ActiveVGuiScreen == nullptr);
		snap.inActiveGameplay = m_CachedSnapInActiveGameplay;
		snap.windowW = m_CachedSnapWindowW;
		snap.windowH = m_CachedSnapWindowH;
		snap.renderWindow = m_RenderWindow;
		snap.mirrorFill = m_MirrorFill;
		snap.desktopWindowW = m_DesktopWindowWidth;
		snap.desktopWindowH = m_DesktopWindowHeight;
		snap.subtitlesDistance = m_SubtitlesDistance;
		snap.subtitlesHeight = m_SubtitlesHeight;
		snap.subtitlesWidth = m_SubtitlesWidth;
		snap.vrPostProcessing = m_VRPostProcessing;
		PublishRenderSnapshot(snap);
	}

	UpdatePendingHaptics();

	const bool isInGamePausedMenu = m_Game->m_EngineClient->IsInGame() && m_Game->m_EngineClient->IsPaused();
	const bool inMenuInput = m_Game->m_VguiSurface->IsCursorVisible() || m_In3DViewControlMenu || isInGamePausedMenu;
	if (inMenuInput != m_WasInMenuInput)
	{
		VRInputInternal::ResetTransitionState(this, inMenuInput);
		if (inMenuInput && isInGamePausedMenu)
			m_PauseOpenRequested = false;
		m_WasInMenuInput = inMenuInput;
	}

	const bool allowMenuHandCalibration = m_IsVREnabled &&
		m_Game->m_EngineClient->IsInGame() &&
		!m_Game->m_EngineClient->IsLevelMainMenuBackground() &&
		!m_In3DViewControlMenu;

	m_CalStudioClosedThisFrame = false;

	if (inMenuInput)
	{
		float calDt = 11.1f;
		if (allowMenuHandCalibration)
		{
			calDt = ComputeInputDeltaTimeMs();
			HandleCalibrationInput(calDt, false);
		}
		else if (m_IsCalibrating || m_HoldingCalChordLeft || m_HoldingCalChordRight)
		{
			VRInputInternal::ResetTransitionState(this, true);
		}
		UpdateCalibrationStudio(calDt, true, allowMenuHandCalibration);
		if (!m_CalStudioClosedThisFrame)
			ProcessMenuInput();
	}
	else if (m_IsVREnabled.load(std::memory_order_acquire))
	{
		if (m_MeasureHeightRequested.load(std::memory_order_acquire))
			MeasureStandingPlayerHeight();
		const float deltaTime = ComputeInputDeltaTimeMs();
		const bool calActive = HandleCalibrationInput(deltaTime, !m_CalStudioPinned);
		UpdateCalibrationStudio(deltaTime, false, allowMenuHandCalibration);
		if (!calActive && !m_CalStudioPinned && !m_CalStudioClosedThisFrame)
		{
			HandleMovementAndToolInput(deltaTime);
			SyncTouchpadInteractions(deltaTime);
			HandlePauseAndMenuToggleInput();
		}
	}

	const bool showGhostControllers = m_CalStudioShowControllers && IsCalibrationUiActive() && allowMenuHandCalibration;
	m_CurrentFrame.showCalibrationControllers = showGhostControllers;
	m_CurrentFrame.eyeIpd = m_Ipd;
	m_CurrentFrame.eyeIpdScale = m_IpdScale;
	m_CurrentFrame.eyeZ = m_EyeZ;
	if (showGhostControllers)
	{
		m_ControllerGhostRenderer.SyncControllerModelNames(m_System, m_LeftControllerIndex, m_RightControllerIndex);
		const bool lValid = (m_LeftControllerIndex < vr::k_unMaxTrackedDeviceCount) &&
		                    m_Poses[m_LeftControllerIndex].bPoseIsValid &&
		                    IsFiniteHmdMatrix34(m_Poses[m_LeftControllerIndex].mDeviceToAbsoluteTracking);
		const bool rValid = (m_RightControllerIndex < vr::k_unMaxTrackedDeviceCount) &&
		                    m_Poses[m_RightControllerIndex].bPoseIsValid &&
		                    IsFiniteHmdMatrix34(m_Poses[m_RightControllerIndex].mDeviceToAbsoluteTracking);
		m_CurrentFrame.leftCtrlValid = lValid;
		if (lValid)
			m_CurrentFrame.leftCtrlPose = m_Poses[m_LeftControllerIndex].mDeviceToAbsoluteTracking;
		m_CurrentFrame.rightCtrlValid = rValid;
		if (rValid)
			m_CurrentFrame.rightCtrlPose = m_Poses[m_RightControllerIndex].mDeviceToAbsoluteTracking;
	}
	else
	{
		m_CurrentFrame.leftCtrlValid = false;
		m_CurrentFrame.rightCtrlValid = false;
	}
}

bool VR::Is2DSubMenuVisible() const
{
	if (!m_Game || !m_Game->m_BaseClient || !m_Game->m_VguiSurface || !m_Game->m_VguiSurface->IsCursorVisible())
		return false;
	SigScanner::ClientRanges().Update(m_Game->m_BaseClient);
	void* const* pMainMenuSlot = reinterpret_cast<void* const*>(m_Game->m_BaseClient + Offsets::ClientRva::BaseModPanelGlobal);
	if (!SigScanner::ClientRanges().IsReadable(pMainMenuSlot, sizeof(void*), true) || !*pMainMenuSlot)
		return false;
	void* pMainMenu = *pMainMenuSlot;
	if (!SigScanner::IsPlausibleUserPtr(pMainMenu, 0x1A0u))
		return false;
	void* pSubMenu = *reinterpret_cast<void* const*>(reinterpret_cast<uintptr_t>(pMainMenu) + 0x19C);
	using tIsVisible = bool(__thiscall*)(void*);
	static SigScanner::VtableSlotCache<> s_IsVisibleCache;
	auto fnIsVisible = s_IsVisibleCache.Resolve<tIsVisible>(pSubMenu, 6u);
	return fnIsVisible ? fnIsVisible(pSubMenu) : false;
}

std::string VR::QueryControllerType() const
{
	std::string controllerType = "default";
	if (!m_System)
		return controllerType;

	vr::TrackedDeviceIndex_t idx = m_System->GetTrackedDeviceIndexForControllerRole(vr::TrackedControllerRole_RightHand);
	if (idx == vr::k_unTrackedDeviceIndexInvalid)
		idx = m_System->GetTrackedDeviceIndexForControllerRole(vr::TrackedControllerRole_LeftHand);
	if (idx != vr::k_unTrackedDeviceIndexInvalid)
	{
		char buf[128]{};
		m_System->GetStringTrackedDeviceProperty(idx, vr::Prop_ControllerType_String, buf, sizeof(buf));
		if (buf[0])
			controllerType = VRConfigUtil::NormalizeControllerType(buf);
	}
	return controllerType;
}

void VR::ApplyConfigOnMainThread(const VRConfig& cfg)
{
	{
		std::lock_guard<std::mutex> lock(m_ConfigMutex);
		m_ActiveConfig = cfg;

		m_SnapTurning               = cfg.snapTurning;
		m_SnapTurnAngle             = cfg.snapTurnAngle;
		m_TurnSpeed                 = cfg.turnSpeed;
		m_LeftHanded                = cfg.leftHanded;
		m_VRScale                   = cfg.vrScale;
		m_IpdScale                  = cfg.ipdScale;

		m_AntiAliasingConfig        = cfg.antiAliasing;
		if (m_HasLockedAntiAliasing)
			m_AntiAliasing = m_AntiAliasingLocked;
		else
			m_AntiAliasing = cfg.effectiveAntiAliasing;

		m_RenderScale.store(cfg.renderScale, std::memory_order_release);
		m_MaxEyeResolution.store(
			static_cast<uint32_t>(std::clamp(cfg.maxEyeResolution, 1280, 4096)),
			std::memory_order_release);
		m_RenderWindow              = cfg.renderWindow;
		m_MirrorFill                = cfg.mirrorFill;
		m_DesktopWindowWidth        = cfg.desktopWindowWidth;
		m_DesktopWindowHeight       = cfg.desktopWindowHeight;

		m_UseTipDistanceCm          = cfg.useTipDistanceCm;
		m_UseTouchRadiusCm          = cfg.useTouchRadiusCm;
		m_TouchToOpenDoors          = cfg.touchToOpenDoors;
		m_MenuSeatHeightCm          = cfg.menuSeatHeightCm;
		m_MenuSeatForwardCm         = cfg.menuSeatForwardCm;
		m_IntroSeatHeightCm         = cfg.introSeatHeightCm;
		m_CarSeatHeightCm           = cfg.carSeatHeightCm;

		m_MultiThreadedRendering    = cfg.multiThreadedRendering;
		m_WaterReflections          = cfg.waterReflections;
		m_KeepActiveInBackground    = cfg.keepActiveInBackground;
		m_DebugFingerLog            = cfg.debugFingerLog;
		VRHands::SetFingerDebugLogEnabled(m_DebugFingerLog);
		VRLog::SetFileLoggingEnabled(cfg.enableDebugLog);

		m_SpatialAudioMode          = cfg.spatialAudioMode;
		m_SpatialAudioOcclusion     = cfg.spatialAudioOcclusion;
		m_SpatialAudioRoomSend      = cfg.spatialAudioRoomSend;

		m_InventoryMode             = cfg.inventoryMode;
		m_PlayerHeightCm            = cfg.playerHeightCm;
		m_PlayerInseamCm            = cfg.playerInseamCm;
		m_MeasuredEyeHeightCm       = cfg.measuredEyeHeightCm;
		if (cfg.measurePlayerHeightRequested)
			m_MeasureHeightRequested.store(true, std::memory_order_release);
		m_BeltHeightOffsetAuto      = cfg.beltHeightOffsetAuto;
		m_BeltHeightOffsetCm        = cfg.beltHeightOffsetCm;
		RecomputeEffectiveBeltHeight();

		m_ShowBatteryCounts         = cfg.showBatteryCounts;
		m_ShowFlashlightBatteryRing = cfg.showFlashlightBatteryRing;
		m_CalStudioForceRedraw      = true;
		m_CameraFlashBlindingStrength = cfg.cameraFlashBlindingStrength;
		m_CameraFlashMode           = cfg.cameraFlashMode;

		m_RealCrouch                = cfg.realCrouch;
		m_RealCrouchDropCm          = cfg.realCrouchDropCm;
		m_RealCrouchHysteresisCm    = cfg.realCrouchHysteresisCm;
		if (!m_RealCrouchState.hasStandingBaseline && m_MeasuredEyeHeightCm >= 90.0f && m_MeasuredEyeHeightCm <= 230.0f)
		{
			m_RealCrouchState.standingHeightM = m_MeasuredEyeHeightCm * 0.01f;
			m_RealCrouchState.hasStandingBaseline = true;
		}

		m_MoveRelativeTo            = cfg.moveRelativeTo;
		m_SubtitlesDistance         = cfg.subtitlesDistance;
		m_SubtitlesHeight           = cfg.subtitlesHeight;
		m_SubtitlesWidth            = cfg.subtitlesWidth;
		m_SubtitlesMinDuration      = cfg.subtitlesMinDuration;
		m_VRPostProcessing          = cfg.vrPostProcessing;
		m_SkipIntro                 = cfg.skipIntro;
		m_BareHandPitchOffsetDeg    = cfg.bareHandPitchOffsetDeg;
		m_BareHandYawOffsetDeg      = cfg.bareHandYawOffsetDeg;

		{
			VRRenderSnapshot snap{};
			snap.conVisible = m_CachedSnapConVisible;
			snap.subMenuVisible = m_CachedSnapSubMenuVisible;
			snap.inActiveGameplay = m_CachedSnapInActiveGameplay;
			snap.windowW = m_CachedSnapWindowW;
			snap.windowH = m_CachedSnapWindowH;
			snap.renderWindow = m_RenderWindow;
			snap.mirrorFill = m_MirrorFill;
			snap.desktopWindowW = m_DesktopWindowWidth;
			snap.desktopWindowH = m_DesktopWindowHeight;
			snap.subtitlesDistance = m_SubtitlesDistance;
			snap.subtitlesHeight = m_SubtitlesHeight;
			snap.subtitlesWidth = m_SubtitlesWidth;
			snap.vrPostProcessing = m_VRPostProcessing;
			PublishRenderSnapshot(snap);
		}

		m_RightHandPosOffset        = cfg.rightHandPosOffset;
		m_RightHandAngOffset        = cfg.rightHandAngOffset;
		m_LeftHandPosOffset         = cfg.leftHandPosOffset;
		m_LeftHandAngOffset         = cfg.leftHandAngOffset;
		m_CameraPosOffset           = cfg.cameraPosOffset;
		m_CameraAngOffset           = cfg.cameraAngOffset;
		m_FlashlightPosOffset         = cfg.flashlightPosOffset;
		m_FlashlightAngOffset         = cfg.flashlightAngOffset;
		m_FlashlightOverhandPosOffset = cfg.flashlightOverhandPosOffset;
		m_FlashlightOverhandAngOffset = cfg.flashlightOverhandAngOffset;
		m_PhonePosOffset              = cfg.phonePosOffset;
		m_PhoneAngOffset              = cfg.phoneAngOffset;

		m_HasRightHandPosCalibration          = cfg.hasRightHandPosCalibration;
		m_HasRightHandAngCalibration          = cfg.hasRightHandAngCalibration;
		m_HasLeftHandPosCalibration           = cfg.hasLeftHandPosCalibration;
		m_HasLeftHandAngCalibration           = cfg.hasLeftHandAngCalibration;
		m_HasCameraPosCalibration             = cfg.hasCameraPosCalibration;
		m_HasCameraAngCalibration             = cfg.hasCameraAngCalibration;
		m_HasFlashlightPosCalibration         = cfg.hasFlashlightPosCalibration;
		m_HasFlashlightAngCalibration         = cfg.hasFlashlightAngCalibration;
		m_HasFlashlightOverhandPosCalibration = cfg.hasFlashlightOverhandPosCalibration;
		m_HasFlashlightOverhandAngCalibration = cfg.hasFlashlightOverhandAngCalibration;
		m_HasPhonePosCalibration              = cfg.hasPhonePosCalibration;
		m_HasPhoneAngCalibration              = cfg.hasPhoneAngCalibration;
	}

	VRAudio::SetConfig(cfg.spatialAudioMode, cfg.spatialAudioOcclusion, cfg.spatialAudioRoomSend);
}

void VR::ParseConfigFile()
{
	m_LoadedControllerType = QueryControllerType();
	const VRConfig cfg = VRConfigUtil::LoadFromGameDirectory(m_LoadedControllerType);
	ApplyConfigOnMainThread(cfg);
	VRConfigUtil::SetGlobalConfigSnapshot(cfg);

	std::error_code ec;
	const auto mtime = std::filesystem::last_write_time(VRLog::ResolveGameRelativePathW(L"VR\\config.txt"), ec);
	m_LastConfigMtime = ec ? std::filesystem::file_time_type{} : mtime;
	m_LastConfigPollMs = GetTickCount64();
}

bool VR::SaveConfigFile()
{
	VRConfig snapshot;
	const std::filesystem::path configPath = VRLog::ResolveGameRelativePathW(L"VR\\config.txt");
	bool upgradedFromDefault = false;
	if (m_LoadedControllerType == "default")
	{
		const std::string liveType = QueryControllerType();
		if (liveType != "default")
		{
			m_LoadedControllerType = liveType;
			upgradedFromDefault = true;
		}
	}

	{
		std::lock_guard<std::mutex> lock(m_ConfigMutex);
		snapshot = m_ActiveConfig;
		snapshot.activeControllerType         = VRConfigUtil::NormalizeControllerType(m_LoadedControllerType);

		snapshot.antiAliasing                 = m_AntiAliasingConfig;
		snapshot.playerHeightCm               = m_PlayerHeightCm;
		snapshot.playerInseamCm               = m_PlayerInseamCm;
		snapshot.measuredEyeHeightCm          = m_MeasuredEyeHeightCm;
		snapshot.beltHeightOffsetAuto         = m_BeltHeightOffsetAuto;
		snapshot.beltHeightOffsetCm           = m_BeltHeightOffsetCm;
		snapshot.cameraFlashMode              = m_CameraFlashMode;
		snapshot.rightHandPosOffset           = m_RightHandPosOffset;
		snapshot.rightHandAngOffset           = m_RightHandAngOffset;
		snapshot.leftHandPosOffset            = m_LeftHandPosOffset;
		snapshot.leftHandAngOffset            = m_LeftHandAngOffset;
		snapshot.cameraPosOffset              = m_CameraPosOffset;
		snapshot.cameraAngOffset              = m_CameraAngOffset;
		snapshot.flashlightPosOffset                 = m_FlashlightPosOffset;
		snapshot.flashlightAngOffset                 = m_FlashlightAngOffset;
		snapshot.flashlightOverhandPosOffset         = m_FlashlightOverhandPosOffset;
		snapshot.flashlightOverhandAngOffset         = m_FlashlightOverhandAngOffset;
		snapshot.phonePosOffset                      = m_PhonePosOffset;
		snapshot.phoneAngOffset                      = m_PhoneAngOffset;
		snapshot.hasRightHandPosCalibration          = m_HasRightHandPosCalibration;
		snapshot.hasRightHandAngCalibration          = m_HasRightHandAngCalibration;
		snapshot.hasLeftHandPosCalibration           = m_HasLeftHandPosCalibration;
		snapshot.hasLeftHandAngCalibration           = m_HasLeftHandAngCalibration;
		snapshot.hasCameraPosCalibration             = m_HasCameraPosCalibration;
		snapshot.hasCameraAngCalibration             = m_HasCameraAngCalibration;
		snapshot.hasFlashlightPosCalibration         = m_HasFlashlightPosCalibration;
		snapshot.hasFlashlightAngCalibration         = m_HasFlashlightAngCalibration;
		snapshot.hasFlashlightOverhandPosCalibration = m_HasFlashlightOverhandPosCalibration;
		snapshot.hasFlashlightOverhandAngCalibration = m_HasFlashlightOverhandAngCalibration;
		snapshot.hasPhonePosCalibration              = m_HasPhonePosCalibration;
		snapshot.hasPhoneAngCalibration              = m_HasPhoneAngCalibration;
		snapshot.bareHandPitchOffsetDeg       = m_BareHandPitchOffsetDeg;
		snapshot.bareHandYawOffsetDeg         = m_BareHandYawOffsetDeg;

		VRConfigUtil::CommitActiveControllerCalibration(snapshot, upgradedFromDefault);
		if (upgradedFromDefault)
		{
			m_RightHandPosOffset                  = snapshot.rightHandPosOffset;
			m_RightHandAngOffset                  = snapshot.rightHandAngOffset;
			m_LeftHandPosOffset                   = snapshot.leftHandPosOffset;
			m_LeftHandAngOffset                   = snapshot.leftHandAngOffset;
			m_CameraPosOffset                     = snapshot.cameraPosOffset;
			m_CameraAngOffset                     = snapshot.cameraAngOffset;
			m_FlashlightPosOffset                 = snapshot.flashlightPosOffset;
			m_FlashlightAngOffset                 = snapshot.flashlightAngOffset;
			m_FlashlightOverhandPosOffset         = snapshot.flashlightOverhandPosOffset;
			m_FlashlightOverhandAngOffset         = snapshot.flashlightOverhandAngOffset;
			m_PhonePosOffset                      = snapshot.phonePosOffset;
			m_PhoneAngOffset                      = snapshot.phoneAngOffset;
			m_HasRightHandPosCalibration          = snapshot.hasRightHandPosCalibration;
			m_HasRightHandAngCalibration          = snapshot.hasRightHandAngCalibration;
			m_HasLeftHandPosCalibration           = snapshot.hasLeftHandPosCalibration;
			m_HasLeftHandAngCalibration           = snapshot.hasLeftHandAngCalibration;
			m_HasCameraPosCalibration             = snapshot.hasCameraPosCalibration;
			m_HasCameraAngCalibration             = snapshot.hasCameraAngCalibration;
			m_HasFlashlightPosCalibration         = snapshot.hasFlashlightPosCalibration;
			m_HasFlashlightAngCalibration         = snapshot.hasFlashlightAngCalibration;
			m_HasFlashlightOverhandPosCalibration = snapshot.hasFlashlightOverhandPosCalibration;
			m_HasFlashlightOverhandAngCalibration = snapshot.hasFlashlightOverhandAngCalibration;
			m_HasPhonePosCalibration              = snapshot.hasPhonePosCalibration;
			m_HasPhoneAngCalibration              = snapshot.hasPhoneAngCalibration;
		}
		m_ActiveConfig = snapshot;
	}

	const bool saved = VRConfigUtil::SaveConfigToFile(configPath, snapshot);
	if (saved)
	{
		std::error_code ec;
		const auto mtime = std::filesystem::last_write_time(configPath, ec);
		if (!ec)
			m_LastConfigMtime = mtime;
		VRConfigUtil::SetGlobalConfigSnapshot(snapshot);
	}
	else
	{
		VRLog::Warn("SaveConfigFile failed to write '%ls'; calibration changes remain unsaved in memory.",
			configPath.c_str());
	}
	return saved;
}

void VR::PollConfigReload()
{
	const unsigned long long nowMs = GetTickCount64();
	if ((nowMs - m_LastConfigPollMs) < 1500ULL)
		return;
	m_LastConfigPollMs = nowMs;

	// Never overwrite unsaved in-memory calibration offsets while the user is calibrating or has Studio pinned.
	if (m_IsCalibrating || m_CalibrationDirty || m_CalStudioPinned)
		return;

	std::string candidateType = m_LoadedControllerType;
	bool controllerSwitchReload = false;
	{
		const std::string liveType = QueryControllerType();
		if (liveType != "default" && liveType != candidateType)
		{
			candidateType = liveType;
			controllerSwitchReload = true;
		}
	}

	const std::filesystem::path configPath = VRLog::ResolveGameRelativePathW(L"VR\\config.txt");
	std::error_code ec;
	const auto mtime = std::filesystem::last_write_time(configPath, ec);
	const bool fileChanged = !ec && mtime != m_LastConfigMtime &&
		std::filesystem::file_size(configPath, ec) >= 50u && !ec;

	if (!controllerSwitchReload && !fileChanged)
		return;

	const VRConfig newCfg = VRConfigUtil::LoadFromGameDirectory(candidateType);
	m_LoadedControllerType = candidateType;
	if (fileChanged)
		m_LastConfigMtime = mtime;
	ApplyConfigOnMainThread(newCfg);
	VRConfigUtil::SetGlobalConfigSnapshot(newCfg);
	VRLog::Info("Reloaded VR\\config.txt (%s).", m_LoadedControllerType.c_str());
}
