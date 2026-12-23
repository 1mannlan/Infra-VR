#pragma once

// Minimal Vulkan ABI + Stock-DXVK Interop COM declarations (identical across DXVK v2.7.1 and v3.1.1).
// Eliminates the 449-file vendored dxvk/ fork and Vulkan SDK link-time dependency.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <d3d9.h>
#include <cstddef>
#include <cstdint>

#ifndef DXVK_VK_INTEROP_MINIMAL_TYPES
#define DXVK_VK_INTEROP_MINIMAL_TYPES

// Ensure openvr.h uses opaque Vulkan structs instead of pulling <vulkan/vulkan.h>.
#ifndef VK_DEFINE_HANDLE
#define VK_DEFINE_HANDLE(object) typedef struct object##_T* object;
#endif
#ifndef VK_DEFINE_NON_DISPATCHABLE_HANDLE
#define VK_DEFINE_NON_DISPATCHABLE_HANDLE(object) typedef uint64_t object;
#endif

VK_DEFINE_HANDLE(VkInstance)
VK_DEFINE_HANDLE(VkPhysicalDevice)
VK_DEFINE_HANDLE(VkDevice)
VK_DEFINE_HANDLE(VkQueue)
VK_DEFINE_NON_DISPATCHABLE_HANDLE(VkImage)

using VkFlags = uint32_t;
using VkBool32 = uint32_t;
using VkImageAspectFlags = VkFlags;
using VkImageUsageFlags = VkFlags;
using VkImageCreateFlags = VkFlags;

enum VkStructureType : int32_t
{
	VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO = 14
};

enum VkImageLayout : int32_t
{
	VK_IMAGE_LAYOUT_UNDEFINED = 0,
	VK_IMAGE_LAYOUT_GENERAL = 1,
	VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL = 2,
	VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL = 6,
	VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL = 7,
	VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL = 5
};

enum VkImageType : int32_t
{
	VK_IMAGE_TYPE_1D = 0,
	VK_IMAGE_TYPE_2D = 1,
	VK_IMAGE_TYPE_3D = 2
};

enum VkFormat : int32_t
{
	VK_FORMAT_UNDEFINED = 0
};

enum VkSampleCountFlagBits : uint32_t
{
	VK_SAMPLE_COUNT_1_BIT = 0x00000001
};

enum VkImageTiling : int32_t
{
	VK_IMAGE_TILING_OPTIMAL = 0
};

enum VkSharingMode : int32_t
{
	VK_SHARING_MODE_EXCLUSIVE = 0
};

enum VkImageAspectFlagBits : uint32_t
{
	VK_IMAGE_ASPECT_COLOR_BIT = 0x00000001
};

struct VkExtent3D
{
	uint32_t width;
	uint32_t height;
	uint32_t depth;
};

struct VkImageSubresourceRange
{
	VkImageAspectFlags aspectMask;
	uint32_t           baseMipLevel;
	uint32_t           levelCount;
	uint32_t           baseArrayLayer;
	uint32_t           layerCount;
};

struct VkImageCreateInfo
{
	VkStructureType       sType;
	const void*           pNext;
	VkImageCreateFlags    flags;
	VkImageType           imageType;
	VkFormat              format;
	VkExtent3D            extent;
	uint32_t              mipLevels;
	uint32_t              arrayLayers;
	VkSampleCountFlagBits samples;
	VkImageTiling         tiling;
	VkImageUsageFlags     usage;
	VkSharingMode         sharingMode;
	uint32_t              queueFamilyIndexCount;
	const uint32_t*       pQueueFamilyIndices;
	VkImageLayout         initialLayout;
};

#endif // DXVK_VK_INTEROP_MINIMAL_TYPES

// Stock-DXVK D3D9 Interop Interfaces (from upstream src/d3d9/d3d9_interfaces.h)
MIDL_INTERFACE("3461a81b-ce41-485b-b6b5-fcf08ba6a6bd")
ID3D9VkInteropInterface : public IUnknown
{
	virtual void STDMETHODCALLTYPE GetInstanceHandle(VkInstance* pInstance) = 0;
	virtual void STDMETHODCALLTYPE GetPhysicalDeviceHandle(UINT Adapter, VkPhysicalDevice* pPhysicalDevice) = 0;
};

