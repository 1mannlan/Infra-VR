#pragma once

#include "../core/startup.h"
#include "dxvk_interop_defs.h"
#include "openvr.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>

struct SharedTextureHolder
{
	vr::VRVulkanTextureData_t m_VulkanData{};
	vr::Texture_t m_VRTexture{ nullptr, vr::TextureType_Vulkan, vr::ColorSpace_Auto };
	VkImageLayout m_LastLayout = VK_IMAGE_LAYOUT_UNDEFINED;

	SharedTextureHolder() noexcept = default;
	SharedTextureHolder(const SharedTextureHolder& other) noexcept
		: m_VulkanData(other.m_VulkanData)
		, m_VRTexture(other.m_VRTexture)
		, m_LastLayout(other.m_LastLayout)
	{
		m_VRTexture.handle = (other.m_VRTexture.handle != nullptr) ? &m_VulkanData : nullptr;
	}
	SharedTextureHolder& operator=(const SharedTextureHolder& other) noexcept
	{
		if (this != &other)
		{
			m_VulkanData = other.m_VulkanData;
			m_VRTexture = other.m_VRTexture;
			m_LastLayout = other.m_LastLayout;
			m_VRTexture.handle = (other.m_VRTexture.handle != nullptr) ? &m_VulkanData : nullptr;
		}
		return *this;
	}
	SharedTextureHolder(SharedTextureHolder&& other) noexcept
		: SharedTextureHolder(static_cast<const SharedTextureHolder&>(other))
	{
	}
	SharedTextureHolder& operator=(SharedTextureHolder&& other) noexcept
	{
		return (*this = static_cast<const SharedTextureHolder&>(other));
	}

	bool IsValidVulkan() const noexcept
	{
		return m_VRTexture.handle != nullptr &&
		       m_VRTexture.eType == vr::TextureType_Vulkan &&
		       m_VulkanData.m_nImage != 0;
	}
};

namespace D3D9Proxy
{
	std::mutex& GetOpenVRRuntimeMutex();

	// Single shared OpenVR initialization so Stock-DXVK sees OpenVR active BEFORE loading Vulkan extensions.
	// Safe to call repeatedly from Direct3DCreate9 and VR::VR(). Returns nullptr on 2D flatscreen fallback.
	vr::IVRSystem* EnsureOpenVRInitialized();
	void NotifyVRSessionShutdown();
	bool IsFlatFallbackMode();
	void SetFlatFallbackMode();

	void GetConfiguredVRRenderTargetSize(uint32_t* outWidth, uint32_t* outHeight, float* outScale = nullptr);
	bool QueryOpenVROutputDevice(uint64_t& outPhysDev, void* vkInstance);
	void EnforceVRWindowedMode(HWND hwnd);
	D3DMULTISAMPLE_TYPE MapSamplesToMultisampleType(uint32_t samples);
	uint32_t MapMultisampleTypeToSamples(D3DMULTISAMPLE_TYPE msaa);

	// Computes aspect-preserving crop rectangle for desktop mirroring (F5 MirrorFill).
	inline RECT ComputeMirrorCropRect(uint32_t srcWidth, uint32_t srcHeight, uint32_t dstWidth, uint32_t dstHeight, bool mirrorFill) noexcept
	{
		RECT r{ 0, 0, static_cast<LONG>(srcWidth), static_cast<LONG>(srcHeight) };
		if (!mirrorFill || srcWidth == 0 || srcHeight == 0 || dstWidth == 0 || dstHeight == 0)
			return r;

		const double srcAspect = static_cast<double>(srcWidth) / static_cast<double>(srcHeight);
		const double dstAspect = static_cast<double>(dstWidth) / static_cast<double>(dstHeight);

		if (srcAspect < dstAspect)
		{
			const LONG cropH = std::clamp(static_cast<LONG>(std::lround(static_cast<double>(srcWidth) / dstAspect)), 1L, static_cast<LONG>(srcHeight));
			const LONG top = (static_cast<LONG>(srcHeight) - cropH) / 2L;
			r.top = top;
			r.bottom = top + cropH;
		}
		else if (srcAspect > dstAspect)
		{
			const LONG cropW = std::clamp(static_cast<LONG>(std::lround(static_cast<double>(srcHeight) * dstAspect)), 1L, static_cast<LONG>(srcWidth));
			const LONG left = (static_cast<LONG>(srcWidth) - cropW) / 2L;
			r.left = left;
			r.right = left + cropW;
		}

		return r;
	}

	// Computes centered aspect-preserving destination rectangle on black background (MirrorFill=false).
	inline RECT ComputeMirrorPillarboxRect(uint32_t srcWidth, uint32_t srcHeight, uint32_t dstWidth, uint32_t dstHeight) noexcept
	{
		RECT r{ 0, 0, static_cast<LONG>(dstWidth), static_cast<LONG>(dstHeight) };
		if (srcWidth == 0 || srcHeight == 0 || dstWidth == 0 || dstHeight == 0)
			return r;

		const double srcAspect = static_cast<double>(srcWidth) / static_cast<double>(srcHeight);
		const double dstAspect = static_cast<double>(dstWidth) / static_cast<double>(dstHeight);

		if (srcAspect < dstAspect)
		{
			const LONG scaledW = std::clamp(static_cast<LONG>(std::lround(static_cast<double>(dstHeight) * srcAspect)), 1L, static_cast<LONG>(dstWidth));
			const LONG left = (static_cast<LONG>(dstWidth) - scaledW) / 2L;
			r.left = left;
			r.right = left + scaledW;
		}
		else if (srcAspect > dstAspect)
		{
			const LONG scaledH = std::clamp(static_cast<LONG>(std::lround(static_cast<double>(dstWidth) / srcAspect)), 1L, static_cast<LONG>(dstHeight));
			const LONG top = (static_cast<LONG>(dstHeight) - scaledH) / 2L;
			r.top = top;
			r.bottom = top + scaledH;
		}

		return r;
	}

