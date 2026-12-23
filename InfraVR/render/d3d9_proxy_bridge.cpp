#include "d3d9_proxy_internal.h"

#include <algorithm>
#include <vector>

// ProxyDirect3D9Ex COM wrapper and Stock-DXVK ID3D9VkInteropDevice Bridge implementation.

namespace
{
	std::mutex                      s_ActiveBridgeMutex;
	std::vector<D3D9Proxy::Bridge*> s_ActiveBridges;
	D3D9Proxy::Bridge*              s_VrOwnerBridge = nullptr;
	std::atomic<bool>               s_HasActiveBridge{ false };
}

namespace D3D9Proxy
{
	void RegisterActiveBridge(Bridge* bridge) noexcept
	{
		if (!bridge)
			return;
		std::lock_guard<std::mutex> lock(s_ActiveBridgeMutex);
		if (std::find(s_ActiveBridges.begin(), s_ActiveBridges.end(), bridge) == s_ActiveBridges.end())
			s_ActiveBridges.push_back(bridge);
		s_HasActiveBridge.store(!s_ActiveBridges.empty(), std::memory_order_release);
	}

	void UnregisterActiveBridge(Bridge* bridge) noexcept
	{
		if (!bridge)
			return;
		std::lock_guard<std::mutex> lock(s_ActiveBridgeMutex);
		if (s_VrOwnerBridge == bridge)
			s_VrOwnerBridge = nullptr;
		s_ActiveBridges.erase(
			std::remove(s_ActiveBridges.begin(), s_ActiveBridges.end(), bridge),
			s_ActiveBridges.end());
		s_HasActiveBridge.store(!s_ActiveBridges.empty(), std::memory_order_release);
	}

	void SetVrOwnerBridge(Bridge* bridge) noexcept
	{
		if (!bridge)
			return;
		std::lock_guard<std::mutex> lock(s_ActiveBridgeMutex);
		if (std::find(s_ActiveBridges.begin(), s_ActiveBridges.end(), bridge) == s_ActiveBridges.end())
			s_ActiveBridges.push_back(bridge);
		s_VrOwnerBridge = bridge;
		s_HasActiveBridge.store(!s_ActiveBridges.empty(), std::memory_order_release);
	}

	bool IsPrimaryOrVrOwnerBridge(const Bridge* bridge) noexcept
	{
		if (!bridge)
			return false;
		std::lock_guard<std::mutex> lock(s_ActiveBridgeMutex);
		if (s_VrOwnerBridge)
			return s_VrOwnerBridge == bridge;
		return !s_ActiveBridges.empty() && s_ActiveBridges.front() == bridge;
	}

	BridgeLease AcquireActiveBridge() noexcept
	{
		std::lock_guard<std::mutex> lock(s_ActiveBridgeMutex);
		if (s_VrOwnerBridge && s_VrOwnerBridge->TryAddRefBridge())
			return BridgeLease{ s_VrOwnerBridge };
		// Prefer the primary (first-registered) game device over secondary helper/overlay devices.
		for (auto it = s_ActiveBridges.begin(); it != s_ActiveBridges.end(); ++it)
		{
			if (*it && (*it)->TryAddRefBridge())
				return BridgeLease{ *it };
		}
		return BridgeLease{};
	}

	bool HasActiveBridge() noexcept
	{
		return s_HasActiveBridge.load(std::memory_order_acquire);
	}
}

namespace D3D9ProxyInternal
{
	using Microsoft::WRL::ComPtr;

	ProxyDirect3D9Ex::ProxyDirect3D9Ex(IDirect3D9* realD3D9, IDirect3D9Ex* realD3D9Ex, bool extended)
		: m_Real(realD3D9), m_RealEx(realD3D9Ex), m_Extended(extended)
	{
	}

	ProxyDirect3D9Ex::~ProxyDirect3D9Ex() = default;

	HRESULT STDMETHODCALLTYPE ProxyDirect3D9Ex::QueryInterface(REFIID riid, void** ppvObj)
	{
		if (!ppvObj)
			return E_POINTER;

		if (!m_Extended && riid == IID_IDirect3D9Ex)
		{
			*ppvObj = nullptr;
			return E_NOINTERFACE;
		}

		if (riid == IID_IUnknown || riid == IID_IDirect3D9 || (m_Extended && riid == IID_IDirect3D9Ex))
		{
			AddRef();
			*ppvObj = (m_Extended && riid == IID_IDirect3D9Ex)
				? static_cast<void*>(static_cast<IDirect3D9Ex*>(this))
				: static_cast<void*>(static_cast<IDirect3D9*>(this));
			return S_OK;
		}

		if (riid == __uuidof(ID3D9VkInteropInterface) || riid == __uuidof(ID3D9VkInteropInterface1))
		{
			return m_Real->QueryInterface(riid, ppvObj);
		}

		*ppvObj = nullptr;
		return E_NOINTERFACE;
	}

