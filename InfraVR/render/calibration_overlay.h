#pragma once

#include "../core/hand_mirror_math.h"
#include "openvr.h"

#include <cstdint>
#include <string>

struct IDirect3DDevice9;
struct IDirect3DSurface9;

namespace InfraRender
{
	struct CalibrationOverlayViewModel
	{
		bool interactive = false; // true = pinned panel with clickable buttons; false = live L vs R HUD during Grip+A
		bool canUndo = false;
		bool showControllers = true;
		bool hasRayCursor = false;
		float cursorU = 0.5f;
		float cursorV = 0.5f;
		VRHandMirror::StudioAction hoveredAction = VRHandMirror::StudioAction::None;
		std::string controllerType;
		std::string statusBanner;
		VRHandMirror::HandSymmetryMetrics metrics{};
	};

	class CalibrationOverlay
	{
	public:
		static constexpr uint32_t kWidth  = 960u;
		static constexpr uint32_t kHeight = 500u;

		struct RenderFrameState
		{
			bool                        wantVisible = false;
			bool                        currentlyShown = false;
			bool                        hasSubmittedTexture = false;
			bool                        needTextureUpload = false;
			bool                        widthChanged = false;
			bool                        transformChanged = false;
			uint64_t                    uploadedGen = 0u;
			float                       widthM = 0.72f;
			vr::ETrackingUniverseOrigin origin = vr::TrackingUniverseStanding;
			vr::HmdMatrix34_t           transform{};
		};

		// Main thread: updates panel CPU bitmap when content changed + moves static cursor overlay.
		static void UpdateAndSubmit(
			vr::IVROverlay* overlay,
			vr::VROverlayHandle_t handle,
			vr::ETrackingUniverseOrigin trackingOrigin,
			const vr::HmdMatrix34_t& transform,
			const CalibrationOverlayViewModel& vm,
			bool forceRedraw);

		// Render thread: uploads changed CPU pixels to a persistent D3D9 Vulkan-interop surface (no SetOverlayRaw flicker).
		static IDirect3DSurface9* PrepareGpuSurfaceOnRenderThread(
			IDirect3DDevice9* rawDev,
			RenderFrameState& outState);

		// Render thread: records successful SetOverlayTexture / ShowOverlay / HideOverlay transitions.
		static void CommitRenderState(
			uint64_t submittedGen,
			bool textureValid,
			bool shown,
			float widthM,
			vr::ETrackingUniverseOrigin origin,
			const vr::HmdMatrix34_t& transform);

		static void CommitHiddenState();

		// Failsafe fallback only if Vulkan interop texture submission fails.
		static bool FallbackUploadRaw(vr::IVROverlay* overlay, vr::VROverlayHandle_t handle);

		static void Hide(vr::IVROverlay* overlay, vr::VROverlayHandle_t handle);
		static void OnDeviceReset(IDirect3DDevice9* rawDev);
		static void Shutdown();
	};
}