MIDL_INTERFACE("d6589ed4-7a37-4096-bac2-223b25ae31d2")
ID3D9VkInteropInterface1 : public ID3D9VkInteropInterface
{
	virtual HRESULT STDMETHODCALLTYPE GetInstanceExtensions(UINT* pExtensionCount, const char** ppExtensions) = 0;
};

MIDL_INTERFACE("d56344f5-8d35-46fd-806d-94c351b472c1")
ID3D9VkInteropTexture : public IUnknown
{
	virtual HRESULT STDMETHODCALLTYPE GetVulkanImageInfo(
		VkImage* pHandle,
		VkImageLayout* pLayout,
		VkImageCreateInfo* pInfo) = 0;
};

struct D3D9VkExtImageDesc
{
	D3DRESOURCETYPE     Type;
	UINT                Width;
	UINT                Height;
	UINT                Depth;
	UINT                MipLevels;
	DWORD               Usage;
	D3DFORMAT           Format;
	D3DPOOL             Pool;
	D3DMULTISAMPLE_TYPE MultiSample;
	DWORD               MultiSampleQuality;
	bool                Discard;
	bool                IsAttachmentOnly;
	bool                IsLockable;
	VkImageUsageFlags   ImageUsage;
};

MIDL_INTERFACE("2eaa4b89-0107-4bdb-87f7-0f541c493ce0")
ID3D9VkInteropDevice : public IUnknown
{
	virtual void STDMETHODCALLTYPE GetVulkanHandles(
		VkInstance* pInstance,
		VkPhysicalDevice* pPhysDev,
		VkDevice* pDevice) = 0;

	virtual void STDMETHODCALLTYPE GetSubmissionQueue(
		VkQueue* pQueue,
		uint32_t* pQueueIndex,
		uint32_t* pQueueFamilyIndex) = 0;

	virtual void STDMETHODCALLTYPE TransitionTextureLayout(
		ID3D9VkInteropTexture* pTexture,
		const VkImageSubresourceRange* pSubresources,
		VkImageLayout OldLayout,
		VkImageLayout NewLayout) = 0;

	virtual void STDMETHODCALLTYPE FlushRenderingCommands() = 0;
	virtual void STDMETHODCALLTYPE LockSubmissionQueue() = 0;
	virtual void STDMETHODCALLTYPE ReleaseSubmissionQueue() = 0;
	virtual void STDMETHODCALLTYPE LockDevice() = 0;
	virtual void STDMETHODCALLTYPE UnlockDevice() = 0;

	virtual bool STDMETHODCALLTYPE WaitForResource(
		IDirect3DResource9* pResource,
		DWORD MapFlags) = 0;

	virtual HRESULT STDMETHODCALLTYPE CreateImage(
		const D3D9VkExtImageDesc* desc,
		IDirect3DResource9** ppResult) = 0;
};

struct __declspec(uuid("3461a81b-ce41-485b-b6b5-fcf08ba6a6bd")) ID3D9VkInteropInterface;
struct __declspec(uuid("d6589ed4-7a37-4096-bac2-223b25ae31d2")) ID3D9VkInteropInterface1;
struct __declspec(uuid("d56344f5-8d35-46fd-806d-94c351b472c1")) ID3D9VkInteropTexture;
struct __declspec(uuid("2eaa4b89-0107-4bdb-87f7-0f541c493ce0")) ID3D9VkInteropDevice;

static_assert(sizeof(VkExtent3D) == 12, "VkExtent3D ABI mismatch");
static_assert(sizeof(VkImageSubresourceRange) == 20, "VkImageSubresourceRange ABI mismatch");
static_assert(sizeof(VkImageCreateInfo) == 68, "VkImageCreateInfo x86 ABI mismatch");
static_assert(offsetof(D3D9VkExtImageDesc, ImageUsage) == 44, "D3D9VkExtImageDesc x86 ABI mismatch");