	ULONG STDMETHODCALLTYPE ProxyDirect3D9Ex::AddRef()
	{
		return m_RefCount.fetch_add(1, std::memory_order_relaxed) + 1;
	}

	ULONG STDMETHODCALLTYPE ProxyDirect3D9Ex::Release()
	{
		const ULONG rem = m_RefCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
		if (rem == 0)
			delete this;
		return rem;
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3D9Ex::CreateDevice(
		UINT                   Adapter,
		D3DDEVTYPE             DeviceType,
		HWND                   hFocusWindow,
		DWORD                  BehaviorFlags,
		D3DPRESENT_PARAMETERS* pPresentationParameters,
		IDirect3DDevice9**     ppReturnedDeviceInterface)
	{
		return CreateDeviceInternal(Adapter, DeviceType, hFocusWindow, BehaviorFlags, pPresentationParameters, nullptr,
			reinterpret_cast<void**>(ppReturnedDeviceInterface), false);
	}

	HRESULT STDMETHODCALLTYPE ProxyDirect3D9Ex::CreateDeviceEx(
		UINT                   Adapter,
		D3DDEVTYPE             DeviceType,
		HWND                   hFocusWindow,
		DWORD                  BehaviorFlags,
		D3DPRESENT_PARAMETERS* pPresentationParameters,
		D3DDISPLAYMODEEX*      pFullscreenDisplayMode,
		IDirect3DDevice9Ex**   ppReturnedDeviceInterface)
	{
		return CreateDeviceInternal(Adapter, DeviceType, hFocusWindow, BehaviorFlags, pPresentationParameters, pFullscreenDisplayMode,
			reinterpret_cast<void**>(ppReturnedDeviceInterface), true);
	}

	HRESULT ProxyDirect3D9Ex::CreateDeviceInternal(
		UINT                   Adapter,
		D3DDEVTYPE             DeviceType,
		HWND                   hFocusWindow,
		DWORD                  BehaviorFlags,
		D3DPRESENT_PARAMETERS* pPresentationParameters,
		D3DDISPLAYMODEEX*      pFullscreenDisplayMode,
		void**                 ppOutDevice,
		bool                   useEx)
	{
		if (!ppOutDevice || !pPresentationParameters)
			return D3DERR_INVALIDCALL;
		*ppOutDevice = nullptr;

		const D3DMULTISAMPLE_TYPE reqMsaa = ClampResetMsaa(pPresentationParameters->MultiSampleType);

		// Keep the caller's D3DPRESENT_PARAMETERS (especially MultiSampleType) intact for later Reset() reuse.
		D3DPRESENT_PARAMETERS localPP = *pPresentationParameters;
		D3DPRESENT_PARAMETERS* passPP = pPresentationParameters;
		const bool usingLocalVrPP = !D3D9Proxy::IsFlatFallbackMode();
		if (usingLocalVrPP)
		{
			D3D9Proxy::EnforceVRWindowedMode(localPP.hDeviceWindow ? localPP.hDeviceWindow : hFocusWindow);

			uint32_t vrW = 0, vrH = 0;
			D3D9Proxy::GetConfiguredVRRenderTargetSize(&vrW, &vrH);
			if (vrW > 0 && vrH > 0)
			{
				localPP.BackBufferWidth = vrW;
				localPP.BackBufferHeight = vrH;
			}
			localPP.Windowed = TRUE;
			localPP.FullScreen_RefreshRateInHz = 0;
			localPP.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
			localPP.MultiSampleType = D3DMULTISAMPLE_NONE;
			localPP.MultiSampleQuality = 0;
			passPP = &localPP;
			pFullscreenDisplayMode = nullptr;
			BehaviorFlags |= D3DCREATE_MULTITHREADED;
		}

		ComPtr<IDirect3DDevice9>   rawDev;
		ComPtr<IDirect3DDevice9Ex> rawDevEx;
		HRESULT hr = E_FAIL;

		if (useEx && !m_RealEx)
		{
			VRLog::Error("Underlying D3D9 backend does not expose IDirect3D9Ex for CreateDeviceEx.");
			return E_NOTIMPL;
		}

		if (useEx && m_RealEx)
		{
			hr = m_RealEx->CreateDeviceEx(Adapter, DeviceType, hFocusWindow, BehaviorFlags, passPP, pFullscreenDisplayMode, &rawDevEx);
			if (SUCCEEDED(hr) && rawDevEx)
				rawDev = rawDevEx;
		}
		else
		{
			hr = m_Real->CreateDevice(Adapter, DeviceType, hFocusWindow, BehaviorFlags, passPP, &rawDev);
			if (SUCCEEDED(hr) && rawDev)
				rawDev.As(&rawDevEx);
		}

		if (FAILED(hr) || !rawDev)
		{
			VRLog::Error("Underlying D3D9 %s failed (HRESULT 0x%08lX).", useEx ? "CreateDeviceEx" : "CreateDevice", static_cast<unsigned long>(hr));
			return hr;
		}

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

		ComPtr<ID3D9VkInteropDevice> interopDev;
		if (!s_BackendIsSystemD3D9)
		{
			HRESULT iHr = rawDev->QueryInterface(__uuidof(ID3D9VkInteropDevice), reinterpret_cast<void**>(interopDev.GetAddressOf()));
			if (FAILED(iHr) || !interopDev)
			{
				VRLog::Warn("ID3D9VkInteropDevice unavailable (HRESULT 0x%08lX); switching to 2D flatscreen fallback.", static_cast<unsigned long>(iHr));
				s_FlatFallbackMode.store(true, std::memory_order_release);
			}
		}

		auto* proxyDev = new ProxyDirect3DDevice9Ex(
			this, Adapter, hFocusWindow, rawDev.Get(), rawDevEx.Get(), interopDev.Get(), reqMsaa, useEx);

		if (useEx)
			*ppOutDevice = static_cast<IDirect3DDevice9Ex*>(proxyDev);
		else
			*ppOutDevice = static_cast<IDirect3DDevice9*>(proxyDev);

		return D3D_OK;
	}

	ComPtr<ID3D9VkInteropTexture> ProxyDirect3DDevice9Ex::DeviceBridge::QueryInteropTexture(IDirect3DSurface9* surface)
	{
		ComPtr<ID3D9VkInteropTexture> interopTex;
		if (!surface)
			return interopTex;
		if (FAILED(surface->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(interopTex.GetAddressOf()))))
			interopTex.Reset();
		return interopTex;
	}

