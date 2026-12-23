#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <objidl.h>
#include <gdiplus.h>

#include "calibration_overlay.h"

#include <d3d9.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

#pragma comment(lib, "gdiplus.lib")

namespace InfraRender
{
	namespace
	{
		struct QuantizedVmKey
		{
			bool interactive = false;
			bool canUndo = false;
			bool showControllers = true;
			int  hoveredAction = 0;
			int  dPosTotal = 0;
			int  dPosX = 0, dPosY = 0, dPosZ = 0;
			int  dAngTotal = 0;
			int  dPitch = 0, dYaw = 0, dRoll = 0;
			std::string controllerType;
			std::string statusBanner;

			bool SameUiContent(const QuantizedVmKey& o) const noexcept
			{
				return interactive == o.interactive &&
				       canUndo == o.canUndo &&
				       showControllers == o.showControllers &&
				       hoveredAction == o.hoveredAction &&
				       dPosTotal == o.dPosTotal &&
				       dPosX == o.dPosX && dPosY == o.dPosY && dPosZ == o.dPosZ &&
				       dAngTotal == o.dAngTotal &&
				       dPitch == o.dPitch && dYaw == o.dYaw && dRoll == o.dRoll &&
				       controllerType == o.controllerType &&
				       statusBanner == o.statusBanner;
			}

			bool operator==(const QuantizedVmKey& o) const noexcept
			{
				return SameUiContent(o);
			}
		};

		int QuantizeTenth(float v) noexcept
		{
			return std::isfinite(v) ? static_cast<int>(std::lround(v * 10.0f)) : 0;
		}

		int QuantizeHundredth(float v) noexcept
		{
			return std::isfinite(v) ? static_cast<int>(std::lround(v * 100.0f)) : 0;
		}

		QuantizedVmKey BuildVmKey(const CalibrationOverlayViewModel& vm)
		{
			QuantizedVmKey k{};
			k.interactive     = vm.interactive;
			k.canUndo         = vm.canUndo;
			k.showControllers = vm.showControllers;
			k.hoveredAction   = static_cast<int>(vm.hoveredAction);
			k.dPosTotal     = QuantizeHundredth(vm.metrics.deltaPosTotalCm);
			k.dPosX         = QuantizeHundredth(vm.metrics.deltaPosCm.x);
			k.dPosY         = QuantizeHundredth(vm.metrics.deltaPosCm.y);
			k.dPosZ         = QuantizeHundredth(vm.metrics.deltaPosCm.z);
			k.dAngTotal     = QuantizeTenth(vm.metrics.deltaAngTotalDeg);
			k.dPitch        = QuantizeTenth(vm.metrics.deltaPitchDeg);
			k.dYaw          = QuantizeTenth(vm.metrics.deltaYawDeg);
			k.dRoll         = QuantizeTenth(vm.metrics.deltaRollDeg);
			k.controllerType = vm.controllerType;
			k.statusBanner  = vm.statusBanner;
			return k;
		}

		ULONG_PTR g_GdiplusToken = 0;
		bool g_GdiplusInitTried = false;
		bool g_HasLastVm = false;
		vr::VROverlayHandle_t g_LastHandle = vr::k_ulOverlayHandleInvalid;
		vr::VROverlayHandle_t g_CursorHandle = vr::k_ulOverlayHandleInvalid;
		bool g_CursorInitTried = false;
		bool g_CursorVisible = false;
		int  g_CursorColorMode = -1; // 0 = neutral, 1 = hovered button
		QuantizedVmKey g_LastVm{};
		std::unique_ptr<Gdiplus::Bitmap> g_Bitmap;
		std::vector<uint8_t> g_ScratchBgra;
		std::chrono::steady_clock::time_point g_LastDrawTime{};

		// Cross-thread state between Main Thread (GDI+ raster) and Render Thread (Vulkan SetOverlayTexture).
		std::mutex g_StateMutex;
		std::atomic<bool> g_WantVisibleFast{ false };
		std::atomic<bool> g_RenderShownFast{ false };
		std::vector<uint8_t> g_CpuBgraBuf;
		uint64_t g_CpuGen = 0u;
		bool g_WantVisible = false;
		float g_TargetWidthM = 0.72f;
		vr::ETrackingUniverseOrigin g_TargetOrigin = vr::TrackingUniverseStanding;
		vr::HmdMatrix34_t g_TargetTransform{};