	// Scales an aspect-rect computed in mirror-aspect space to actual backbuffer bounds with strict clamping.
	inline RECT ClampMirrorDestRect(const RECT& aspectRect, uint32_t aspectW, uint32_t aspectH, uint32_t bbW, uint32_t bbH) noexcept
	{
		RECT dst = aspectRect;
		const LONG maxW = static_cast<LONG>(bbW);
		const LONG maxH = static_cast<LONG>(bbH);
		const LONG maxDstLeft = std::max(0L, maxW - 1L);
		const LONG maxDstTop  = std::max(0L, maxH - 1L);
		if (aspectW > 0u && aspectH > 0u && (bbW != aspectW || bbH != aspectH))
		{
			dst.left = std::clamp(
				static_cast<LONG>(std::lround(static_cast<double>(aspectRect.left) * bbW / aspectW)),
				0L, maxDstLeft);
			dst.top = std::clamp(
				static_cast<LONG>(std::lround(static_cast<double>(aspectRect.top) * bbH / aspectH)),
				0L, maxDstTop);
			dst.right = std::clamp(
				static_cast<LONG>(std::lround(static_cast<double>(aspectRect.right) * bbW / aspectW)),
				std::min(dst.left + 1L, maxW), maxW);
			dst.bottom = std::clamp(
				static_cast<LONG>(std::lround(static_cast<double>(aspectRect.bottom) * bbH / aspectH)),
				std::min(dst.top + 1L, maxH), maxH);
		}
		else
		{
			dst.left   = std::clamp(dst.left, 0L, maxDstLeft);
			dst.top    = std::clamp(dst.top, 0L, maxDstTop);
			dst.right  = std::clamp(dst.right, std::min(dst.left + 1L, maxW), maxW);
			dst.bottom = std::clamp(dst.bottom, std::min(dst.top + 1L, maxH), maxH);
		}
		return dst;
	}

	class Bridge
	{
	public:
		virtual ~Bridge() = default;

		virtual IDirect3DDevice9* GetRawDevice() const = 0;

		// Queries fresh VkImage handle/format/dimensions for any D3D9 surface via ID3D9VkInteropTexture.
		// Must be called BEFORE LockSubmissionQueue() to avoid queue lock inversion.
		virtual bool AcquireSurfaceVulkanData(IDirect3DSurface9* surface, SharedTextureHolder& outHolder) = 0;

		// Transitions surface layouts -> VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL and flushes rendering commands.
		virtual bool PrepareSurfaceForSubmit(IDirect3DSurface9* surface, SharedTextureHolder& inOutHolder) = 0;
		virtual void RestoreSurfaceAfterSubmit(IDirect3DSurface9* surface, const SharedTextureHolder& holder) = 0;

		virtual void FlushRenderingCommands() = 0;
		virtual void LockSubmissionQueue() = 0;
		virtual void ReleaseSubmissionQueue() = 0;
		virtual void WaitDeviceIdle() = 0;
		virtual void ReleaseTrackedVrResources() = 0;
		virtual void ReleaseWaterMsaaResources() = 0;
		virtual void ResetEyesRenderedFlag() noexcept = 0;
		virtual void SetWaterRtCaptureSlot(int slot) noexcept = 0;
		virtual bool IsWaterRtCaptured() const noexcept = 0;
		virtual bool TryAddRefBridge() = 0;
		virtual void ReleaseBridge() = 0;
	};

	struct BridgeLease
	{
		Bridge* ptr = nullptr;
		BridgeLease() = default;
		explicit BridgeLease(Bridge* p) noexcept : ptr(p) {}
		~BridgeLease() { Reset(); }
		BridgeLease(const BridgeLease&) = delete;
		BridgeLease& operator=(const BridgeLease&) = delete;
		BridgeLease(BridgeLease&& other) noexcept : ptr(other.ptr) { other.ptr = nullptr; }
		BridgeLease& operator=(BridgeLease&& other) noexcept
		{
			if (this != &other)
			{
				Reset();
				ptr = other.ptr;
				other.ptr = nullptr;
			}
			return *this;
		}
		void Reset() noexcept
		{
			if (ptr)
			{
				ptr->ReleaseBridge();
				ptr = nullptr;
			}
		}
		Bridge* Get() const noexcept { return ptr; }
		Bridge* operator->() const noexcept { return ptr; }
		explicit operator bool() const noexcept { return ptr != nullptr; }
	};

	void        RegisterActiveBridge(Bridge* bridge) noexcept;
	void        UnregisterActiveBridge(Bridge* bridge) noexcept;
	void        SetVrOwnerBridge(Bridge* bridge) noexcept;
	bool        IsPrimaryOrVrOwnerBridge(const Bridge* bridge) noexcept;
	BridgeLease AcquireActiveBridge() noexcept;
	bool        HasActiveBridge() noexcept;
}
