#include "d3d9_proxy_internal.h"
#include "calibration_overlay.h"
#include "../core/crash_handler.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

// ProxyDirect3DDevice9Ex COM wrapper: MSAA VR eye tracking, depth-stencil substitution, Reset, and Present.

namespace D3D9ProxyInternal
{
	namespace
	{
		// {4F7A319C-2D0B-4B11-9C33-715289AB1044}
		constexpr GUID kEyeSurfaceCleanupGuid =
			{ 0x4f7a319c, 0x2d0b, 0x4b11, { 0x9c, 0x33, 0x71, 0x52, 0x89, 0xab, 0x10, 0x44 } };

		class SurfaceCleanupSentinel final : public IUnknown
		{
		public:
			SurfaceCleanupSentinel(IDirect3DSurface9* surface, std::shared_ptr<ProxyDirect3DDevice9Ex::SurfaceDeathNotifier> notifier)
				: m_Surface(surface), m_Notifier(std::move(notifier))
			{
			}

			HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
			{
				if (!ppv) return E_POINTER;
				if (riid == IID_IUnknown)
				{
					AddRef();
					*ppv = static_cast<IUnknown*>(this);
					return S_OK;
				}
				*ppv = nullptr;
				return E_NOINTERFACE;
			}

			ULONG STDMETHODCALLTYPE AddRef() override
			{
				return m_RefCount.fetch_add(1, std::memory_order_relaxed) + 1;
			}

			ULONG STDMETHODCALLTYPE Release() override
			{
				const ULONG rem = m_RefCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
				if (rem == 0)
				{
					ProxyDirect3DDevice9Ex::DeferredSurfaceReleases deferred{};
					if (m_Notifier)
					{
						std::lock_guard<std::mutex> lock(m_Notifier->mutex);
						if (m_Notifier->device)
							deferred = m_Notifier->device->OnTrackedSurfaceReleased(m_Surface);
					}
					// Release deferred COM surfaces strictly AFTER releasing m_Notifier->mutex to prevent
					// reentrant sentinel Release() calls from self-deadlocking on m_Notifier->mutex.
					if (deferred.msaa)
						deferred.msaa->Release();
					if (deferred.subTex)
						deferred.subTex->Release();
					if (deferred.waterMsaaSurf)
						deferred.waterMsaaSurf->Release();
					if (deferred.waterMsaaDs)
						deferred.waterMsaaDs->Release();
					delete this;
				}
				return rem;
			}

		private:
			std::atomic<ULONG>                                              m_RefCount{ 1 };
			IDirect3DSurface9*                                              m_Surface = nullptr;
			std::shared_ptr<ProxyDirect3DDevice9Ex::SurfaceDeathNotifier>   m_Notifier;
		};
	}

	ProxyDirect3DDevice9Ex::ProxyDirect3DDevice9Ex(
		ProxyDirect3D9Ex*     parent,
		UINT                  adapter,
		HWND                  focusWindow,
		IDirect3DDevice9*     realDevice,
		IDirect3DDevice9Ex*   realDeviceEx,
		ID3D9VkInteropDevice* interopDevice,
		D3DMULTISAMPLE_TYPE   initialRequestedMsaa,
		bool                  extended)
		: m_ParentD3D9(parent)
		, m_Real(realDevice)
		, m_RealEx(realDeviceEx)
		, m_InteropDevice(interopDevice)
		, m_FocusWindow(focusWindow)
		, m_Extended(extended)
		, m_LastRequestedResetAA(initialRequestedMsaa)
	{
		m_DeathNotifier = std::make_shared<SurfaceDeathNotifier>();
		m_DeathNotifier->device = this;

		if (m_InteropDevice)
		{
			CheckMultiGpuAdapterMismatch(adapter);
			D3D9Proxy::RegisterActiveBridge(&m_Bridge);
		}
		if (m_Real)
			m_Real->GetDepthStencilSurface(&m_ImplicitAutoDepthStencil);
	}

	void ProxyDirect3DDevice9Ex::DetachAndReleaseVrSurfaces(VR* vr)
	{
		using Microsoft::WRL::ComPtr;
		ComPtr<IDirect3DSurface9> relLeft, relRight, relBlank, relSubSurf;
		ComPtr<IDirect3DTexture9> relSubTex;
		{
			std::lock_guard<std::mutex> vrLock(GetVrSurfaceMutex());
			relSubSurf.Attach(m_TrackedSubtitlesSurface);
			m_TrackedSubtitlesSurface = nullptr;
			if (vr)
			{
				relLeft.Attach(vr->m_D9LeftEyeSurface);
				relRight.Attach(vr->m_D9RightEyeSurface);
				relBlank.Attach(vr->m_D9BlankSurface);
				relSubTex.Attach(vr->m_D9SubtitlesRawTexture);
				vr->m_D9LeftEyeSurface = nullptr;
				vr->m_D9RightEyeSurface = nullptr;
				vr->m_D9BlankSurface = nullptr;
				vr->m_D9SubtitlesRawTexture = nullptr;
				vr->m_VKLeftEye = SharedTextureHolder{};
				vr->m_VKRightEye = SharedTextureHolder{};
				vr->m_VKBlankTexture = SharedTextureHolder{};
				vr->m_CreatedVRTextures.store(false, std::memory_order_release);
			}
		}
	}

	ProxyDirect3DDevice9Ex::~ProxyDirect3DDevice9Ex()
	{
		const bool ownsVr = m_OwnsVrResources.load(std::memory_order_acquire) ||
			D3D9Proxy::IsPrimaryOrVrOwnerBridge(&m_Bridge);
		D3D9Proxy::UnregisterActiveBridge(&m_Bridge);
		if (m_DeathNotifier)
		{
			std::lock_guard<std::mutex> lock(m_DeathNotifier->mutex);
			m_DeathNotifier->device = nullptr;
		}

		auto gameLease = ownsVr ? Game::AcquireLease() : Game::Lease{};
		VR* const vr = (ownsVr && gameLease) ? gameLease->m_VR : nullptr;
		if (vr)
		{
			vr->ReleaseStartupSplashGpuResources();
			vr->ReleaseCalibrationControllerGpuResources();
		}

		InfraRender::SubtitlesOverlay::OnDeviceReset(m_Real.Get());
		InfraRender::CalibrationOverlay::OnDeviceReset(m_Real.Get());
		ReleaseTrackedVrResources();
		DetachAndReleaseVrSurfaces(vr);
	}

	void ProxyDirect3DDevice9Ex::CheckMultiGpuAdapterMismatch(UINT adapter)
	{
		if (!m_InteropDevice || D3D9Proxy::IsFlatFallbackMode())
			return;

		VkInstance       vkInstance = nullptr;
		VkPhysicalDevice vkPhysDev = nullptr;
		VkDevice         vkDevice = nullptr;
		m_InteropDevice->GetVulkanHandles(&vkInstance, &vkPhysDev, &vkDevice);

		D3DADAPTER_IDENTIFIER9 adapterId{};
		if (m_ParentD3D9 && m_ParentD3D9->GetRawD3D9())
			m_ParentD3D9->GetRawD3D9()->GetAdapterIdentifier(adapter, 0, &adapterId);

		uint64_t hmdPhysDev = 0;
		if (!vkInstance || !D3D9Proxy::QueryOpenVROutputDevice(hmdPhysDev, vkInstance))
			return;
		const uint64_t activePhysDev = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(vkPhysDev));