	bool ProxyDirect3DDevice9Ex::DeviceBridge::AcquireSurfaceVulkanDataFromInterop(ID3D9VkInteropTexture* interopTex, SharedTextureHolder& outHolder)
	{
		if (!interopTex || !m_Owner.m_InteropDevice)
		{
			outHolder = SharedTextureHolder{};
			return false;
		}

		VkImage           img = 0;
		VkImageLayout     layout = VK_IMAGE_LAYOUT_UNDEFINED;
		VkImageCreateInfo info{};
		info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;

		if (FAILED(interopTex->GetVulkanImageInfo(&img, &layout, &info)) || img == 0)
		{
			outHolder = SharedTextureHolder{};
			return false;
		}

		VkInstance       vkInst = nullptr;
		VkPhysicalDevice vkPhys = nullptr;
		VkDevice         vkDev = nullptr;
		VkQueue          vkQueue = nullptr;
		uint32_t         qIdx = 0;
		uint32_t         qFamIdx = 0;

		m_Owner.m_InteropDevice->GetVulkanHandles(&vkInst, &vkPhys, &vkDev);
		m_Owner.m_InteropDevice->GetSubmissionQueue(&vkQueue, &qIdx, &qFamIdx);

		if (!vkInst || !vkPhys || !vkDev || !vkQueue || info.extent.width == 0 || info.extent.height == 0)
		{
			outHolder = SharedTextureHolder{};
			return false;
		}

		outHolder.m_VulkanData.m_nImage            = img;
		outHolder.m_VulkanData.m_pDevice           = reinterpret_cast<VkDevice_T*>(vkDev);
		outHolder.m_VulkanData.m_pPhysicalDevice   = reinterpret_cast<VkPhysicalDevice_T*>(vkPhys);
		outHolder.m_VulkanData.m_pInstance         = reinterpret_cast<VkInstance_T*>(vkInst);
		outHolder.m_VulkanData.m_pQueue            = reinterpret_cast<VkQueue_T*>(vkQueue);
		outHolder.m_VulkanData.m_nQueueFamilyIndex = qFamIdx;
		outHolder.m_VulkanData.m_nWidth            = info.extent.width;
		outHolder.m_VulkanData.m_nHeight           = info.extent.height;
		outHolder.m_VulkanData.m_nFormat           = static_cast<uint32_t>(info.format);
		outHolder.m_VulkanData.m_nSampleCount      = static_cast<uint32_t>(info.samples);
		outHolder.m_LastLayout                     = layout;
		outHolder.m_VRTexture.handle               = &outHolder.m_VulkanData;
		outHolder.m_VRTexture.eType                = vr::TextureType_Vulkan;
		outHolder.m_VRTexture.eColorSpace          = vr::ColorSpace_Auto;

		return true;
	}