		// Render-thread GPU resources (guarded by g_GpuMutex).
		std::mutex g_GpuMutex;
		IDirect3DDevice9*  g_GpuDevice = nullptr;
		IDirect3DTexture9* g_GpuTex = nullptr;
		IDirect3DSurface9* g_GpuSurf = nullptr;
		IDirect3DSurface9* g_SysSurf = nullptr;
		uint64_t g_GpuUploadedGen = 0u;
		uint64_t g_SubmittedGen = 0u;
		bool g_RenderShown = false;
		bool g_HasSubmittedTexture = false;
		bool g_HasSubmittedTransform = false;
		float g_SubmittedWidthM = 0.0f;
		vr::ETrackingUniverseOrigin g_SubmittedOrigin = vr::TrackingUniverseStanding;
		vr::HmdMatrix34_t g_SubmittedTransform{};

		void ReleaseGpuLocked() noexcept
		{
			if (g_GpuSurf) { g_GpuSurf->Release(); g_GpuSurf = nullptr; }
			if (g_GpuTex)  { g_GpuTex->Release();  g_GpuTex = nullptr; }
			if (g_SysSurf) { g_SysSurf->Release(); g_SysSurf = nullptr; }
			g_GpuDevice = nullptr;
			g_GpuUploadedGen = 0u;
			g_SubmittedGen = 0u;
			g_HasSubmittedTexture = false;
		}

		bool EnsureCursorOverlay(vr::IVROverlay* overlay)
		{
			if (!overlay)
				return false;
			if (g_CursorHandle != vr::k_ulOverlayHandleInvalid)
				return true;
			if (g_CursorInitTried)
				return false;
			g_CursorInitTried = true;

			vr::VROverlayHandle_t h = vr::k_ulOverlayHandleInvalid;
			if (overlay->CreateOverlay("InfraVRCalibrationCursorKey", "InfraVRCalibrationCursor", &h) != vr::VROverlayError_None ||
			    h == vr::k_ulOverlayHandleInvalid)
			{
				return false;
			}

			// Upload a static 32x32 anti-aliased dot ONCE so moving the cursor only updates the 3D overlay transform
			// (zero SetOverlayRaw IPC reallocations -> zero flicker and zero main-thread stutter).
			constexpr uint32_t kCursorPx = 32u;
			std::vector<uint8_t> rgba(static_cast<size_t>(kCursorPx) * kCursorPx * 4u, 0u);
			for (uint32_t y = 0; y < kCursorPx; ++y)
			{
				for (uint32_t x = 0; x < kCursorPx; ++x)
				{
					const float dx = (static_cast<float>(x) + 0.5f) - 16.0f;
					const float dy = (static_cast<float>(y) + 0.5f) - 16.0f;
					const float r = std::hypot(dx, dy);
					const float outerAlpha = std::clamp(14.0f - r, 0.0f, 1.0f);
					if (outerAlpha <= 0.0f)
						continue;
					const float innerBlend = std::clamp(11.0f - r, 0.0f, 1.0f);
					const uint8_t cr = static_cast<uint8_t>(std::lround(14.0f + innerBlend * (255.0f - 14.0f)));
					const uint8_t cg = static_cast<uint8_t>(std::lround(24.0f + innerBlend * (255.0f - 24.0f)));
					const uint8_t cb = static_cast<uint8_t>(std::lround(34.0f + innerBlend * (255.0f - 34.0f)));
					const uint8_t ca = static_cast<uint8_t>(std::lround(outerAlpha * 255.0f));
					const size_t idx = (static_cast<size_t>(y) * kCursorPx + x) * 4u;
					rgba[idx + 0u] = cr;
					rgba[idx + 1u] = cg;
					rgba[idx + 2u] = cb;
					rgba[idx + 3u] = ca;
				}
			}

			if (overlay->SetOverlayRaw(h, rgba.data(), kCursorPx, kCursorPx, 4u) != vr::VROverlayError_None)
			{
				overlay->DestroyOverlay(h);
				return false;
			}

			overlay->SetOverlayInputMethod(h, vr::VROverlayInputMethod_None);
			overlay->SetOverlayCurvature(h, 0.0f);
			overlay->SetOverlaySortOrder(h, 3u);
			overlay->SetOverlayWidthInMeters(h, 0.018f);
			overlay->SetOverlayAlpha(h, 0.98f);
			overlay->HideOverlay(h);

			g_CursorHandle = h;
			g_CursorVisible = false;
			g_CursorColorMode = -1;
			return true;
		}

