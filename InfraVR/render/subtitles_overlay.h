#pragma once

#include <cmath>

class Game;
class VR;
struct IDirect3DDevice9;
struct IDirect3DSurface9;
struct IDirect3DTexture9;

namespace InfraRender
{
	// Ensures short captions stay visible for at least minDuration seconds (accounting for
	// Source's cc_linger_time) while preserving longer captions and negative sentinels unchanged.
	inline float ComputeEffectiveSubtitleDuration(float duration, float lingerTime, float minDuration) noexcept
	{
		if (!std::isfinite(duration) || duration < 0.0f || !std::isfinite(minDuration) || minDuration <= 0.0f)
			return duration;
		const float safeLinger = (std::isfinite(lingerTime) && lingerTime > 0.0f) ? lingerTime : 0.0f;
		const float requiredBase = minDuration - safeLinger;
		return (requiredBase > duration) ? requiredBase : duration;
	}

	// Head-tracked VGUI closed-caption / subtitle OpenVR overlay.
	class SubtitlesOverlay
	{
	public:
		static constexpr int kTexWidth = 1024;
		static constexpr int kTexHeight = 256;

		static bool HasVisibleCaptions();
		static void ClearFrameCaptureState();
		static void ResetMapState();

		// Called from IPanel::PaintTraverse hook to discover and check visibility of HudCloseCaption/HudSubtitles.
		static bool OnPanelPaintTraverse(Game* game, VR* vr, unsigned int vguiPanel, bool& outSuppressWorldDraw);

		// Called on the main thread during Eye 1 RenderView to isolate caption painting into vrSubtitles RT.
		static void CaptureMainThread(Game* game, VR* vr);

		// Called on the render thread BEFORE LockSubmissionQueue() to run ps_2_0 max-RGB alpha reconstruction
		// onto a D3D9 RGBA8 render target and return an AddRef'd resolved surface ready for PrepareSurfaceForSubmit.
		// Caller MUST call Release() on the returned surface when finished.
		static IDirect3DSurface9* ProcessAlphaOnRenderThread(
			IDirect3DDevice9* rawDev,
			IDirect3DTexture9* rawSubTex,
			bool& outHasVisibleCaptions);

		static void OnDeviceReset(IDirect3DDevice9* rawDev = nullptr);
		static void Shutdown();
	};
}
