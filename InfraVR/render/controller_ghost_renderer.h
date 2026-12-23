#pragma once

#include "openvr.h"

#include <cstdint>
#include <d3d9.h>
#include <mutex>
#include <string>

namespace InfraRender
{
	// Renders the user's real SteamVR 3D controller models (loaded via IVRRenderModels)
	// as semi-transparent, self-occluded ghost meshes directly into both VR eyes during calibration.
	class ControllerGhostRenderer
	{
	public:
		ControllerGhostRenderer() = default;
		~ControllerGhostRenderer();

		ControllerGhostRenderer(const ControllerGhostRenderer&) = delete;
		ControllerGhostRenderer& operator=(const ControllerGhostRenderer&) = delete;

		struct FrameParams
		{
			vr::HmdMatrix34_t hmdPose{};
			bool hmdPoseValid = false;
			vr::HmdMatrix34_t ctrlPose[2]{};  // 0 = physical left, 1 = physical right
			bool ctrlValid[2]{ false, false };
			float eyeIpd = 0.064f;
			float eyeIpdScale = 1.0f;
			float eyeZ = 0.0f;
			float tanHalfFovX = 1.0f;
			float tanHalfFovY = 1.0f;
		};

		// Main-thread update: caches SteamVR Prop_RenderModelName_String for each controller index
		// (only queries OpenVR when the tracked device index changes).
		void SyncControllerModelNames(
			vr::IVRSystem* system,
			vr::TrackedDeviceIndex_t leftIdx,
			vr::TrackedDeviceIndex_t rightIdx);

		// Render-thread entry point: draws both ghost controllers onto left/right eye RTs before MSAA resolve.
		void RenderDirect(
			IDirect3DDevice9* dev,
			IDirect3DSurface9* leftEyeSurf,
			IDirect3DSurface9* rightEyeSurf,
			uint32_t renderWidth,
			uint32_t renderHeight,
			const FrameParams& params);

		// Release D3DPOOL_DEFAULT GPU resources cleanly before IDirect3DDevice9::Reset or device destruction.
		void ReleaseGpuResources();
		void Shutdown();

	private:
		struct ControllerSlot
		{
			std::string            requestedName;
			std::string            loadedName;
			bool                   failed = false;
			bool                   texLoaded = false;
			bool                   texFailed = false;
			vr::TextureID_t        diffuseTexId = vr::INVALID_TEXTURE_ID;
			uint32_t               vertexCount = 0u;
			uint32_t               primitiveCount = 0u;
			IDirect3DVertexBuffer9* vb = nullptr;
			IDirect3DIndexBuffer9*  ib = nullptr;
			IDirect3DTexture9*      tex = nullptr;
		};

		bool EnsureSlotGpuReadyLocked(IDirect3DDevice9* dev, ControllerSlot& slot, const std::string& modelName);
		void ReleaseSlotGpuLocked(ControllerSlot& slot);
		void ReleaseGpuResourcesLocked();

		std::mutex               m_NamesMutex;
		vr::TrackedDeviceIndex_t m_CachedDevIdx[2]{ vr::k_unTrackedDeviceIndexInvalid, vr::k_unTrackedDeviceIndexInvalid };
		std::string              m_CachedModelNames[2];

		std::mutex               m_GpuMutex;
		ControllerSlot           m_Slots[2];

		IDirect3DDevice9*        m_Device = nullptr;
		IDirect3DStateBlock9*    m_StateBlock = nullptr;
		IDirect3DSurface9*       m_DepthSurf = nullptr;
		uint32_t                 m_DepthW = 0u;
		uint32_t                 m_DepthH = 0u;
	};
}