		void HideCursorOverlay(vr::IVROverlay* overlay)
		{
			if (g_CursorVisible && overlay && g_CursorHandle != vr::k_ulOverlayHandleInvalid)
				overlay->HideOverlay(g_CursorHandle);
			g_CursorVisible = false;
		}

		void UpdateCursorOverlay(
			vr::IVROverlay* overlay,
			vr::ETrackingUniverseOrigin trackingOrigin,
			const vr::HmdMatrix34_t& panelTransform,
			float panelWidthM,
			const CalibrationOverlayViewModel& vm)
		{
			if (!overlay || !vm.interactive || !vm.hasRayCursor)
			{
				HideCursorOverlay(overlay);
				return;
			}
			if (!EnsureCursorOverlay(overlay))
				return;

			const float panelHeightM = panelWidthM *
				(static_cast<float>(CalibrationOverlay::kHeight) / static_cast<float>(CalibrationOverlay::kWidth));
			const float u = std::clamp(vm.cursorU, 0.0f, 1.0f);
			const float v = std::clamp(vm.cursorV, 0.0f, 1.0f);
			const float localX = (u - 0.5f) * panelWidthM;
			const float localY = (0.5f - v) * panelHeightM;
			constexpr float kFrontOffsetM = 0.002f;

			vr::HmdMatrix34_t curXform = panelTransform;
			for (int row = 0; row < 3; ++row)
			{
				curXform.m[row][3] =
					panelTransform.m[row][3] +
					panelTransform.m[row][0] * localX +
					panelTransform.m[row][1] * localY +
					panelTransform.m[row][2] * kFrontOffsetM;
			}

			const int colorMode = (vm.hoveredAction != VRHandMirror::StudioAction::None) ? 1 : 0;
			if (colorMode != g_CursorColorMode)
			{
				if (colorMode == 1)
					overlay->SetOverlayColor(g_CursorHandle, 0.38f, 1.0f, 0.66f);
				else
					overlay->SetOverlayColor(g_CursorHandle, 0.68f, 0.90f, 1.0f);
				g_CursorColorMode = colorMode;
			}

			overlay->SetOverlayTransformAbsolute(g_CursorHandle, trackingOrigin, &curXform);
			if (!g_CursorVisible)
			{
				overlay->ShowOverlay(g_CursorHandle);
				g_CursorVisible = true;
			}
		}

		bool EnsureGdiplus()
		{
			if (g_GdiplusToken != 0)
				return true;
			if (g_GdiplusInitTried)
				return false;
			g_GdiplusInitTried = true;
			Gdiplus::GdiplusStartupInput si{};
			return (Gdiplus::GdiplusStartup(&g_GdiplusToken, &si, nullptr) == Gdiplus::Ok) && (g_GdiplusToken != 0);
		}

		std::wstring Utf8ToWide(const std::string& s)
		{
			if (s.empty())
				return {};
			const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
			if (n <= 0)
				return {};
			std::wstring out(static_cast<size_t>(n), L'\0');
			MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
			return out;
		}

		void AddRoundRect(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float r)
		{
			const float d = std::min(r * 2.0f, std::min(w, h));
			path.AddArc(x, y, d, d, 180.0f, 90.0f);
			path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
			path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
			path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
			path.CloseFigure();
		}

		void DrawRoundBox(Gdiplus::Graphics& g, Gdiplus::Color fill, Gdiplus::Color border,
			float x, float y, float w, float h, float r, float penW = 1.5f)
		{
			Gdiplus::GraphicsPath path;
			AddRoundRect(path, x, y, w, h, r);
			Gdiplus::SolidBrush br(fill);
			Gdiplus::Pen pen(border, penW);
			g.FillPath(&br, &path);
			g.DrawPath(&pen, &path);
		}

		void DrawTextBox(Gdiplus::Graphics& g, const std::string& text, const Gdiplus::Font& font,
			Gdiplus::Color color, Gdiplus::RectF rect,
			Gdiplus::StringAlignment hAlign = Gdiplus::StringAlignmentNear)
		{
			const std::wstring wtext = Utf8ToWide(text);
			Gdiplus::SolidBrush br(color);
			Gdiplus::StringFormat fmt;
			fmt.SetAlignment(hAlign);
			fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
			fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
			g.DrawString(wtext.c_str(), static_cast<INT>(wtext.size()), &font, rect, &fmt, &br);
		}