	void ProxyDirect3DDevice9Ex::DeviceBridge::TransitionSurfaceLayout(
		ID3D9VkInteropTexture* interopTex, VkImageLayout oldLayout, VkImageLayout newLayout)
	{
		if (!interopTex || !m_Owner.m_InteropDevice || oldLayout == newLayout || oldLayout == VK_IMAGE_LAYOUT_UNDEFINED)
			return;

		VkImageSubresourceRange range{};
		range.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
		range.baseMipLevel   = 0;
		range.levelCount     = 1;
		range.baseArrayLayer = 0;
		range.layerCount     = 1;

		m_Owner.m_InteropDevice->TransitionTextureLayout(interopTex, &range, oldLayout, newLayout);
	}

	bool ProxyDirect3DDevice9Ex::DeviceBridge::AcquireSurfaceVulkanData(IDirect3DSurface9* surface, SharedTextureHolder& outHolder)
	{
		if (!surface || !m_Owner.m_InteropDevice)
		{
			outHolder = SharedTextureHolder{};
			return false;
		}

		ComPtr<ID3D9VkInteropTexture> interopTex = QueryInteropTexture(surface);
		if (!interopTex)
		{
			outHolder = SharedTextureHolder{};
			return false;
		}
		return AcquireSurfaceVulkanDataFromInterop(interopTex.Get(), outHolder);
	}

	bool ProxyDirect3DDevice9Ex::DeviceBridge::PrepareSurfaceForSubmit(IDirect3DSurface9* surface, SharedTextureHolder& inOutHolder)
	{
		if (!surface || !m_Owner.m_InteropDevice)
		{
			inOutHolder = SharedTextureHolder{};
			return false;
		}

		m_Owner.ResolveEyeSurfaceIfDirty(surface);

		ComPtr<ID3D9VkInteropTexture> interopTex = QueryInteropTexture(surface);
		if (!interopTex)
		{
			inOutHolder = SharedTextureHolder{};
			return false;
		}

		const bool ok = AcquireSurfaceVulkanDataFromInterop(interopTex.Get(), inOutHolder);
		if (ok && inOutHolder.m_LastLayout == VK_IMAGE_LAYOUT_UNDEFINED)
		{
			// Never transition from VK_IMAGE_LAYOUT_UNDEFINED: Vulkan discards image contents on such barriers.
			inOutHolder = SharedTextureHolder{};
			return false;
		}
		if (ok && inOutHolder.m_LastLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
		{
			TransitionSurfaceLayout(interopTex.Get(), inOutHolder.m_LastLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		}
		return ok;
	}

	void ProxyDirect3DDevice9Ex::DeviceBridge::RestoreSurfaceAfterSubmit(IDirect3DSurface9* surface, const SharedTextureHolder& holder)
	{
		if (!surface || !m_Owner.m_InteropDevice)
			return;
		if (holder.m_LastLayout == VK_IMAGE_LAYOUT_UNDEFINED || holder.m_LastLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
			return;

		ComPtr<ID3D9VkInteropTexture> interopTex = QueryInteropTexture(surface);
		if (interopTex)
			TransitionSurfaceLayout(interopTex.Get(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, holder.m_LastLayout);
	}

	bool ProxyDirect3DDevice9Ex::DeviceBridge::TryAddRefBridge()
	{
		ULONG cur = m_Owner.m_RefCount.load(std::memory_order_acquire);
		while (cur > 0)
		{
			if (m_Owner.m_RefCount.compare_exchange_weak(cur, cur + 1, std::memory_order_acq_rel))
				return true;
		}
		return false;
	}

	void ProxyDirect3DDevice9Ex::DeviceBridge::ReleaseBridge()
	{
		m_Owner.Release();
	}

	void ProxyDirect3DDevice9Ex::DeviceBridge::FlushRenderingCommands()
	{
		if (m_Owner.m_InteropDevice)
			m_Owner.m_InteropDevice->FlushRenderingCommands();
	}

	void ProxyDirect3DDevice9Ex::DeviceBridge::LockSubmissionQueue()
	{
		if (m_Owner.m_InteropDevice)
			m_Owner.m_InteropDevice->LockSubmissionQueue();
	}

	void ProxyDirect3DDevice9Ex::DeviceBridge::ReleaseSubmissionQueue()
	{
		if (m_Owner.m_InteropDevice)
			m_Owner.m_InteropDevice->ReleaseSubmissionQueue();
	}

	void ProxyDirect3DDevice9Ex::DeviceBridge::WaitDeviceIdle()
	{
		if (!m_Owner.m_InteropDevice)
			return;

		m_Owner.m_InteropDevice->FlushRenderingCommands();

		ComPtr<IDirect3DSurface9> bb0;
		if (SUCCEEDED(m_Owner.m_Real->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb0)) && bb0)
			m_Owner.m_InteropDevice->WaitForResource(bb0.Get(), 0);
	}

	void ProxyDirect3DDevice9Ex::DeviceBridge::ReleaseTrackedVrResources()
	{
		m_Owner.ReleaseTrackedVrResources();
	}
}