		if (hmdPhysDev != 0 && activePhysDev != 0 && hmdPhysDev != activePhysDev)
		{
			VRLog::Warn(
				"Multi-GPU mismatch: OpenVR HMD VkPhysicalDevice (0x%llX) != DXVK active adapter '%s' "
				"(VkPhysicalDevice 0x%llX, Vendor 0x%04X, Device 0x%04X). Add dxvk.deviceFilter in dxvk.conf "
				"or assign INFRA to the VR GPU in Windows Graphics Settings.",
				static_cast<unsigned long long>(hmdPhysDev),
				adapterId.Description,
				static_cast<unsigned long long>(activePhysDev),
				adapterId.VendorId,
				adapterId.DeviceId);
			VRLog::LogCriticalError(
				"Multi-GPU mismatch detected: OpenVR HMD uses Vulkan device 0x%llX, DXVK uses '%s' (0x%llX, Vendor 0x%04X, Device 0x%04X). "
				"Assign infra.exe to the VR GPU in Windows Graphics Settings or configure dxvk.deviceFilter.",
				static_cast<unsigned long long>(hmdPhysDev),
				adapterId.Description,
				static_cast<unsigned long long>(activePhysDev),
				adapterId.VendorId,
				adapterId.DeviceId);
		}
		else
		{
			VRLog::Info("Vulkan/OpenVR GPU match verified: adapter '%s' (VkPhysicalDevice 0x%llX).",
				adapterId.Description,
				static_cast<unsigned long long>(activePhysDev));
		}
	}

	void ProxyDirect3DDevice9Ex::SyncFastSlotsLocked()
	{
		IDirect3DSurface9* prevResolved[2] = {
			m_EyeFastSlots[0].resolved,
			m_EyeFastSlots[1].resolved
		};
		const bool prevDirty[2] = {
			m_EyeFastSlots[0].dirty.load(std::memory_order_acquire),
			m_EyeFastSlots[1].dirty.load(std::memory_order_acquire)
		};

		for (size_t i = 0; i < 2; ++i)
		{
			m_EyeFastSlots[i].resolved = nullptr;
			m_EyeFastSlots[i].texture.store(nullptr, std::memory_order_release);
			m_EyeFastSlots[i].msaaSurface = nullptr;
			m_EyeFastSlots[i].dirty.store(false, std::memory_order_release);
		}
		int idx = 0;
		for (auto& kv : m_MsaaEyeRts)
		{
			if (idx < 2)
			{
				bool keepDirty = false;
				for (size_t k = 0; k < 2; ++k)
				{
					if (prevResolved[k] == kv.first)
					{
						keepDirty = prevDirty[k];
						break;
					}
				}
				m_EyeFastSlots[idx].resolved = kv.first;
				m_EyeFastSlots[idx].texture.store(kv.second.parentTexture, std::memory_order_release);
				m_EyeFastSlots[idx].msaaSurface = kv.second.msaaSurface;
				m_EyeFastSlots[idx].dirty.store(keepDirty, std::memory_order_release);
				kv.second.fastSlotIndex = idx;
				++idx;
			}
			else
			{
				kv.second.fastSlotIndex = -1;
			}
		}
		m_HasMsaaFastSlots.store(idx > 0, std::memory_order_release);

		int activeIdx = -1;
		if (m_LogicalRt0)
		{
			auto it = m_MsaaEyeRts.find(m_LogicalRt0);
			if (it != m_MsaaEyeRts.end())
				activeIdx = it->second.fastSlotIndex;
		}
		m_ActiveMsaaSlotIndex.store(activeIdx, std::memory_order_release);
	}

	void ProxyDirect3DDevice9Ex::AttachSurfaceDeathSentinel(IDirect3DSurface9* surface)
	{
		if (!surface || !m_DeathNotifier)
			return;
		IUnknown* existing = nullptr;
		DWORD dataSize = sizeof(existing);
		if (SUCCEEDED(surface->GetPrivateData(kEyeSurfaceCleanupGuid, &existing, &dataSize)) && existing)
		{
			existing->Release();
			return;
		}
		auto* sentinel = new SurfaceCleanupSentinel(surface, m_DeathNotifier);
		surface->SetPrivateData(kEyeSurfaceCleanupGuid, sentinel, sizeof(void*), D3DSPD_IUNKNOWN);
		sentinel->Release();
	}

	ProxyDirect3DDevice9Ex::DeferredSurfaceReleases ProxyDirect3DDevice9Ex::OnTrackedSurfaceReleased(IDirect3DSurface9* surface)
	{
		DeferredSurfaceReleases deferred{};
		if (!surface)
			return deferred;

		{
			std::lock_guard<std::mutex> vrLock(GetVrSurfaceMutex());
			const bool matchedSubtitles = (m_TrackedSubtitlesSurface == surface);
			if (matchedSubtitles)
				m_TrackedSubtitlesSurface = nullptr;

			if (auto gameLease = Game::AcquireLease())
			{
				if (VR* const vr = gameLease->m_VR)
				{
					if (vr->m_D9LeftEyeSurface == surface)
					{
						vr->m_D9LeftEyeSurface = nullptr;
						vr->m_VKLeftEye = SharedTextureHolder{};
						vr->m_CreatedVRTextures.store(false, std::memory_order_release);
					}
					if (vr->m_D9RightEyeSurface == surface)
					{
						vr->m_D9RightEyeSurface = nullptr;
						vr->m_VKRightEye = SharedTextureHolder{};
						vr->m_CreatedVRTextures.store(false, std::memory_order_release);
					}
					if (vr->m_D9BlankSurface == surface)
					{
						vr->m_D9BlankSurface = nullptr;
						vr->m_VKBlankTexture = SharedTextureHolder{};
					}
					if (matchedSubtitles)
					{
						deferred.subTex = vr->m_D9SubtitlesRawTexture;
						vr->m_D9SubtitlesRawTexture = nullptr;
					}
				}
			}
		}

		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			if (m_LogicalRt0 == surface)
			{
				// Never call Release() on `surface` from inside its own death-sentinel callback.
				m_LogicalRt0 = nullptr;
				m_ActiveMsaaSlotIndex.store(-1, std::memory_order_release);
			}
			if (m_TrackedEyeSurfaces[0].load(std::memory_order_acquire) == surface)
				m_TrackedEyeSurfaces[0].store(nullptr, std::memory_order_release);
			if (m_TrackedEyeSurfaces[1].load(std::memory_order_acquire) == surface)
				m_TrackedEyeSurfaces[1].store(nullptr, std::memory_order_release);
			auto it = m_MsaaEyeRts.find(surface);
			if (it != m_MsaaEyeRts.end())
			{
				if (it->second.parentTexture)
					m_TextureToResolvedSurface.erase(it->second.parentTexture);
				deferred.msaa = it->second.msaaSurface;
				m_MsaaEyeRts.erase(it);
				SyncFastSlotsLocked();
			}
			for (size_t wi = 0; wi < 2; ++wi)
			{
				if (m_WaterTrackedSlots[wi].origSurf.load(std::memory_order_acquire) == surface)
				{
					m_WaterRtCaptured.store(false, std::memory_order_release);
					m_WaterTrackedSlots[wi].origSurf.store(nullptr, std::memory_order_release);
					if (m_ActiveWaterResolvedTarget == surface)
					{
						// Never Release `surface` inside its own death-sentinel callback.
						m_ActiveWaterResolvedTarget = nullptr;
						m_ActiveWaterMsaa.store(false, std::memory_order_release);
						m_WaterMsaaDirty.store(false, std::memory_order_release);
					}
					m_WaterTrackedSlots[wi].width  = 0u;
					m_WaterTrackedSlots[wi].height = 0u;
					m_WaterTrackedSlots[wi].format = D3DFMT_UNKNOWN;
				}
			}
			if (m_WaterTrackedSlots[0].origSurf.load(std::memory_order_acquire) == nullptr &&
			    m_WaterTrackedSlots[1].origSurf.load(std::memory_order_acquire) == nullptr)
			{
				deferred.waterMsaaSurf = m_WaterMsaaSurf;
				deferred.waterMsaaDs   = m_WaterMsaaDepthStencil;
				m_WaterMsaaSurf = nullptr;
				m_WaterMsaaDepthStencil = nullptr;
				m_WaterMsaaW = 0u;
				m_WaterMsaaH = 0u;
				m_WaterMsaaFmt = D3DFMT_UNKNOWN;
				m_WaterMsaaDsFmt = D3DFMT_UNKNOWN;
				m_WaterMsaaType = D3DMULTISAMPLE_NONE;
				m_ActiveWaterMsaa.store(false, std::memory_order_release);
				m_WaterMsaaDirty.store(false, std::memory_order_release);
			}
		}
		return deferred;
	}

	void ProxyDirect3DDevice9Ex::ReleaseWaterMsaaResources()
	{
		IDirect3DSurface9* relWaterMsaa = nullptr;
		IDirect3DSurface9* relWaterMsaaDs = nullptr;
		IDirect3DSurface9* relActiveWaterResolved = nullptr;
		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			m_WaterRtCaptured.store(false, std::memory_order_release);
			m_WaterRtCaptureSlot.store(0, std::memory_order_release);
			for (size_t wi = 0; wi < 2; ++wi)
			{
				m_WaterTrackedSlots[wi].origSurf.store(nullptr, std::memory_order_release);
				m_WaterTrackedSlots[wi].width  = 0u;
				m_WaterTrackedSlots[wi].height = 0u;
				m_WaterTrackedSlots[wi].format = D3DFMT_UNKNOWN;
			}
			relWaterMsaa = m_WaterMsaaSurf;
			relWaterMsaaDs = m_WaterMsaaDepthStencil;
			relActiveWaterResolved = m_ActiveWaterResolvedTarget;
			m_WaterMsaaSurf = nullptr;
			m_WaterMsaaDepthStencil = nullptr;
			m_ActiveWaterResolvedTarget = nullptr;
			m_WaterMsaaW = 0u;
			m_WaterMsaaH = 0u;
			m_WaterMsaaFmt = D3DFMT_UNKNOWN;
			m_WaterMsaaDsFmt = D3DFMT_UNKNOWN;
			m_WaterMsaaType = D3DMULTISAMPLE_NONE;
			m_ActiveWaterMsaa.store(false, std::memory_order_release);
			m_WaterMsaaDirty.store(false, std::memory_order_release);
		}
		if (relActiveWaterResolved) relActiveWaterResolved->Release();
		if (relWaterMsaa)           relWaterMsaa->Release();
		if (relWaterMsaaDs)         relWaterMsaaDs->Release();
	}

	void ProxyDirect3DDevice9Ex::CaptureWaterRenderTarget(int slotIndex, IDirect3DSurface9* surface)
	{
		if (!m_Real || !surface || (slotIndex != 1 && slotIndex != 2))
			return;
		const size_t wi = static_cast<size_t>(slotIndex - 1);

		D3DSURFACE_DESC desc{};
		if (FAILED(surface->GetDesc(&desc)) || desc.Width == 0u || desc.Height == 0u)
			return;

		uint32_t waterAA = 0u;
		if (auto gameLease = Game::AcquireLease())
		{
			if (VR* const vr = gameLease->m_VR)
			{
				std::lock_guard<std::mutex> cfgLock(vr->m_ConfigMutex);
				waterAA = VRMath::ComputeWaterMsaaSamples(vr->m_AntiAliasing);
			}
		}
		const D3DMULTISAMPLE_TYPE wantWaterMsaaType = D3D9Proxy::MapSamplesToMultisampleType(waterAA);

		// Fast path: already captured with matching surface, dimensions, format, and MSAA state.
		bool needWaterMsaaAlloc = false;
		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			const bool msaaMatches = (wantWaterMsaaType == D3DMULTISAMPLE_NONE)
				? (m_WaterMsaaSurf == nullptr)
				: (m_WaterMsaaSurf != nullptr &&
				   m_WaterMsaaW == desc.Width &&
				   m_WaterMsaaH == desc.Height &&
				   m_WaterMsaaFmt == desc.Format &&
				   m_WaterMsaaType == wantWaterMsaaType);
			needWaterMsaaAlloc = (wantWaterMsaaType != D3DMULTISAMPLE_NONE) && !msaaMatches;
			if (m_WaterTrackedSlots[wi].origSurf.load(std::memory_order_acquire) == surface &&
			    m_WaterTrackedSlots[wi].width == desc.Width &&
			    m_WaterTrackedSlots[wi].height == desc.Height &&
			    m_WaterTrackedSlots[wi].format == desc.Format &&
			    msaaMatches)
			{
				const bool bothCaptured =
					(m_WaterTrackedSlots[0].origSurf.load(std::memory_order_acquire) != nullptr) &&
					(m_WaterTrackedSlots[1].origSurf.load(std::memory_order_acquire) != nullptr);
				m_WaterRtCaptured.store(bothCaptured, std::memory_order_release);
				return;
			}
		}

		// Allocate shared MSAA stand-in RT for water reflection/refraction (eliminates shoreline stair-step shimmer).
		IDirect3DSurface9* createdWaterMsaa = nullptr;
		if (needWaterMsaaAlloc)
		{
			HRESULT hrMsaa = m_Real->CreateRenderTarget(
				desc.Width, desc.Height, desc.Format, wantWaterMsaaType, 0u, FALSE, &createdWaterMsaa, nullptr);
			if (FAILED(hrMsaa) || !createdWaterMsaa)
			{
				VRLog::Warn("Failed to allocate %ux MSAA stand-in RT for water (%ux%u, fmt %u, hr 0x%08lX).",
					static_cast<unsigned>(waterAA), desc.Width, desc.Height,
					static_cast<unsigned>(desc.Format), static_cast<unsigned long>(hrMsaa));
				createdWaterMsaa = nullptr;
			}
		}

		AttachSurfaceDeathSentinel(surface);

		IDirect3DSurface9* oldWaterMsaa = nullptr;
		IDirect3DSurface9* oldWaterMsaaDs = nullptr;
		bool installedWaterMsaa = false;
		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			m_WaterTrackedSlots[wi].width  = desc.Width;
			m_WaterTrackedSlots[wi].height = desc.Height;
			m_WaterTrackedSlots[wi].format = desc.Format;
			m_WaterTrackedSlots[wi].origSurf.store(surface, std::memory_order_release);

			if (wantWaterMsaaType == D3DMULTISAMPLE_NONE && m_WaterMsaaSurf != nullptr)
			{
				oldWaterMsaa = m_WaterMsaaSurf;
				oldWaterMsaaDs = m_WaterMsaaDepthStencil;
				m_WaterMsaaSurf = nullptr;
				m_WaterMsaaDepthStencil = nullptr;
				m_WaterMsaaW = 0u;
				m_WaterMsaaH = 0u;
				m_WaterMsaaFmt = D3DFMT_UNKNOWN;
				m_WaterMsaaDsFmt = D3DFMT_UNKNOWN;
				m_WaterMsaaType = D3DMULTISAMPLE_NONE;
			}
			else if (createdWaterMsaa != nullptr)
			{
				oldWaterMsaa = m_WaterMsaaSurf;
				oldWaterMsaaDs = m_WaterMsaaDepthStencil;
				m_WaterMsaaSurf = createdWaterMsaa;
				m_WaterMsaaDepthStencil = nullptr;
				m_WaterMsaaW = desc.Width;
				m_WaterMsaaH = desc.Height;
				m_WaterMsaaFmt = desc.Format;
				m_WaterMsaaDsFmt = D3DFMT_UNKNOWN;
				m_WaterMsaaType = wantWaterMsaaType;
				installedWaterMsaa = true;
			}

			const bool bothCaptured =
				(m_WaterTrackedSlots[0].origSurf.load(std::memory_order_acquire) != nullptr) &&
				(m_WaterTrackedSlots[1].origSurf.load(std::memory_order_acquire) != nullptr);
			m_WaterRtCaptured.store(bothCaptured, std::memory_order_release);
		}

		if (oldWaterMsaa)   oldWaterMsaa->Release();
		if (oldWaterMsaaDs) oldWaterMsaaDs->Release();

		if (installedWaterMsaa)
		{
			VRLog::Info("Allocated %ux MSAA stand-in RT for water (%ux%u, fmt %u).",
				static_cast<unsigned>(waterAA), desc.Width, desc.Height, static_cast<unsigned>(desc.Format));
		}
	}

	void ProxyDirect3DDevice9Ex::SyncAlphaToCoverageForCurrentRt(bool onMsaaEyeRt)
	{
		if (!m_Real)
			return;
		// Enforce DXVK Alpha-to-Coverage (ATOC) on MSAA VR eye targets whenever D3DRS_ALPHATESTENABLE is active
		// so $alphatest grates/fences/foliage (e.g. water-basin METAL/GRATE_009D) are MSAA-antialiased even when
		// flatscreen video.txt has mat_antialias < 4.
		constexpr DWORD kAtocFourCc = 0x434F5441u; // MAKEFOURCC('A','T','O','C')
		const bool wantForcedAtoc = onMsaaEyeRt &&
		                            m_AlphaTestEnabled.load(std::memory_order_acquire) &&
		                            !m_AppAtocActive.load(std::memory_order_acquire);
		if (wantForcedAtoc && !m_ForcedAtocActive.load(std::memory_order_acquire))
		{
			m_Real->SetRenderState(D3DRS_ADAPTIVETESS_Y, kAtocFourCc);
			m_ForcedAtocActive.store(true, std::memory_order_release);
		}
		else if (!wantForcedAtoc && m_ForcedAtocActive.load(std::memory_order_acquire))
		{
			m_Real->SetRenderState(D3DRS_ADAPTIVETESS_Y, 0u);
			m_ForcedAtocActive.store(false, std::memory_order_release);
		}
	}

	void ProxyDirect3DDevice9Ex::ResyncAtocShadowState(bool savedAppAtoc, bool savedForcedAtoc)
	{
		if (!m_Real)
			return;
		constexpr DWORD kAtocFourCc = 0x434F5441u; // MAKEFOURCC('A','T','O','C')
		constexpr DWORD kA2m1FourCc = 0x314D3241u; // MAKEFOURCC('A','2','M','1')
		DWORD alphaTest = FALSE;
		DWORD adaptY = 0u;
		if (SUCCEEDED(m_Real->GetRenderState(D3DRS_ALPHATESTENABLE, &alphaTest)))
			m_AlphaTestEnabled.store(alphaTest != FALSE, std::memory_order_release);
		if (SUCCEEDED(m_Real->GetRenderState(D3DRS_ADAPTIVETESS_Y, &adaptY)))
		{
			const bool hwAtoc = (adaptY == kAtocFourCc || adaptY == kA2m1FourCc);
			if (hwAtoc)
			{
				m_AppAtocActive.store(savedAppAtoc, std::memory_order_release);
				m_ForcedAtocActive.store(savedForcedAtoc || !savedAppAtoc, std::memory_order_release);
			}
			else
			{
				m_AppAtocActive.store(false, std::memory_order_release);
				m_ForcedAtocActive.store(false, std::memory_order_release);
			}
		}
		const bool onMsaaRt = (m_ActiveMsaaSlotIndex.load(std::memory_order_acquire) >= 0) ||
		                      m_ActiveWaterMsaa.load(std::memory_order_acquire);
		SyncAlphaToCoverageForCurrentRt(onMsaaRt);
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::SetRenderState(D3DRENDERSTATETYPE State, DWORD Value)
	{
		constexpr DWORD kAtocFourCc = 0x434F5441u; // MAKEFOURCC('A','T','O','C')
		constexpr DWORD kA2m1FourCc = 0x314D3241u; // MAKEFOURCC('A','2','M','1')

		if (State == D3DRS_ADAPTIVETESS_Y)
		{
			const bool appEnables = (Value == kAtocFourCc || Value == kA2m1FourCc);
			m_AppAtocActive.store(appEnables, std::memory_order_release);
			const bool onMsaaRt = (m_ActiveMsaaSlotIndex.load(std::memory_order_acquire) >= 0) ||
			                      m_ActiveWaterMsaa.load(std::memory_order_acquire);
			if (!appEnables && m_AlphaTestEnabled.load(std::memory_order_acquire) && onMsaaRt)
			{
				// Keep or promote forced ATOC while alpha-testing on an MSAA VR eye or water RT
				// (even if the game just disabled its own 'ATOC' before turning off alpha-test).
				if (!m_ForcedAtocActive.load(std::memory_order_acquire))
				{
					m_Real->SetRenderState(D3DRS_ADAPTIVETESS_Y, kAtocFourCc);
					m_ForcedAtocActive.store(true, std::memory_order_release);
				}
				return D3D_OK;
			}
			m_ForcedAtocActive.store(false, std::memory_order_release);
			return m_Real->SetRenderState(State, Value);
		}

		const HRESULT hr = m_Real->SetRenderState(State, Value);
		if (State == D3DRS_ALPHATESTENABLE && SUCCEEDED(hr))
		{
			m_AlphaTestEnabled.store(Value != FALSE, std::memory_order_release);
			const bool onMsaaRt = (m_ActiveMsaaSlotIndex.load(std::memory_order_acquire) >= 0) ||
			                      m_ActiveWaterMsaa.load(std::memory_order_acquire);
			SyncAlphaToCoverageForCurrentRt(onMsaaRt);
		}
		return hr;
	}

	void ProxyDirect3DDevice9Ex::ReleaseTrackedVrResources()
	{
		ReleaseWaterMsaaResources();
		m_AlphaTestEnabled.store(false, std::memory_order_release);
		m_AppAtocActive.store(false, std::memory_order_release);
		m_ForcedAtocActive.store(false, std::memory_order_release);

		IDirect3DSurface9* subSurfToRelease = nullptr;
		{
			std::lock_guard<std::mutex> vrLock(GetVrSurfaceMutex());
			subSurfToRelease = m_TrackedSubtitlesSurface;
			m_TrackedSubtitlesSurface = nullptr;
		}

		std::vector<IDirect3DSurface9*> surfacesToRelease;
		IDirect3DStateBlock9* blitStateBlock = nullptr;
		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			m_ActiveMsaaSlotIndex.store(-1, std::memory_order_release);
			m_HasMsaaFastSlots.store(false, std::memory_order_release);
			m_TrackedEyeSurfaces[0].store(nullptr, std::memory_order_release);
			m_TrackedEyeSurfaces[1].store(nullptr, std::memory_order_release);
			m_EyesRenderedSincePresent.store(false, std::memory_order_release);
			for (size_t i = 0; i < 2; ++i)
			{
				m_EyeFastSlots[i].resolved = nullptr;
				m_EyeFastSlots[i].texture.store(nullptr, std::memory_order_release);
				m_EyeFastSlots[i].msaaSurface = nullptr;
				m_EyeFastSlots[i].dirty.store(false, std::memory_order_release);
			}
			surfacesToRelease.reserve(m_MsaaEyeRts.size() + 4u);
			for (auto& kv : m_MsaaEyeRts)
			{
				if (kv.second.msaaSurface)
					surfacesToRelease.push_back(kv.second.msaaSurface);
			}
			m_MsaaEyeRts.clear();
			m_TextureToResolvedSurface.clear();

			blitStateBlock = m_BlitStateBlock;
			m_BlitStateBlock = nullptr;

			auto takeSurface = [&](IDirect3DSurface9*& member) {
				if (member)
				{
					surfacesToRelease.push_back(member);
					member = nullptr;
				}
			};
			takeSurface(m_VrMsaaDepthStencil);
			m_VrMsaaDepthStencilW = 0u;
			m_VrMsaaDepthStencilH = 0u;
			m_VrMsaaDepthStencilFmt = D3DFMT_UNKNOWN;
			m_VrMsaaDepthStencilType = D3DMULTISAMPLE_NONE;
			takeSurface(m_LogicalRt0);
			takeSurface(m_LogicalDepthStencil);
			takeSurface(m_ImplicitAutoDepthStencil);
			m_HasExplicitDepthStencil = false;
		}

		if (blitStateBlock)
			blitStateBlock->Release();
		if (subSurfToRelease)
			subSurfToRelease->Release();
		for (IDirect3DSurface9* surf : surfacesToRelease)
			surf->Release();
	}

	void ProxyDirect3DDevice9Ex::ResolveEyeSurfaceIfDirty(IDirect3DSurface9* resolvedSurface)
	{
		if (!resolvedSurface)
			return;

		IDirect3DSurface9* msaaSurf = nullptr;
		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			auto it = m_MsaaEyeRts.find(resolvedSurface);
			if (it == m_MsaaEyeRts.end() || !it->second.msaaSurface)
				return;
			const int fs = it->second.fastSlotIndex;
			if (fs < 0 || fs >= 2 || !m_EyeFastSlots[fs].dirty.exchange(false, std::memory_order_acq_rel))
				return;
			msaaSurf = it->second.msaaSurface;
			msaaSurf->AddRef();
			resolvedSurface->AddRef();
		}

		m_Real->StretchRect(msaaSurf, nullptr, resolvedSurface, nullptr, D3DTEXF_NONE);
		msaaSurf->Release();
		resolvedSurface->Release();
	}

	void ProxyDirect3DDevice9Ex::ResolveAllDirtyEyeSurfaces()
	{
		std::vector<std::pair<IDirect3DSurface9*, IDirect3DSurface9*>> pending;

		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			pending.reserve(m_MsaaEyeRts.size());
			for (auto& kv : m_MsaaEyeRts)
			{
				const int fs = kv.second.fastSlotIndex;
				if (kv.second.msaaSurface && fs >= 0 && fs < 2 &&
				    m_EyeFastSlots[fs].dirty.exchange(false, std::memory_order_acq_rel))
				{
					kv.second.msaaSurface->AddRef();
					kv.first->AddRef();
					pending.push_back({ kv.second.msaaSurface, kv.first });
				}
			}
		}

		for (const auto& pair : pending)
		{
			m_Real->StretchRect(pair.first, nullptr, pair.second, nullptr, D3DTEXF_NONE);
			pair.first->Release();
			pair.second->Release();
		}
	}

	IDirect3DSurface9* ProxyDirect3DDevice9Ex::ResolveDepthStencilForCurrentRt0(IDirect3DSurface9* requestedDs)
	{
		if (!requestedDs)
			return nullptr;

		// Lock-free fast exit for all non-MSAA render targets (avoids m_StateMutex and DXVK COM queries).
		const bool eyeMsaaActive = (m_ActiveMsaaSlotIndex.load(std::memory_order_acquire) >= 0);
		if (!eyeMsaaActive && !m_ActiveWaterMsaa.load(std::memory_order_acquire))
		{
			requestedDs->AddRef();
			return requestedDs;
		}

		bool forWaterMsaa = false;
		uint32_t rtWidth = 0;
		uint32_t rtHeight = 0;
		D3DMULTISAMPLE_TYPE rtMsaaType = D3DMULTISAMPLE_NONE;
		IDirect3DSurface9* cachedDs = nullptr;
		uint32_t cachedW = 0u;
		uint32_t cachedH = 0u;
		D3DFORMAT cachedFmt = D3DFMT_UNKNOWN;
		D3DMULTISAMPLE_TYPE cachedType = D3DMULTISAMPLE_NONE;
		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			if (!m_LogicalRt0)
			{
				requestedDs->AddRef();
				return requestedDs;
			}
			auto rtIt = m_MsaaEyeRts.find(m_LogicalRt0);
			if (rtIt != m_MsaaEyeRts.end() && rtIt->second.msaaType != D3DMULTISAMPLE_NONE)
			{
				rtWidth = rtIt->second.width;
				rtHeight = rtIt->second.height;
				rtMsaaType = rtIt->second.msaaType;
				if (m_VrMsaaDepthStencil)
				{
					cachedDs = m_VrMsaaDepthStencil;
					cachedDs->AddRef();
					cachedW = m_VrMsaaDepthStencilW;
					cachedH = m_VrMsaaDepthStencilH;
					cachedFmt = m_VrMsaaDepthStencilFmt;
					cachedType = m_VrMsaaDepthStencilType;
				}
			}
			else if (m_ActiveWaterMsaa.load(std::memory_order_acquire) && m_WaterMsaaSurf != nullptr && m_WaterMsaaType != D3DMULTISAMPLE_NONE)
			{
				forWaterMsaa = true;
				rtWidth = m_WaterMsaaW;
				rtHeight = m_WaterMsaaH;
				rtMsaaType = m_WaterMsaaType;
				if (m_WaterMsaaDepthStencil)
				{
					cachedDs = m_WaterMsaaDepthStencil;
					cachedDs->AddRef();
					cachedW = m_WaterMsaaW;
					cachedH = m_WaterMsaaH;
					cachedFmt = m_WaterMsaaDsFmt;
					cachedType = m_WaterMsaaType;
				}
			}
			else
			{
				requestedDs->AddRef();
				return requestedDs;
			}
		}

		// Query COM properties outside m_StateMutex so we never hold m_StateMutex across DXVK's internal device lock.
		bool requestedIsTexture = false;
		{
			IDirect3DTexture9* parentTex = nullptr;
			if (SUCCEEDED(requestedDs->GetContainer(IID_IDirect3DTexture9, reinterpret_cast<void**>(&parentTex))) && parentTex)
			{
				parentTex->Release();
				requestedIsTexture = true;
				if (!forWaterMsaa)
				{
					if (cachedDs)
						cachedDs->Release();
					requestedDs->AddRef();
					return requestedDs;
				}
			}
		}

		D3DSURFACE_DESC dsDesc{};
		D3DFORMAT targetDsFmt = D3DFMT_D24S8;
		if (!requestedIsTexture && SUCCEEDED(requestedDs->GetDesc(&dsDesc)))
		{
			targetDsFmt = dsDesc.Format;
			if (dsDesc.MultiSampleType == rtMsaaType &&
				dsDesc.Width == rtWidth &&
				dsDesc.Height == rtHeight)
			{
				if (cachedDs)
					cachedDs->Release();
				requestedDs->AddRef();
				return requestedDs;
			}
		}
		else if (!forWaterMsaa)
		{
			if (cachedDs)
				cachedDs->Release();
			requestedDs->AddRef();
			return requestedDs;
		}

		if (cachedDs)
		{
			if (cachedType == rtMsaaType &&
				cachedW == rtWidth &&
				cachedH == rtHeight &&
				cachedFmt == targetDsFmt)
			{
				return cachedDs;
			}
			cachedDs->Release();
			cachedDs = nullptr;
		}

		// Create the MSAA depth/stencil surface outside m_StateMutex to prevent lock-order inversion with DXVK.
		// Discard = FALSE for VR eyes preserves depth & stencil across temporary RT switches (e.g. glow);
		// water passes always clear depth before rendering so Discard = TRUE is safe and fast.
		IDirect3DSurface9* createdDs = nullptr;
		HRESULT hr = m_Real->CreateDepthStencilSurface(
			rtWidth,
			rtHeight,
			targetDsFmt,
			rtMsaaType,
			0,
			forWaterMsaa ? TRUE : FALSE,
			&createdDs,
			nullptr);
		if (FAILED(hr) || !createdDs)
		{
			VRLog::Warn("Failed to create %ux %s MSAA depth/stencil surface (%ux%u, fmt %u, hr 0x%08lX).",
				D3D9Proxy::MapMultisampleTypeToSamples(rtMsaaType),
				forWaterMsaa ? "water" : "VR",
				rtWidth,
				rtHeight,
				static_cast<unsigned>(targetDsFmt),
				static_cast<unsigned long>(hr));
			requestedDs->AddRef();
			return requestedDs;
		}

		IDirect3DSurface9* staleDsToRelease = nullptr;
		IDirect3DSurface9* resultDs = nullptr;
		bool installedNew = false;
		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			if (forWaterMsaa)
			{
				if (m_ActiveWaterMsaa.load(std::memory_order_acquire) && m_WaterMsaaSurf != nullptr &&
				    m_WaterMsaaType == rtMsaaType && m_WaterMsaaW == rtWidth && m_WaterMsaaH == rtHeight)
				{
					staleDsToRelease = m_WaterMsaaDepthStencil;
					m_WaterMsaaDepthStencil = createdDs;
					m_WaterMsaaDsFmt = targetDsFmt;
					m_WaterMsaaDepthStencil->AddRef();
					resultDs = m_WaterMsaaDepthStencil;
					installedNew = true;
				}
				else
				{
					staleDsToRelease = createdDs;
					requestedDs->AddRef();
					resultDs = requestedDs;
				}
			}
			else
			{
				auto rtIt = m_LogicalRt0 ? m_MsaaEyeRts.find(m_LogicalRt0) : m_MsaaEyeRts.end();
				if (rtIt != m_MsaaEyeRts.end() &&
					rtIt->second.msaaType == rtMsaaType &&
					rtIt->second.width == rtWidth &&
					rtIt->second.height == rtHeight)
				{
					staleDsToRelease = m_VrMsaaDepthStencil;
					m_VrMsaaDepthStencil = createdDs;
					m_VrMsaaDepthStencilW = rtWidth;
					m_VrMsaaDepthStencilH = rtHeight;
					m_VrMsaaDepthStencilFmt = targetDsFmt;
					m_VrMsaaDepthStencilType = rtMsaaType;
					m_VrMsaaDepthStencil->AddRef();
					resultDs = m_VrMsaaDepthStencil;
					installedNew = true;
				}
				else
				{
					staleDsToRelease = createdDs;
					requestedDs->AddRef();
					resultDs = requestedDs;
				}
			}
		}

		if (staleDsToRelease)
			staleDsToRelease->Release();

		if (installedNew)
		{
			VRLog::Info("Created %ux %s MSAA depth/stencil surface (%ux%u).",
				D3D9Proxy::MapMultisampleTypeToSamples(rtMsaaType),
				forWaterMsaa ? "water" : "VR",
				rtWidth,
				rtHeight);
		}
		return resultDs;
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::QueryInterface(REFIID riid, void** ppvObj)
	{
		if (!ppvObj)
			return E_POINTER;

		if (!m_Extended && riid == IID_IDirect3DDevice9Ex)
		{
			*ppvObj = nullptr;
			return E_NOINTERFACE;
		}

		if (riid == IID_IUnknown || riid == IID_IDirect3DDevice9 || (m_Extended && riid == IID_IDirect3DDevice9Ex))
		{
			AddRef();
			*ppvObj = (m_Extended && riid == IID_IDirect3DDevice9Ex)
				? static_cast<void*>(static_cast<IDirect3DDevice9Ex*>(this))
				: static_cast<void*>(static_cast<IDirect3DDevice9*>(this));
			return S_OK;
		}

		if (riid == __uuidof(ID3D9VkInteropDevice))
		{
			if (m_InteropDevice)
			{
				m_InteropDevice.CopyTo(reinterpret_cast<ID3D9VkInteropDevice**>(ppvObj));
				return S_OK;
			}
			*ppvObj = nullptr;
			return E_NOINTERFACE;
		}

		*ppvObj = nullptr;
		return E_NOINTERFACE;
	}

	ULONG STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::AddRef()
	{
		return m_RefCount.fetch_add(1, std::memory_order_relaxed) + 1;
	}

	ULONG STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::Release()
	{
		const ULONG rem = m_RefCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
		if (rem == 0)
		{
			D3D9Proxy::UnregisterActiveBridge(&m_Bridge);
			delete this;
		}
		return rem;
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::GetDirect3D(IDirect3D9** ppD3D9)
	{
		if (!ppD3D9)
			return D3DERR_INVALIDCALL;
		if (!m_ParentD3D9)
		{
			*ppD3D9 = nullptr;
			return D3DERR_INVALIDCALL;
		}
		m_ParentD3D9->AddRef();
		*ppD3D9 = static_cast<IDirect3D9*>(m_ParentD3D9.Get());
		return D3D_OK;
	}

	HRESULT ProxyDirect3DDevice9Ex::HandleResetCommon(
		D3DPRESENT_PARAMETERS* pPresentationParameters,
		D3DDISPLAYMODEEX*      pFullscreenDisplayMode,
		bool                   useEx)
	{
		thread_local static bool s_StackGuaranteeInstalled = false;
		if (!s_StackGuaranteeInstalled)
		{
			s_StackGuaranteeInstalled = true;
			CrashHandler::InstallThreadStackGuarantee();
		}

		const D3DMULTISAMPLE_TYPE reqMsaa = pPresentationParameters
			? ClampResetMsaa(pPresentationParameters->MultiSampleType)
			: D3DMULTISAMPLE_NONE;

		const bool ownsVr = m_OwnsVrResources.load(std::memory_order_acquire) ||
			D3D9Proxy::IsPrimaryOrVrOwnerBridge(&m_Bridge);

		// Work on a local copy of D3DPRESENT_PARAMETERS in VR mode so we never clobber the caller's
		// requested MultiSampleType across Reset() retries or struct reuse.
		D3DPRESENT_PARAMETERS localPP{};
		D3DPRESENT_PARAMETERS* passPP = pPresentationParameters;
		const bool usingLocalVrPP = (ownsVr && !D3D9Proxy::IsFlatFallbackMode() && pPresentationParameters != nullptr);
		if (ownsVr && !D3D9Proxy::IsFlatFallbackMode())
		{
			uint32_t vrWidth = 0, vrHeight = 0;
			D3D9Proxy::GetConfiguredVRRenderTargetSize(&vrWidth, &vrHeight);
			if (usingLocalVrPP)
			{
				localPP = *pPresentationParameters;
				if (vrWidth > 0 && vrHeight > 0)
				{
					localPP.BackBufferWidth = vrWidth;
					localPP.BackBufferHeight = vrHeight;
				}
				localPP.Windowed = TRUE;
				localPP.FullScreen_RefreshRateInHz = 0;
				localPP.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
				localPP.MultiSampleType = D3DMULTISAMPLE_NONE;
				localPP.MultiSampleQuality = 0;
				passPP = &localPP;
				pFullscreenDisplayMode = nullptr;
				D3D9Proxy::EnforceVRWindowedMode(localPP.hDeviceWindow ? localPP.hDeviceWindow : m_FocusWindow);
			}
			else
			{
				D3D9Proxy::EnforceVRWindowedMode(m_FocusWindow);
			}
		}

		auto gameLease = ownsVr ? Game::AcquireLease() : Game::Lease{};
		VR* const resetVr = (ownsVr && gameLease) ? gameLease->m_VR : nullptr;
		if (resetVr)
		{
			resetVr->ReleaseStartupSplashGpuResources();
			resetVr->ReleaseCalibrationControllerGpuResources();
			resetVr->ClearPendingFrames();
		}

		// Unbind any active custom MSAA RT / MRT / VR MSAA depth-stencil before releasing D3DPOOL_DEFAULT
		// resources and calling m_Real->Reset() so D3D9/DXVK does not reject Reset() with D3DERR_INVALIDCALL.
		if (m_Real)
		{
			Microsoft::WRL::ComPtr<IDirect3DSurface9> bb0;
			if (SUCCEEDED(m_Real->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb0)) && bb0)
				m_Real->SetRenderTarget(0, bb0.Get());
			for (DWORD rtIdx = 1; rtIdx < 4; ++rtIdx)
				m_Real->SetRenderTarget(rtIdx, nullptr);
			m_Real->SetDepthStencilSurface(nullptr);
		}

		// Always release D3DPOOL_DEFAULT subtitle/VR resources owned by this device before m_Real->Reset().
		InfraRender::SubtitlesOverlay::OnDeviceReset(m_Real.Get());
		InfraRender::CalibrationOverlay::OnDeviceReset(m_Real.Get());
		ReleaseTrackedVrResources();
		DetachAndReleaseVrSurfaces(resetVr);

		if (resetVr)
		{
			resetVr->m_RenderedNewFrame = false;
			resetVr->ClearPendingFrames();
		}

		m_InScene.store(false, std::memory_order_release);
		m_ClearDesktopFrames.store(2u, std::memory_order_release);

		HRESULT hr = E_FAIL;
		if (useEx && m_RealEx)
			hr = m_RealEx->ResetEx(passPP, pFullscreenDisplayMode);
		else
			hr = m_Real->Reset(passPP);

		if (SUCCEEDED(hr))
		{
			if (usingLocalVrPP)
			{
				if (pPresentationParameters->BackBufferWidth == 0)
					pPresentationParameters->BackBufferWidth = localPP.BackBufferWidth;
				if (pPresentationParameters->BackBufferHeight == 0)
					pPresentationParameters->BackBufferHeight = localPP.BackBufferHeight;
				if (pPresentationParameters->BackBufferFormat == D3DFMT_UNKNOWN)
					pPresentationParameters->BackBufferFormat = localPP.BackBufferFormat;
				if (pPresentationParameters->BackBufferCount == 0)
					pPresentationParameters->BackBufferCount = localPP.BackBufferCount;
			}
			if (pPresentationParameters && resetVr &&
			    m_LastRequestedResetAA != D3DMULTISAMPLE_FORCE_DWORD && reqMsaa != m_LastRequestedResetAA)
			{
				const uint32_t newAA = D3D9Proxy::MapMultisampleTypeToSamples(reqMsaa);
				{
					std::lock_guard<std::mutex> cfgLock(resetVr->m_ConfigMutex);
					resetVr->m_AntiAliasing = newAA;
					resetVr->m_AntiAliasingLocked = newAA;
					resetVr->m_HasLockedAntiAliasing = true;
					resetVr->m_AntiAliasingConfig = newAA;
				}
				m_LastRequestedResetAA = reqMsaa;
				VRLog::Info("D3D9 %s: Updating VR MSAA to %ux.", useEx ? "ResetEx" : "Reset", newAA);
			}

			IDirect3DSurface9* newImplicitDs = nullptr;
			m_Real->GetDepthStencilSurface(&newImplicitDs);
			IDirect3DSurface9* oldImplicitDs = nullptr;
			{
				std::lock_guard<std::mutex> lock(m_StateMutex);
				oldImplicitDs = m_ImplicitAutoDepthStencil;
				m_ImplicitAutoDepthStencil = newImplicitDs;
				m_HasExplicitDepthStencil = false;
			}
			if (oldImplicitDs)
				oldImplicitDs->Release();
		}
		return hr;
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::Reset(D3DPRESENT_PARAMETERS* pPresentationParameters)
	{
		return HandleResetCommon(pPresentationParameters, nullptr, false);
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::ResetEx(D3DPRESENT_PARAMETERS* pPresentationParameters, D3DDISPLAYMODEEX* pFullscreenDisplayMode)
	{
		return HandleResetCommon(pPresentationParameters, pFullscreenDisplayMode, true);
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::CreateTexture(
		UINT                Width,
		UINT                Height,
		UINT                Levels,
		DWORD               Usage,
		D3DFORMAT           Format,
		D3DPOOL             Pool,
		IDirect3DTexture9** ppTexture,
		HANDLE*             pSharedHandle)
	{
		HRESULT hr = m_Real->CreateTexture(Width, Height, Levels, Usage, Format, Pool, ppTexture, pSharedHandle);
		if (FAILED(hr) || !ppTexture || !*ppTexture || D3D9Proxy::IsFlatFallbackMode())
			return hr;

		auto gameLease = Game::AcquireLease();
		VR* const vr = gameLease ? gameLease->m_VR : nullptr;
		if (!vr || !(Usage & D3DUSAGE_RENDERTARGET) || Width == 0 || Height == 0)
			return hr;

		const int texId = vr->m_CreatingTextureID.load(std::memory_order_acquire);
		if (texId != VR::Texture_LeftEye && texId != VR::Texture_RightEye &&
		    texId != VR::Texture_Blank && texId != VR::Texture_Subtitles)
			return hr;

		IDirect3DSurface9* resolvedSurface = nullptr;
		if (FAILED((*ppTexture)->GetSurfaceLevel(0, &resolvedSurface)) || !resolvedSurface)
			return hr;

		// Hold strong COM references under GetVrSurfaceMutex() so render-thread AddRef() can never
		// race with refcount 1->0 destruction; released deterministically on replacement, Reset(), or teardown.
		m_OwnsVrResources.store(true, std::memory_order_release);
		if (m_InteropDevice)
			D3D9Proxy::SetVrOwnerBridge(&m_Bridge);
		AttachSurfaceDeathSentinel(resolvedSurface);

		auto eraseStaleEyeSlot = [&](IDirect3DSurface9* oldSurf)
		{
			if (!oldSurf || oldSurf == resolvedSurface)
				return;
			IDirect3DSurface9* staleMsaa = nullptr;
			{
				std::lock_guard<std::mutex> lock(m_StateMutex);
				auto it = m_MsaaEyeRts.find(oldSurf);
				if (it != m_MsaaEyeRts.end())
				{
					if (it->second.parentTexture)
						m_TextureToResolvedSurface.erase(it->second.parentTexture);
					staleMsaa = it->second.msaaSurface;
					m_MsaaEyeRts.erase(it);
					SyncFastSlotsLocked();
				}
			}
			if (staleMsaa)
				staleMsaa->Release();
		};

		SharedTextureHolder acquiredHolder{};
		if (texId == VR::Texture_LeftEye || texId == VR::Texture_RightEye || texId == VR::Texture_Blank)
			m_Bridge.AcquireSurfaceVulkanData(resolvedSurface, acquiredHolder);

		IDirect3DSurface9* oldEyeSurface = nullptr;
		IDirect3DSurface9* oldOtherSurface = nullptr;
		IDirect3DTexture9* oldSubTex = nullptr;
		if (texId == VR::Texture_Subtitles)
			(*ppTexture)->AddRef();
		{
			std::lock_guard<std::mutex> vrLock(GetVrSurfaceMutex());
			if (texId == VR::Texture_LeftEye)
			{
				oldEyeSurface = vr->m_D9LeftEyeSurface;
				vr->m_D9LeftEyeSurface = resolvedSurface;
				vr->m_VKLeftEye = acquiredHolder;
				m_TrackedEyeSurfaces[0].store(resolvedSurface, std::memory_order_release);
			}
			else if (texId == VR::Texture_RightEye)
			{
				oldEyeSurface = vr->m_D9RightEyeSurface;
				vr->m_D9RightEyeSurface = resolvedSurface;
				vr->m_VKRightEye = acquiredHolder;
				m_TrackedEyeSurfaces[1].store(resolvedSurface, std::memory_order_release);
			}
			else if (texId == VR::Texture_Blank)
			{
				oldOtherSurface = vr->m_D9BlankSurface;
				vr->m_D9BlankSurface = resolvedSurface;
				vr->m_VKBlankTexture = acquiredHolder;
			}
			else if (texId == VR::Texture_Subtitles)
			{
				oldOtherSurface = m_TrackedSubtitlesSurface;
				m_TrackedSubtitlesSurface = resolvedSurface;
				oldSubTex = vr->m_D9SubtitlesRawTexture;
				vr->m_D9SubtitlesRawTexture = *ppTexture;
			}

			if (vr->m_LeftEyeTexture && vr->m_RightEyeTexture &&
			    vr->m_D9LeftEyeSurface && vr->m_D9RightEyeSurface)
			{
				vr->m_CreatedVRTextures.store(true, std::memory_order_release);
			}
		}
		if (oldEyeSurface)
		{
			eraseStaleEyeSlot(oldEyeSurface);
			oldEyeSurface->Release();
		}
		if (oldOtherSurface)
			oldOtherSurface->Release();
		if (oldSubTex)
			oldSubTex->Release();

		uint32_t activeAA = 0u;
		{
			std::lock_guard<std::mutex> cfgLock(vr->m_ConfigMutex);
			activeAA = vr->m_AntiAliasing;
		}
		if ((texId == VR::Texture_LeftEye || texId == VR::Texture_RightEye) && activeAA > 1u)
		{
			const D3DMULTISAMPLE_TYPE msaaType = D3D9Proxy::MapSamplesToMultisampleType(activeAA);
			if (msaaType != D3DMULTISAMPLE_NONE)
			{
				IDirect3DSurface9* msaaSurf = nullptr;
				if (SUCCEEDED(m_Real->CreateRenderTarget(Width, Height, Format, msaaType, 0, FALSE, &msaaSurf, nullptr)) && msaaSurf)
				{
					IDirect3DSurface9* prevMsaa = nullptr;
					{
						std::lock_guard<std::mutex> lock(m_StateMutex);
						auto oldIt = m_MsaaEyeRts.find(resolvedSurface);
						if (oldIt != m_MsaaEyeRts.end())
						{
							if (oldIt->second.parentTexture && oldIt->second.parentTexture != *ppTexture)
								m_TextureToResolvedSurface.erase(oldIt->second.parentTexture);
							if (oldIt->second.msaaSurface)
								prevMsaa = oldIt->second.msaaSurface;
						}

						MsaaEyeSlot slot{};
						slot.msaaSurface = msaaSurf;
						slot.parentTexture = *ppTexture;
						slot.width = Width;
						slot.height = Height;
						slot.format = Format;
						slot.msaaType = msaaType;
						m_MsaaEyeRts[resolvedSurface] = slot;
						m_TextureToResolvedSurface[*ppTexture] = resolvedSurface;
						SyncFastSlotsLocked();
					}
					if (prevMsaa)
						prevMsaa->Release();

					VRLog::Info("Allocated %ux MSAA stand-in RT for VR eye (%ux%u, fmt %u).",
						static_cast<unsigned>(activeAA), Width, Height, static_cast<unsigned>(Format));
				}
			}
		}

		return hr;
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::SetRenderTarget(DWORD RenderTargetIndex, IDirect3DSurface9* pRenderTarget)
	{
		if (RenderTargetIndex != 0)
			return m_Real->SetRenderTarget(RenderTargetIndex, pRenderTarget);

		// One-time synchronous capture of _rt_WaterReflection / _rt_WaterRefraction (under ScopedMaterialSystemLock).
		const int captureSlot = m_WaterRtCaptureSlot.load(std::memory_order_acquire);
		if ((captureSlot == 1 || captureSlot == 2) && pRenderTarget != nullptr)
			CaptureWaterRenderTarget(captureSlot, pRenderTarget);

		// Resolve finished MSAA water pass into its backing texture before leaving the water RT.
		if (m_ActiveWaterMsaa.load(std::memory_order_acquire) && m_WaterMsaaDirty.load(std::memory_order_acquire))
		{
			IDirect3DSurface9* resolveSrc = nullptr;
			IDirect3DSurface9* resolveDst = nullptr;
			{
				std::lock_guard<std::mutex> lock(m_StateMutex);
				if (m_ActiveWaterMsaa.load(std::memory_order_acquire) && m_WaterMsaaDirty.load(std::memory_order_acquire) && m_LogicalRt0 != pRenderTarget &&
				    m_WaterMsaaSurf != nullptr && m_ActiveWaterResolvedTarget != nullptr)
				{
					resolveSrc = m_WaterMsaaSurf;
					resolveDst = m_ActiveWaterResolvedTarget;
					resolveSrc->AddRef();
					resolveDst->AddRef();
					m_WaterMsaaDirty.store(false, std::memory_order_release);
				}
			}
			if (resolveSrc && resolveDst)
				m_Real->StretchRect(resolveSrc, nullptr, resolveDst, nullptr, D3DTEXF_NONE);
			if (resolveSrc) resolveSrc->Release();
			if (resolveDst) resolveDst->Release();
		}

		// MSAA eye surfaces are resolved lazily on actual read (SetTexture / StretchRect / GetRenderTargetData / Present / Submit)
		// to avoid redundant ~215 MB 4x-MSAA resolves and Vulkan render-pass splits on every intermediate RT switch.
		IDirect3DSurface9* targetToBind = pRenderTarget;
		IDirect3DSurface9* dsToBind = nullptr;
		bool dsNeedsRebind = false;

		IDirect3DSurface9* msaaTargetRef = nullptr;
		IDirect3DSurface9* waterMsaaBindRef = nullptr;
		IDirect3DSurface9* prevLogicalRt0 = nullptr;
		IDirect3DSurface9* prevWaterResolved = nullptr;
		int newActiveFastSlot = -1;
		int prevActiveFastSlot = -1;
		bool prevWaterMsaa = false;
		bool newWaterMsaa = false;
		bool rtChanged = false;
		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			prevActiveFastSlot = m_ActiveMsaaSlotIndex.load(std::memory_order_relaxed);
			prevWaterMsaa = m_ActiveWaterMsaa.load(std::memory_order_relaxed);
			prevWaterResolved = m_ActiveWaterResolvedTarget;
			if (m_LogicalRt0 != pRenderTarget)
			{
				rtChanged = true;
				prevLogicalRt0 = m_LogicalRt0;
				m_LogicalRt0 = pRenderTarget;
				if (m_LogicalRt0)
					m_LogicalRt0->AddRef();
			}

			IDirect3DSurface9* newWaterResolved = nullptr;
			if (pRenderTarget)
			{
				auto it = m_MsaaEyeRts.find(pRenderTarget);
				if (it != m_MsaaEyeRts.end() && it->second.msaaSurface)
				{
					msaaTargetRef = it->second.msaaSurface;
					msaaTargetRef->AddRef();
					targetToBind = msaaTargetRef;
					newActiveFastSlot = it->second.fastSlotIndex;
				}
				else if (m_WaterMsaaSurf != nullptr)
				{
					for (size_t wi = 0; wi < 2; ++wi)
					{
						if (m_WaterTrackedSlots[wi].origSurf.load(std::memory_order_relaxed) == pRenderTarget &&
						    m_WaterTrackedSlots[wi].width == m_WaterMsaaW &&
						    m_WaterTrackedSlots[wi].height == m_WaterMsaaH &&
						    m_WaterTrackedSlots[wi].format == m_WaterMsaaFmt)
						{
							waterMsaaBindRef = m_WaterMsaaSurf;
							waterMsaaBindRef->AddRef();
							targetToBind = waterMsaaBindRef;
							newWaterMsaa = true;
							newWaterResolved = pRenderTarget;
							newWaterResolved->AddRef();
							break;
						}
					}
				}
			}
			m_ActiveMsaaSlotIndex.store(newActiveFastSlot, std::memory_order_release);
			m_ActiveWaterMsaa.store(newWaterMsaa, std::memory_order_release);
			m_ActiveWaterResolvedTarget = newWaterResolved;
			if (!newWaterMsaa)
				m_WaterMsaaDirty.store(false, std::memory_order_release);

			// Only rebind depth-stencil when transitioning into, out of, or between MSAA eye/water targets.
			if (prevActiveFastSlot >= 0 || newActiveFastSlot >= 0 || prevWaterMsaa || newWaterMsaa)
			{
				if (m_LogicalDepthStencil)
				{
					dsToBind = m_LogicalDepthStencil;
					dsToBind->AddRef();
					dsNeedsRebind = true;
				}
				else if (!m_HasExplicitDepthStencil && m_ImplicitAutoDepthStencil)
				{
					dsToBind = m_ImplicitAutoDepthStencil;
					dsToBind->AddRef();
					dsNeedsRebind = true;
				}
			}
		}

		const HRESULT hr = m_Real->SetRenderTarget(0, targetToBind);
		if (msaaTargetRef)
			msaaTargetRef->Release();
		if (waterMsaaBindRef)
			waterMsaaBindRef->Release();

		if (SUCCEEDED(hr) && pRenderTarget && !m_InInternalPresentDraw.load(std::memory_order_acquire))
		{
			if (pRenderTarget == m_TrackedEyeSurfaces[0].load(std::memory_order_acquire) ||
			    pRenderTarget == m_TrackedEyeSurfaces[1].load(std::memory_order_acquire))
			{
				m_EyesRenderedSincePresent.store(true, std::memory_order_release);
			}
		}

		IDirect3DSurface9* failedLogicalRt0 = nullptr;
		IDirect3DSurface9* failedWaterResolved = nullptr;
		if (FAILED(hr) && rtChanged)
		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			if (m_LogicalRt0 == pRenderTarget)
			{
				failedLogicalRt0 = m_LogicalRt0;
				m_LogicalRt0 = prevLogicalRt0;
				prevLogicalRt0 = nullptr;
				m_ActiveMsaaSlotIndex.store(prevActiveFastSlot, std::memory_order_release);
				failedWaterResolved = m_ActiveWaterResolvedTarget;
				m_ActiveWaterResolvedTarget = prevWaterResolved;
				prevWaterResolved = nullptr;
				m_ActiveWaterMsaa.store(prevWaterMsaa, std::memory_order_release);
			}
		}
		if (failedLogicalRt0)
			failedLogicalRt0->Release();
		if (failedWaterResolved)
			failedWaterResolved->Release();
		if (prevLogicalRt0)
			prevLogicalRt0->Release();
		if (prevWaterResolved)
			prevWaterResolved->Release();

		if (SUCCEEDED(hr) && dsNeedsRebind)
		{
			IDirect3DSurface9* resolvedDs = ResolveDepthStencilForCurrentRt0(dsToBind);
			m_Real->SetDepthStencilSurface(resolvedDs);
			if (resolvedDs)
				resolvedDs->Release();
		}
		const bool onAnyMsaaRt = (newActiveFastSlot >= 0) || newWaterMsaa;
		if (SUCCEEDED(hr) && onAnyMsaaRt)
			m_Real->SetRenderState(D3DRS_MULTISAMPLEANTIALIAS, TRUE);
		if (SUCCEEDED(hr))
			SyncAlphaToCoverageForCurrentRt(onAnyMsaaRt);
		if (dsToBind)
			dsToBind->Release();
		return hr;
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::GetRenderTarget(DWORD RenderTargetIndex, IDirect3DSurface9** ppRenderTarget)
	{
		if (RenderTargetIndex == 0 && ppRenderTarget)
		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			if (m_LogicalRt0)
			{
				m_LogicalRt0->AddRef();
				*ppRenderTarget = m_LogicalRt0;
				return D3D_OK;
			}
		}
		return m_Real->GetRenderTarget(RenderTargetIndex, ppRenderTarget);
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::SetDepthStencilSurface(IDirect3DSurface9* pNewZStencil)
	{
		IDirect3DSurface9* actualDs = ResolveDepthStencilForCurrentRt0(pNewZStencil);
		const HRESULT hr = m_Real->SetDepthStencilSurface(actualDs);
		if (actualDs)
			actualDs->Release();
		if (SUCCEEDED(hr))
		{
			IDirect3DSurface9* prevDs = nullptr;
			{
				std::lock_guard<std::mutex> lock(m_StateMutex);
				m_HasExplicitDepthStencil = true;
				if (m_LogicalDepthStencil != pNewZStencil)
				{
					prevDs = m_LogicalDepthStencil;
					m_LogicalDepthStencil = pNewZStencil;
					if (m_LogicalDepthStencil)
						m_LogicalDepthStencil->AddRef();
				}
			}
			if (prevDs)
				prevDs->Release();
		}
		return hr;
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::GetDepthStencilSurface(IDirect3DSurface9** ppZStencilSurface)
	{
		if (ppZStencilSurface)
		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			if (m_LogicalDepthStencil)
			{
				m_LogicalDepthStencil->AddRef();
				*ppZStencilSurface = m_LogicalDepthStencil;
				return D3D_OK;
			}
			if (!m_HasExplicitDepthStencil && m_ImplicitAutoDepthStencil)
			{
				m_ImplicitAutoDepthStencil->AddRef();
				*ppZStencilSurface = m_ImplicitAutoDepthStencil;
				return D3D_OK;
			}
		}
		return m_Real->GetDepthStencilSurface(ppZStencilSurface);
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::SetTexture(DWORD Stage, IDirect3DBaseTexture9* pTexture)
	{
		if (pTexture && m_HasMsaaFastSlots.load(std::memory_order_acquire))
		{
			const bool fastHit =
				(m_EyeFastSlots[0].texture.load(std::memory_order_acquire) == pTexture &&
				 m_EyeFastSlots[0].dirty.load(std::memory_order_acquire)) ||
				(m_EyeFastSlots[1].texture.load(std::memory_order_acquire) == pTexture &&
				 m_EyeFastSlots[1].dirty.load(std::memory_order_acquire));
			if (fastHit)
			{
				IDirect3DSurface9* resolvedSurf = nullptr;
				{
					std::lock_guard<std::mutex> lock(m_StateMutex);
					auto it = m_TextureToResolvedSurface.find(pTexture);
					if (it != m_TextureToResolvedSurface.end() && it->second)
					{
						resolvedSurf = it->second;
						resolvedSurf->AddRef();
					}
				}
				if (resolvedSurf)
				{
					ResolveEyeSurfaceIfDirty(resolvedSurf);
					resolvedSurf->Release();
				}
			}
		}
		return m_Real->SetTexture(Stage, pTexture);
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::GetRenderTargetData(IDirect3DSurface9* pRenderTarget, IDirect3DSurface9* pDestSurface)
	{
		ResolveEyeSurfaceIfDirty(pRenderTarget);
		return m_Real->GetRenderTargetData(pRenderTarget, pDestSurface);
	}

	bool ProxyDirect3DDevice9Ex::BlitTextureSurfaceToMsaa(
		IDirect3DSurface9* srcSurface,
		CONST RECT*        pSrcRect,
		IDirect3DSurface9* dstMsaa,
		uint32_t           dstW,
		uint32_t           dstH,
		CONST RECT*        pDstRect)
	{
		if (!m_Real || !srcSurface || !dstMsaa || dstW == 0 || dstH == 0)
			return false;

		IDirect3DTexture9* srcTex = nullptr;
		if (FAILED(srcSurface->GetContainer(IID_IDirect3DTexture9, reinterpret_cast<void**>(&srcTex))) || !srcTex)
			return false;

		D3DSURFACE_DESC srcDesc{};
		if (FAILED(srcSurface->GetDesc(&srcDesc)) || srcDesc.Width == 0 || srcDesc.Height == 0)
		{
			srcTex->Release();
			return false;
		}

		IDirect3DStateBlock9* stateBlock = nullptr;
		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			stateBlock = m_BlitStateBlock;
			m_BlitStateBlock = nullptr;
		}
		if (!stateBlock)
		{
			if (FAILED(m_Real->CreateStateBlock(D3DSBT_ALL, &stateBlock)) || !stateBlock)
			{
				srcTex->Release();
				return false;
			}
		}
		stateBlock->Capture();

		IDirect3DSurface9* oldRts[4] = {};
		IDirect3DSurface9* oldDs = nullptr;
		D3DVIEWPORT9 oldVp{};
		const bool haveOldVp = SUCCEEDED(m_Real->GetViewport(&oldVp));
		for (DWORD rtIdx = 0; rtIdx < 4; ++rtIdx)
			m_Real->GetRenderTarget(rtIdx, &oldRts[rtIdx]);
		m_Real->GetDepthStencilSurface(&oldDs);

		const float u0 = pSrcRect ? (static_cast<float>(pSrcRect->left) / static_cast<float>(srcDesc.Width)) : 0.0f;
		const float v0 = pSrcRect ? (static_cast<float>(pSrcRect->top) / static_cast<float>(srcDesc.Height)) : 0.0f;
		const float u1 = pSrcRect ? (static_cast<float>(pSrcRect->right) / static_cast<float>(srcDesc.Width)) : 1.0f;
		const float v1 = pSrcRect ? (static_cast<float>(pSrcRect->bottom) / static_cast<float>(srcDesc.Height)) : 1.0f;

		const float x0 = (pDstRect ? static_cast<float>(pDstRect->left) : 0.0f) - 0.5f;
		const float y0 = (pDstRect ? static_cast<float>(pDstRect->top) : 0.0f) - 0.5f;
		const float x1 = (pDstRect ? static_cast<float>(pDstRect->right) : static_cast<float>(dstW)) - 0.5f;
		const float y1 = (pDstRect ? static_cast<float>(pDstRect->bottom) : static_cast<float>(dstH)) - 0.5f;

		struct QuadVertex
		{
			float x, y, z, rhw;
			float u, v;
		};
		const QuadVertex verts[4] = {
			{ x0, y0, 0.0f, 1.0f, u0, v0 },
			{ x1, y0, 0.0f, 1.0f, u1, v0 },
			{ x0, y1, 0.0f, 1.0f, u0, v1 },
			{ x1, y1, 0.0f, 1.0f, u1, v1 },
		};

		bool drew = false;
		if (SUCCEEDED(m_Real->SetRenderTarget(0, dstMsaa)))
		{
			for (DWORD rtIdx = 1; rtIdx < 4; ++rtIdx)
			{
				if (oldRts[rtIdx])
					m_Real->SetRenderTarget(rtIdx, nullptr);
			}
			m_Real->SetDepthStencilSurface(nullptr);
			const D3DVIEWPORT9 blitVp{ 0u, 0u, dstW, dstH, 0.0f, 1.0f };
			m_Real->SetViewport(&blitVp);
			m_Real->SetVertexShader(nullptr);
			m_Real->SetPixelShader(nullptr);
			m_Real->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
			m_Real->SetTexture(0, srcTex);
			m_Real->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
			m_Real->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
			m_Real->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
			m_Real->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
			m_Real->SetTextureStageState(0, D3DTSS_RESULTARG, D3DTA_CURRENT);
			m_Real->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
			m_Real->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
			m_Real->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
			m_Real->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
			m_Real->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
			m_Real->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
			m_Real->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
			m_Real->SetSamplerState(0, D3DSAMP_MIPMAPLODBIAS, 0u);
			m_Real->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
			m_Real->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
			m_Real->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
			m_Real->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
			m_Real->SetRenderState(D3DRS_MULTISAMPLEMASK, 0xFFFFFFFFu);
			m_Real->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
			m_Real->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
			m_Real->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
			m_Real->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
			m_Real->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
			m_Real->SetRenderState(D3DRS_STENCILENABLE, FALSE);
			m_Real->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
			m_Real->SetRenderState(D3DRS_FOGENABLE, FALSE);
			m_Real->SetRenderState(D3DRS_CLIPPLANEENABLE, 0u);
			m_Real->SetRenderState(D3DRS_COLORWRITEENABLE, 0x0000000Fu);
			m_Real->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);

			const bool needScene = !m_InScene.load(std::memory_order_acquire);
			bool began = false;
			if (!needScene || SUCCEEDED(m_Real->BeginScene()))
			{
				began = needScene;
				drew = SUCCEEDED(m_Real->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, verts, sizeof(QuadVertex)));
				if (began)
					m_Real->EndScene();
			}
		}

		// Restore RT0..RT3 and DepthStencil BEFORE Apply() because D3DSBT_ALL does not preserve them.
		if (oldRts[0])
			m_Real->SetRenderTarget(0, oldRts[0]);
		for (DWORD rtIdx = 1; rtIdx < 4; ++rtIdx)
		{
			if (oldRts[rtIdx])
				m_Real->SetRenderTarget(rtIdx, oldRts[rtIdx]);
		}
		m_Real->SetDepthStencilSurface(oldDs);
		stateBlock->Apply();
		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			if (!m_BlitStateBlock)
			{
				m_BlitStateBlock = stateBlock;
				stateBlock = nullptr;
			}
		}
		if (stateBlock)
		{
			stateBlock->Release();
			stateBlock = nullptr;
		}
		if (haveOldVp)
			m_Real->SetViewport(&oldVp);
		for (DWORD rtIdx = 0; rtIdx < 4; ++rtIdx)
		{
			if (oldRts[rtIdx])
				oldRts[rtIdx]->Release();
		}
		if (oldDs) oldDs->Release();
		srcTex->Release();
		return drew;
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::StretchRect(
		IDirect3DSurface9*   pSourceSurface,
		CONST RECT*          pSourceRect,
		IDirect3DSurface9*   pDestSurface,
		CONST RECT*          pDestRect,
		D3DTEXTUREFILTERTYPE Filter)
	{
		bool srcIsMsaaEye = false;
		IDirect3DSurface9* dstMsaa = nullptr;
		uint32_t dstW = 0, dstH = 0;
		bool dstWasDirty = false;
		int dstFastSlot = -1;

		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			if (pSourceSurface && m_MsaaEyeRts.find(pSourceSurface) != m_MsaaEyeRts.end())
				srcIsMsaaEye = true;

			auto dstIt = pDestSurface ? m_MsaaEyeRts.find(pDestSurface) : m_MsaaEyeRts.end();
			if (dstIt != m_MsaaEyeRts.end() && dstIt->second.msaaSurface)
			{
				dstMsaa = dstIt->second.msaaSurface;
				dstMsaa->AddRef();
				dstW = dstIt->second.width;
				dstH = dstIt->second.height;
				dstFastSlot = dstIt->second.fastSlotIndex;
				dstWasDirty = (dstFastSlot >= 0 && dstFastSlot < 2) &&
					m_EyeFastSlots[dstFastSlot].dirty.load(std::memory_order_acquire);
			}
		}

		// Resolve MSAA source to its 1x resolved surface first so sub-rect/resize/linear blits always succeed.
		if (srcIsMsaaEye)
			ResolveEyeSurfaceIfDirty(pSourceSurface);

		if (dstMsaa)
		{
			const bool isFullDestOverwrite = (pDestRect == nullptr) ||
				(pDestRect->left <= 0 && pDestRect->top <= 0 &&
				 pDestRect->right >= static_cast<LONG>(dstW) &&
				 pDestRect->bottom >= static_cast<LONG>(dstH));

			if (!isFullDestOverwrite && !dstWasDirty)
				BlitTextureSurfaceToMsaa(pDestSurface, nullptr, dstMsaa, dstW, dstH, nullptr);

			const bool blitted = BlitTextureSurfaceToMsaa(pSourceSurface, pSourceRect, dstMsaa, dstW, dstH, pDestRect);
			if (blitted)
			{
				dstMsaa->Release();
				std::lock_guard<std::mutex> lock(m_StateMutex);
				if (dstFastSlot >= 0 && dstFastSlot < 2 && m_EyeFastSlots[dstFastSlot].resolved == pDestSurface)
					m_EyeFastSlots[dstFastSlot].dirty.store(true, std::memory_order_release);
				return D3D_OK;
			}

			if (!isFullDestOverwrite && dstWasDirty)
				ResolveEyeSurfaceIfDirty(pDestSurface);

			// Fallback: 1x -> 1x StretchRect into the resolved target without illegal 1x -> MSAA StretchRect.
			const HRESULT hr = m_Real->StretchRect(pSourceSurface, pSourceRect, pDestSurface, pDestRect, Filter);
			if (SUCCEEDED(hr))
			{
				BlitTextureSurfaceToMsaa(pDestSurface, nullptr, dstMsaa, dstW, dstH, nullptr);
				std::lock_guard<std::mutex> lock(m_StateMutex);
				if (dstFastSlot >= 0 && dstFastSlot < 2 && m_EyeFastSlots[dstFastSlot].resolved == pDestSurface)
					m_EyeFastSlots[dstFastSlot].dirty.store(false, std::memory_order_release);
			}
			dstMsaa->Release();
			return hr;
		}

		return m_Real->StretchRect(pSourceSurface, pSourceRect, pDestSurface, pDestRect, Filter);
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::ColorFill(IDirect3DSurface9* pSurface, CONST RECT* pRect, D3DCOLOR color)
	{
		IDirect3DSurface9* actualSurface = pSurface;
		IDirect3DSurface9* msaaRef = nullptr;
		uint32_t dstW = 0, dstH = 0;
		bool wasDirty = false;
		int fastSlot = -1;
		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			auto it = m_MsaaEyeRts.find(pSurface);
			if (it != m_MsaaEyeRts.end() && it->second.msaaSurface)
			{
				msaaRef = it->second.msaaSurface;
				msaaRef->AddRef();
				actualSurface = msaaRef;
				dstW = it->second.width;
				dstH = it->second.height;
				fastSlot = it->second.fastSlotIndex;
				wasDirty = (fastSlot >= 0 && fastSlot < 2) &&
					m_EyeFastSlots[fastSlot].dirty.load(std::memory_order_acquire);
			}
		}
		if (msaaRef && pRect != nullptr && !wasDirty)
			BlitTextureSurfaceToMsaa(pSurface, nullptr, msaaRef, dstW, dstH, nullptr);

		const HRESULT hr = m_Real->ColorFill(actualSurface, pRect, color);
		if (SUCCEEDED(hr) && msaaRef && fastSlot >= 0 && fastSlot < 2)
		{
			std::lock_guard<std::mutex> lock(m_StateMutex);
			if (m_EyeFastSlots[fastSlot].resolved == pSurface)
				m_EyeFastSlots[fastSlot].dirty.store(true, std::memory_order_release);
		}
		if (msaaRef)
			msaaRef->Release();
		return hr;
	}

	HRESULT ProxyDirect3DDevice9Ex::HandlePresentCommon(
		CONST RECT*    pSourceRect,
		CONST RECT*    pDestRect,
		HWND           hDestWindowOverride,
		CONST RGNDATA* pDirtyRegion,
		DWORD          dwFlags,
		bool           useEx)
	{
		thread_local static bool s_StackGuaranteeInstalled = false;
		if (!s_StackGuaranteeInstalled)
		{
			s_StackGuaranteeInstalled = true;
			CrashHandler::InstallThreadStackGuarantee();
		}

		const bool ownsVr = m_OwnsVrResources.load(std::memory_order_acquire) ||
			D3D9Proxy::IsPrimaryOrVrOwnerBridge(&m_Bridge);

		HWND targetHwnd = hDestWindowOverride ? hDestWindowOverride : m_FocusWindow;
		if (ownsVr && (m_PresentCheckCounter.fetch_add(1u, std::memory_order_relaxed) & 63u) == 0u &&
		    !D3D9Proxy::IsFlatFallbackMode())
		{
			D3D9Proxy::EnforceVRWindowedMode(targetHwnd);
		}

		bool skipDesktopPresent = false;
		auto gameLease = ownsVr ? Game::AcquireLease() : Game::Lease{};
		VR* const vr = (ownsVr && gameLease) ? gameLease->m_VR : nullptr;
		bool resolvedDirtyEyes = false;
		const bool eyesRenderedThisPresent = m_EyesRenderedSincePresent.exchange(false, std::memory_order_acq_rel);

		if (ownsVr && !D3D9Proxy::IsFlatFallbackMode() && vr && vr->m_CreatedVRTextures.load(std::memory_order_acquire) &&
			(eyesRenderedThisPresent || vr->IsStartupSplashActive()))
		{
			const VR::VRRenderSnapshot snap = vr->ReadRenderSnapshot();
			const bool show2DMenuOverlay =
				snap.conVisible ||
				snap.subMenuVisible;

			if (!show2DMenuOverlay)
			{
				const bool savedAppAtoc = m_AppAtocActive.load(std::memory_order_acquire);
				const bool savedForcedAtoc = m_ForcedAtocActive.load(std::memory_order_acquire);
				{
					struct InternalDrawGuard
					{
						std::atomic<bool>& flag;
						explicit InternalDrawGuard(std::atomic<bool>& f) : flag(f) { flag.store(true, std::memory_order_release); }
						~InternalDrawGuard() { flag.store(false, std::memory_order_release); }
					} drawGuard(m_InInternalPresentDraw);

					if (vr->IsStartupSplashActive())
					{
						vr->RenderStartupSplashDirect(static_cast<IDirect3DDevice9*>(this));
					}
					else if (eyesRenderedThisPresent)
					{
						VR::VRFrameData nextFrame{};
						if (vr->PeekNextRenderedFrame(nextFrame) && nextFrame.showCalibrationControllers)
							vr->RenderCalibrationControllersDirect(static_cast<IDirect3DDevice9*>(this), nextFrame);
					}
				}
				// Re-sync ATOC shadow flags after internal D3DSBT_ALL stateblock Apply() on m_Real.
				ResyncAtocShadowState(savedAppAtoc, savedForcedAtoc);
			}

			ResolveAllDirtyEyeSurfaces();
			resolvedDirtyEyes = true;

			const uint32_t renderWin = snap.renderWindow;
			if (show2DMenuOverlay)
			{
				m_ClearDesktopFrames.store(2u, std::memory_order_relaxed);
			}
			else if (renderWin == 0u)
			{
				uint32_t clearRem = m_ClearDesktopFrames.load(std::memory_order_relaxed);
				if (clearRem > 0u)
				{
					m_ClearDesktopFrames.store(clearRem - 1u, std::memory_order_relaxed);
					IDirect3DSurface9* bb0 = nullptr;
					if (SUCCEEDED(m_Real->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb0)) && bb0)
					{
						m_Real->ColorFill(bb0, nullptr, D3DCOLOR_XRGB(0, 0, 0));
						bb0->Release();
					}
				}
				else
				{
					skipDesktopPresent = true;
				}
			}
			else
			{
				IDirect3DSurface9* mirrorLeftSurf = nullptr;
				{
					std::lock_guard<std::mutex> vrLock(GetVrSurfaceMutex());
					mirrorLeftSurf = vr->m_D9LeftEyeSurface;
					if (mirrorLeftSurf)
						mirrorLeftSurf->AddRef();
				}
				if (mirrorLeftSurf)
				{
					m_ClearDesktopFrames.store(2u, std::memory_order_relaxed);
					IDirect3DSurface9* bb0 = nullptr;
					if (SUCCEEDED(m_Real->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb0)) && bb0)
					{
						D3DSURFACE_DESC srcDesc{};
						if (SUCCEEDED(mirrorLeftSurf->GetDesc(&srcDesc)) && srcDesc.Width > 0 && srcDesc.Height > 0)
						{
							const int snapW = snap.desktopWindowW;
							const int snapH = snap.desktopWindowH;
							uint32_t aspectW = static_cast<uint32_t>(std::clamp(snapW, 640, 3840));
							uint32_t aspectH = static_cast<uint32_t>(std::clamp(snapH, 480, 2160));
							RECT clientRc{};
							if (targetHwnd && GetClientRect(targetHwnd, &clientRc) &&
								(clientRc.right - clientRc.left) > 0 && (clientRc.bottom - clientRc.top) > 0)
							{
								aspectW = static_cast<uint32_t>(clientRc.right - clientRc.left);
								aspectH = static_cast<uint32_t>(clientRc.bottom - clientRc.top);
							}
							const bool mirrorFill = snap.mirrorFill;
							if (mirrorFill)
							{
								RECT srcRect = D3D9Proxy::ComputeMirrorCropRect(
									srcDesc.Width, srcDesc.Height, aspectW, aspectH, true);
								const LONG maxSrcLeft = std::max(0L, static_cast<LONG>(srcDesc.Width) - 1L);
								const LONG maxSrcTop  = std::max(0L, static_cast<LONG>(srcDesc.Height) - 1L);
								srcRect.left   = std::clamp(srcRect.left, 0L, maxSrcLeft);
								srcRect.top    = std::clamp(srcRect.top, 0L, maxSrcTop);
								srcRect.right  = std::clamp(srcRect.right, srcRect.left + 1L, static_cast<LONG>(srcDesc.Width));
								srcRect.bottom = std::clamp(srcRect.bottom, srcRect.top + 1L, static_cast<LONG>(srcDesc.Height));
								m_Real->StretchRect(mirrorLeftSurf, &srcRect, bb0, nullptr, D3DTEXF_LINEAR);
							}
							else
							{
								D3DSURFACE_DESC bbDesc{};
								const bool haveBbDesc = SUCCEEDED(bb0->GetDesc(&bbDesc)) && bbDesc.Width > 0 && bbDesc.Height > 0;
								const uint32_t bbW = haveBbDesc ? bbDesc.Width : aspectW;
								const uint32_t bbH = haveBbDesc ? bbDesc.Height : aspectH;
								if (bbW > 0 && bbH > 0)
								{
									m_Real->ColorFill(bb0, nullptr, D3DCOLOR_XRGB(0, 0, 0));
									const RECT aspectRect = D3D9Proxy::ComputeMirrorPillarboxRect(
										srcDesc.Width, srcDesc.Height, aspectW, aspectH);
									RECT dstRect = D3D9Proxy::ClampMirrorDestRect(aspectRect, aspectW, aspectH, bbW, bbH);
									m_Real->StretchRect(mirrorLeftSurf, nullptr, bb0, &dstRect, D3DTEXF_LINEAR);
								}
							}
						}
						bb0->Release();
					}
					mirrorLeftSurf->Release();
				}
			}
		}

		HRESULT presentHr = D3D_OK;
		if (!skipDesktopPresent)
		{
			if (useEx && m_RealEx)
				presentHr = m_RealEx->PresentEx(pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion, dwFlags);
			else
				presentHr = m_Real->Present(pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion);
		}

		if (presentHr == D3DERR_DEVICELOST || presentHr == D3DERR_DEVICEHUNG || presentHr == D3DERR_DEVICEREMOVED)
		{
			if (presentHr != m_LastPresentError)
			{
				m_LastPresentError = presentHr;
				VRLog::Warn("D3D9 %s reported device loss/removal (0x%08lX); clearing pending VR frames.",
					useEx ? "PresentEx" : "Present", static_cast<unsigned long>(presentHr));
			}
			if (vr)
				vr->ClearPendingFrames();
			return presentHr;
		}
		if (SUCCEEDED(presentHr))
			m_LastPresentError = S_OK;

		if (ownsVr && !D3D9Proxy::IsFlatFallbackMode() && vr && vr->m_IsVREnabled)
		{
			if (!resolvedDirtyEyes)
				ResolveAllDirtyEyeSurfaces();
			vr->RenderThreadPresent(eyesRenderedThisPresent);
		}

		return presentHr;
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::Present(
		CONST RECT*    pSourceRect,
		CONST RECT*    pDestRect,
		HWND           hDestWindowOverride,
		CONST RGNDATA* pDirtyRegion)
	{
		return HandlePresentCommon(pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion, 0, false);
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3DDevice9Ex::PresentEx(
		CONST RECT*    pSourceRect,
		CONST RECT*    pDestRect,
		HWND           hDestWindowOverride,
		CONST RGNDATA* pDirtyRegion,
		DWORD          dwFlags)
	{
		return HandlePresentCommon(pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion, dwFlags, true);
	}
}