		void DrawGauge(Gdiplus::Graphics& g, float x, float y, float w, float h, float frac01, Gdiplus::Color fillCol)
		{
			DrawRoundBox(g, Gdiplus::Color(255, 36, 42, 54), Gdiplus::Color(255, 36, 42, 54), x, y, w, h, h * 0.5f, 1.0f);
			const float clamped = std::clamp(std::isfinite(frac01) ? frac01 : 0.0f, 0.0f, 1.0f);
			const float fw = std::max(h, w * clamped);
			if (clamped > 0.005f)
				DrawRoundBox(g, fillCol, fillCol, x, y, fw, h, h * 0.5f, 1.0f);
		}

		void RenderPanelBgra(const CalibrationOverlayViewModel& vm, std::vector<uint8_t>& outBgra)
		{
			constexpr uint32_t kW = CalibrationOverlay::kWidth;
			constexpr uint32_t kH = CalibrationOverlay::kHeight;
			const float W = static_cast<float>(kW);
			const float H = static_cast<float>(kH);

			if (!g_Bitmap)
				g_Bitmap = std::make_unique<Gdiplus::Bitmap>(static_cast<INT>(kW), static_cast<INT>(kH), PixelFormat32bppARGB);
			Gdiplus::Bitmap& bmp = *g_Bitmap;
			Gdiplus::Graphics g(&bmp);
			g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
			g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
			g.Clear(Gdiplus::Color(0, 0, 0, 0));

			DrawRoundBox(g, Gdiplus::Color(238, 16, 20, 28), Gdiplus::Color(255, 80, 128, 190),
				4.0f, 4.0f, W - 8.0f, H - 8.0f, 18.0f, 2.5f);

			Gdiplus::FontFamily ff(L"Segoe UI");
			Gdiplus::Font fTitle(&ff, 26.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
			Gdiplus::Font fHeading(&ff, 18.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
			Gdiplus::Font fMetric(&ff, 30.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
			Gdiplus::Font fSub(&ff, 17.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
			Gdiplus::Font fBtn(&ff, 20.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);

			// Header + alignment badge
			const std::string headerTitle = (!vm.controllerType.empty() && vm.controllerType != "default")
				? ("HAND ALIGNMENT [" + vm.controllerType + "]")
				: "HAND ALIGNMENT (LEFT vs RIGHT)";
			DrawTextBox(g, headerTitle, fTitle, Gdiplus::Color(255, 240, 246, 255),
				Gdiplus::RectF(28.0f, 18.0f, 650.0f, 44.0f));

			const float dPos = vm.metrics.deltaPosTotalCm;
			const float dAng = vm.metrics.deltaAngTotalDeg;
			const bool aligned = (dPos < 0.8f && dAng < 3.0f);
			const bool warn = (!aligned && dPos < 2.2f && dAng < 8.0f);
			const Gdiplus::Color pillCol = aligned
				? Gdiplus::Color(255, 42, 168, 102)
				: (warn ? Gdiplus::Color(255, 212, 146, 36) : Gdiplus::Color(255, 204, 62, 62));
			DrawRoundBox(g, pillCol, pillCol, W - 260.0f, 22.0f, 232.0f, 38.0f, 19.0f, 1.0f);
			DrawTextBox(g, aligned ? "ALIGNED" : (warn ? "SLIGHT OFFSET" : "UNEVEN L vs R"),
				fHeading, Gdiplus::Color(255, 255, 255, 255),
				Gdiplus::RectF(W - 260.0f, 22.0f, 232.0f, 38.0f), Gdiplus::StringAlignmentCenter);

			// Divider
			Gdiplus::Pen divPen(Gdiplus::Color(110, 120, 145, 180), 1.5f);
			g.DrawLine(&divPen, 28.0f, 74.0f, W - 28.0f, 74.0f);

			// Two difference cards side-by-side
			const float cardY = 90.0f;
			const float cardH = 172.0f;
			const float cardW = (W - 76.0f) * 0.5f;
			const float lx = 28.0f;
			const float rx = lx + cardW + 20.0f;
			const Gdiplus::Color cardBg(245, 24, 30, 42);
			const Gdiplus::Color cardBorder(255, 58, 72, 96);

			const Gdiplus::Color posCol = (dPos < 0.8f)
				? Gdiplus::Color(255, 86, 224, 142)
				: ((dPos < 2.2f) ? Gdiplus::Color(255, 246, 192, 74) : Gdiplus::Color(255, 246, 106, 98));
			DrawRoundBox(g, cardBg, cardBorder, lx, cardY, cardW, cardH, 12.0f);
			DrawTextBox(g, "POSITION DIFFERENCE", fHeading, Gdiplus::Color(255, 146, 194, 242),
				Gdiplus::RectF(lx + 18.0f, cardY + 12.0f, cardW - 36.0f, 26.0f));
			DrawTextBox(g, VRHandMirror::FormatCm(dPos), fMetric, posCol,
				Gdiplus::RectF(lx + 18.0f, cardY + 42.0f, cardW - 36.0f, 38.0f));
			DrawGauge(g, lx + 18.0f, cardY + 88.0f, cardW - 36.0f, 14.0f, dPos / 5.0f, posCol);
			DrawTextBox(g,
				"Fwd " + VRHandMirror::FormatCm(vm.metrics.deltaPosCm.x, true) +
				"   Out " + VRHandMirror::FormatCm(vm.metrics.deltaPosCm.y, true) +
				"   Up " + VRHandMirror::FormatCm(vm.metrics.deltaPosCm.z, true),
				fSub, Gdiplus::Color(255, 196, 208, 224),
				Gdiplus::RectF(lx + 18.0f, cardY + 114.0f, cardW - 36.0f, 44.0f));

			const Gdiplus::Color angCol = (dAng < 3.0f)
				? Gdiplus::Color(255, 86, 224, 142)
				: ((dAng < 8.0f) ? Gdiplus::Color(255, 246, 192, 74) : Gdiplus::Color(255, 246, 106, 98));
			DrawRoundBox(g, cardBg, cardBorder, rx, cardY, cardW, cardH, 12.0f);
			DrawTextBox(g, "ANGLE DIFFERENCE", fHeading, Gdiplus::Color(255, 146, 194, 242),
				Gdiplus::RectF(rx + 18.0f, cardY + 12.0f, cardW - 36.0f, 26.0f));
			DrawTextBox(g, VRHandMirror::FormatDegrees(dAng), fMetric, angCol,
				Gdiplus::RectF(rx + 18.0f, cardY + 42.0f, cardW - 36.0f, 38.0f));
			DrawGauge(g, rx + 18.0f, cardY + 88.0f, cardW - 36.0f, 14.0f, dAng / 15.0f, angCol);
			DrawTextBox(g,
				"Pitch " + VRHandMirror::FormatDegrees(vm.metrics.deltaPitchDeg, true) +
				"   Yaw " + VRHandMirror::FormatDegrees(vm.metrics.deltaYawDeg, true) +
				"   Roll " + VRHandMirror::FormatDegrees(vm.metrics.deltaRollDeg, true),
				fSub, Gdiplus::Color(255, 196, 208, 224),
				Gdiplus::RectF(rx + 18.0f, cardY + 114.0f, cardW - 36.0f, 44.0f));

			// Hint / status line
			std::string hint = vm.statusBanner;
			if (hint.empty())
			{
				if (vm.interactive)
				{
					hint = "Point your index finger at a button and pull Trigger to mirror hands.";
				}
				else if (vm.controllerType == "vive_controller" || vm.controllerType == "holographic_controller")
				{
					hint = "Click Stick/Trackpad while calibrating to open the Mirror buttons.";
				}
				else
				{
					hint = "Tap B while calibrating to open the Mirror buttons.";
				}
			}
			DrawTextBox(g, hint, fSub,
				vm.statusBanner.empty() ? Gdiplus::Color(255, 178, 192, 212) : Gdiplus::Color(255, 124, 236, 172),
				Gdiplus::RectF(28.0f, 274.0f, W - 56.0f, 36.0f), Gdiplus::StringAlignmentCenter);

			// Interactive buttons (when pinned)
			if (vm.interactive)
			{
				for (const auto& btn : VRHandMirror::kStudioButtons)
				{
					const float bx = btn.u0 * W;
					const float by = btn.v0 * H;
					const float bw = (btn.u1 - btn.u0) * W;
					const float bh = (btn.v1 - btn.v0) * H;
					const bool disabled = (btn.action == VRHandMirror::StudioAction::Undo && !vm.canUndo);
					const bool hovered = (!disabled && vm.hoveredAction == btn.action);
					const bool primary = (btn.action == VRHandMirror::StudioAction::Symmetrize5050 ||
					                      btn.action == VRHandMirror::StudioAction::SaveAndClose);
					const bool activeToggle = (btn.action == VRHandMirror::StudioAction::ToggleControllers && vm.showControllers);

					Gdiplus::Color bg = disabled ? Gdiplus::Color(200, 32, 36, 46)
						: (hovered ? Gdiplus::Color(255, 58, 134, 220)
						: (activeToggle ? Gdiplus::Color(255, 28, 102, 86)
						: (primary ? Gdiplus::Color(255, 34, 86, 142) : Gdiplus::Color(255, 36, 46, 64))));
					Gdiplus::Color brd = hovered ? Gdiplus::Color(255, 166, 224, 255)
						: (activeToggle ? Gdiplus::Color(255, 86, 210, 158) : Gdiplus::Color(255, 76, 98, 128));
					Gdiplus::Color fg = disabled ? Gdiplus::Color(255, 112, 122, 138) : Gdiplus::Color(255, 245, 249, 255);

					const char* label = btn.label;
					if (btn.action == VRHandMirror::StudioAction::ToggleControllers)
						label = vm.showControllers ? "Controllers: ON" : "Controllers: OFF";

					DrawRoundBox(g, bg, brd, bx, by, bw, bh, 10.0f, hovered ? 2.5f : 1.5f);
					DrawTextBox(g, label, fBtn, fg, Gdiplus::RectF(bx, by, bw, bh), Gdiplus::StringAlignmentCenter);
				}
			}

			// Lock GDI+ BGRA bitmap and copy directly (D3DFMT_A8R8G8B8 / VK_FORMAT_B8G8R8A8_UNORM matches natively)
			outBgra.resize(static_cast<size_t>(kW) * static_cast<size_t>(kH) * 4u);
			Gdiplus::Rect lockRect(0, 0, static_cast<INT>(kW), static_cast<INT>(kH));
			Gdiplus::BitmapData bd{};
			if (bmp.LockBits(&lockRect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) == Gdiplus::Ok)
			{
				const auto* srcBase = static_cast<const uint8_t*>(bd.Scan0);
				const size_t rowBytes = static_cast<size_t>(kW) * 4u;
				for (uint32_t y = 0; y < kH; ++y)
				{
					const uint8_t* srcRow = srcBase + static_cast<ptrdiff_t>(y) * bd.Stride;
					uint8_t* dstRow = outBgra.data() + static_cast<size_t>(y) * rowBytes;
					std::memcpy(dstRow, srcRow, rowBytes);
				}
				bmp.UnlockBits(&bd);
			}
		}
	}

	void CalibrationOverlay::UpdateAndSubmit(
		vr::IVROverlay* overlay,
		vr::VROverlayHandle_t handle,
		vr::ETrackingUniverseOrigin trackingOrigin,
		const vr::HmdMatrix34_t& transform,
		const CalibrationOverlayViewModel& vm,
		bool forceRedraw)
	{
		if (!overlay || handle == vr::k_ulOverlayHandleInvalid || !EnsureGdiplus())
			return;

		if (handle != g_LastHandle)
		{
			g_LastHandle = handle;
			g_HasLastVm = false;
			std::lock_guard<std::mutex> gLock(g_GpuMutex);
			g_HasSubmittedTexture = false;
			g_HasSubmittedTransform = false;
			g_RenderShown = false;
			g_RenderShownFast.store(false, std::memory_order_release);
		}

		const auto now = std::chrono::steady_clock::now();
		const QuantizedVmKey curKey = BuildVmKey(vm);
		const bool mustDraw = forceRedraw || !g_HasLastVm;
		const bool hoverChanged = g_HasLastVm && (curKey.hoveredAction != g_LastVm.hoveredAction);
		const bool contentChanged = !g_HasLastVm || !(curKey == g_LastVm);
		if (mustDraw || contentChanged)
		{
			const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_LastDrawTime).count();
			// Instant response on hover/button change (GPU SetOverlayTexture has zero IPC flash);
			// mildly throttle continuous metric dragging during Grip+A.
			const long long minIntervalMs = hoverChanged ? 0 : 33;
			if (mustDraw || elapsedMs >= minIntervalMs)
			{
				RenderPanelBgra(vm, g_ScratchBgra);
				{
					std::lock_guard<std::mutex> lock(g_StateMutex);
					g_CpuBgraBuf.swap(g_ScratchBgra);
					++g_CpuGen;
				}
				g_LastVm = curKey;
				g_HasLastVm = true;
				g_LastDrawTime = now;
			}
		}

		const float widthM = vm.interactive ? 0.72f : 0.58f;
		{
			std::lock_guard<std::mutex> lock(g_StateMutex);
			g_WantVisible = true;
			g_TargetWidthM = widthM;
			g_TargetOrigin = trackingOrigin;
			g_TargetTransform = transform;
		}
		g_WantVisibleFast.store(true, std::memory_order_release);

		UpdateCursorOverlay(overlay, trackingOrigin, transform, widthM, vm);
	}

	IDirect3DSurface9* CalibrationOverlay::PrepareGpuSurfaceOnRenderThread(
		IDirect3DDevice9* rawDev,
		RenderFrameState& outState)
	{
		outState = RenderFrameState{};
		if (!g_WantVisibleFast.load(std::memory_order_acquire) &&
		    !g_RenderShownFast.load(std::memory_order_acquire))
		{
			return nullptr;
		}

		uint64_t cpuGen = 0u;
		bool wantVisible = false;
		float widthM = 0.72f;
		vr::ETrackingUniverseOrigin origin = vr::TrackingUniverseStanding;
		vr::HmdMatrix34_t transform{};
		{
			std::lock_guard<std::mutex> lock(g_StateMutex);
			wantVisible = g_WantVisible;
			cpuGen = g_CpuGen;
			widthM = g_TargetWidthM;
			origin = g_TargetOrigin;
			transform = g_TargetTransform;
		}

		std::lock_guard<std::mutex> gLock(g_GpuMutex);
		outState.wantVisible = wantVisible;
		outState.currentlyShown = g_RenderShown;
		outState.hasSubmittedTexture = g_HasSubmittedTexture;
		outState.widthM = widthM;
		outState.origin = origin;
		outState.transform = transform;
		outState.widthChanged = !g_HasSubmittedTransform || (widthM != g_SubmittedWidthM);
		outState.transformChanged = !g_HasSubmittedTransform || (origin != g_SubmittedOrigin) ||
			(std::memcmp(&transform, &g_SubmittedTransform, sizeof(transform)) != 0);

		if (!wantVisible || !rawDev || cpuGen == 0u)
			return nullptr;

		if (g_GpuDevice != rawDev)
		{
			ReleaseGpuLocked();
			g_GpuDevice = rawDev;
		}

		const bool needUpload = (g_GpuUploadedGen != cpuGen) || !g_GpuSurf;
		const bool needSubmit = needUpload || !g_HasSubmittedTexture || (g_SubmittedGen != cpuGen);
		outState.needTextureUpload = needSubmit;
		outState.uploadedGen = cpuGen;

		if (!needSubmit)
			return nullptr;

		if (!g_GpuTex)
		{
			if (FAILED(rawDev->CreateTexture(
				    kWidth, kHeight, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_GpuTex, nullptr)) || !g_GpuTex)
			{
				ReleaseGpuLocked();
				return nullptr;
			}
			if (FAILED(g_GpuTex->GetSurfaceLevel(0, &g_GpuSurf)) || !g_GpuSurf)
			{
				ReleaseGpuLocked();
				return nullptr;
			}
		}

		if (!g_SysSurf)
		{
			if (FAILED(rawDev->CreateOffscreenPlainSurface(
				    kWidth, kHeight, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &g_SysSurf, nullptr)) || !g_SysSurf)
			{
				ReleaseGpuLocked();
				return nullptr;
			}
		}

		if (needUpload)
		{
			D3DLOCKED_RECT lr{};
			bool copied = false;
			if (SUCCEEDED(g_SysSurf->LockRect(&lr, nullptr, 0)))
			{
				if (lr.pBits && lr.Pitch >= static_cast<INT>(kWidth * 4u))
				{
					std::lock_guard<std::mutex> lock(g_StateMutex);
					const size_t expected = static_cast<size_t>(kWidth) * static_cast<size_t>(kHeight) * 4u;
					if (g_CpuBgraBuf.size() == expected)
					{
						const size_t rowBytes = static_cast<size_t>(kWidth) * 4u;
						auto* dstBase = static_cast<uint8_t*>(lr.pBits);
						for (uint32_t y = 0; y < kHeight; ++y)
						{
							std::memcpy(
								dstBase + static_cast<size_t>(y) * static_cast<size_t>(lr.Pitch),
								g_CpuBgraBuf.data() + static_cast<size_t>(y) * rowBytes,
								rowBytes);
						}
						cpuGen = g_CpuGen;
						outState.uploadedGen = cpuGen;
						copied = true;
					}
				}
				g_SysSurf->UnlockRect();
			}

			if (!copied || FAILED(rawDev->UpdateSurface(g_SysSurf, nullptr, g_GpuSurf, nullptr)))
				return nullptr;
			g_GpuUploadedGen = cpuGen;
		}

		g_GpuSurf->AddRef();
		return g_GpuSurf;
	}

	void CalibrationOverlay::CommitRenderState(
		uint64_t submittedGen,
		bool textureValid,
		bool shown,
		float widthM,
		vr::ETrackingUniverseOrigin origin,
		const vr::HmdMatrix34_t& transform)
	{
		std::lock_guard<std::mutex> gLock(g_GpuMutex);
		if (textureValid)
		{
			g_SubmittedGen = submittedGen;
			g_HasSubmittedTexture = true;
		}
		g_RenderShown = shown;
		g_RenderShownFast.store(shown, std::memory_order_release);
		g_SubmittedWidthM = widthM;
		g_SubmittedOrigin = origin;
		g_SubmittedTransform = transform;
		g_HasSubmittedTransform = true;
	}

	void CalibrationOverlay::CommitHiddenState()
	{
		std::lock_guard<std::mutex> gLock(g_GpuMutex);
		g_RenderShown = false;
		g_RenderShownFast.store(false, std::memory_order_release);
		g_HasSubmittedTransform = false;
	}

	bool CalibrationOverlay::FallbackUploadRaw(vr::IVROverlay* overlay, vr::VROverlayHandle_t handle)
	{
		if (!overlay || handle == vr::k_ulOverlayHandleInvalid)
			return false;
		std::vector<uint8_t> rgba;
		{
			std::lock_guard<std::mutex> lock(g_StateMutex);
			const size_t expected = static_cast<size_t>(kWidth) * static_cast<size_t>(kHeight) * 4u;
			if (g_CpuBgraBuf.size() != expected)
				return false;
			rgba.resize(expected);
			for (size_t i = 0; i < expected; i += 4u)
			{
				rgba[i + 0u] = g_CpuBgraBuf[i + 2u];
				rgba[i + 1u] = g_CpuBgraBuf[i + 1u];
				rgba[i + 2u] = g_CpuBgraBuf[i + 0u];
				rgba[i + 3u] = g_CpuBgraBuf[i + 3u];
			}
		}
		return overlay->SetOverlayRaw(handle, rgba.data(), kWidth, kHeight, 4u) == vr::VROverlayError_None;
	}

	void CalibrationOverlay::Hide(vr::IVROverlay* overlay, vr::VROverlayHandle_t handle)
	{
		(void)handle;
		{
			std::lock_guard<std::mutex> lock(g_StateMutex);
			g_WantVisible = false;
		}
		g_WantVisibleFast.store(false, std::memory_order_release);
		HideCursorOverlay(overlay);
	}

	void CalibrationOverlay::OnDeviceReset(IDirect3DDevice9* rawDev)
	{
		std::lock_guard<std::mutex> gLock(g_GpuMutex);
		if (!rawDev || g_GpuDevice == rawDev)
			ReleaseGpuLocked();
	}

	void CalibrationOverlay::Shutdown()
	{
		if (g_CursorHandle != vr::k_ulOverlayHandleInvalid)
		{
			if (vr::IVROverlay* overlay = vr::VROverlay())
				overlay->DestroyOverlay(g_CursorHandle);
			g_CursorHandle = vr::k_ulOverlayHandleInvalid;
		}
		g_CursorInitTried = false;
		g_CursorVisible = false;
		g_CursorColorMode = -1;
		g_HasLastVm = false;
		g_LastHandle = vr::k_ulOverlayHandleInvalid;
		{
			std::lock_guard<std::mutex> lock(g_StateMutex);
			g_WantVisible = false;
			g_CpuGen = 0u;
			g_CpuBgraBuf.clear();
			g_CpuBgraBuf.shrink_to_fit();
		}
		g_WantVisibleFast.store(false, std::memory_order_release);
		{
			std::lock_guard<std::mutex> gLock(g_GpuMutex);
			ReleaseGpuLocked();
			g_RenderShown = false;
			g_HasSubmittedTransform = false;
		}
		g_RenderShownFast.store(false, std::memory_order_release);
		std::vector<uint8_t>().swap(g_ScratchBgra);
		g_Bitmap.reset();
		if (g_GdiplusToken != 0)
		{
			Gdiplus::GdiplusShutdown(g_GdiplusToken);
			g_GdiplusToken = 0;
		}
		g_GdiplusInitTried = false;
	}
}
