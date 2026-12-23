#include "subtitles_overlay.h"

#include "../core/hook_util.h"
#include "../core/log.h"
#include "../engine/game.h"
#include "../sdk/sdk.h"
#include "../vr/vr_session.h"

#include <d3d9.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>

namespace
{
	// Compiled offline with Windows SDK fxc.exe (/T ps_2_0 /E main):
	//   sampler2D tex0 : register(s0);
	//   float4 main(float2 uv : TEXCOORD0) : COLOR {
	//     float4 c = tex2D(tex0, uv);
	//     float m = max(c.r, max(c.g, c.b));
	//     return float4(c.rgb, saturate(max(c.a, m)));
	//   }
	alignas(DWORD) static constexpr BYTE kSubAlphaPs20[] =
	{
		  0,   2, 255, 255, 254, 255,
		 31,   0,  67,  84,  65,  66,
		 28,   0,   0,   0,  79,   0,
		  0,   0,   0,   2, 255, 255,
		  1,   0,   0,   0,  28,   0,
		  0,   0,   0,   1,   0,   0,
		 72,   0,   0,   0,  48,   0,
		  0,   0,   3,   0,   0,   0,
		  1,   0,   2,   0,  56,   0,
		  0,   0,   0,   0,   0,   0,
		116, 101, 120,  48,   0, 171,
		171, 171,   4,   0,  12,   0,
		  1,   0,   1,   0,   1,   0,
		  0,   0,   0,   0,   0,   0,
		112, 115,  95,  50,  95,  48,
		  0,  77, 105,  99, 114, 111,
		115, 111, 102, 116,  32,  40,
		 82,  41,  32,  72,  76,  83,
		 76,  32,  83, 104,  97, 100,
		101, 114,  32,  67, 111, 109,
		112, 105, 108, 101, 114,  32,
		 49,  48,  46,  49,   0, 171,
		 31,   0,   0,   2,   0,   0,
		  0, 128,   0,   0,   3, 176,
		 31,   0,   0,   2,   0,   0,
		  0, 144,   0,   8,  15, 160,
		 66,   0,   0,   3,   0,   0,
		 15, 128,   0,   0, 228, 176,
		  0,   8, 228, 160,  11,   0,
		  0,   3,   1,   0,   8, 128,
		  0,   0,  85, 128,   0,   0,
		170, 128,  11,   0,   0,   3,
		  2,   0,   8, 128,   0,   0,
		  0, 128,   1,   0, 255, 128,
		 11,   0,   0,   3,   1,   0,
		 24, 128,   0,   0, 255, 128,
		  2,   0, 255, 128,   1,   0,
		  0,   2,   1,   0,   7, 128,
		  0,   0, 228, 128,   1,   0,
		  0,   2,   0,   8,  15, 128,
		  1,   0, 228, 128, 255, 255,
		  0,   0
	};

	struct SubtitleQuadVertex
	{
		float x, y, z, rhw;
		float u, v;
	};

	// Ephemeral per-frame VPANEL latched during IPanel::PaintTraverse and immediately consumed/cleared
	// by CaptureMainThread in the same Eye 1 pass (never persisted across frames or hud_reloadscheme).
	std::atomic<unsigned int> s_SeenCaptionPanelThisFrame{ 0u };
	std::atomic<unsigned int> s_CapturingPanelId{ 0u };
	std::atomic<bool>         s_CapturingMainThread{ false };
	std::atomic<bool>         s_PaintedDuringCapture{ false };
	std::atomic<bool>         s_CapturedAnyThisFrame{ false };
	std::atomic<bool>         s_CaptionsVisibleNow{ false };

	std::mutex                s_GpuMutex;
	IDirect3DDevice9*         s_Device = nullptr;
	IDirect3DTexture9*        s_ResolvedTex = nullptr;
	IDirect3DSurface9*        s_ResolvedSurf = nullptr;
	IDirect3DPixelShader9*    s_AlphaShader = nullptr;
	IDirect3DStateBlock9*     s_SavedStateBlock = nullptr;

	void ReleaseGpuLocked()
	{
		if (s_SavedStateBlock)
		{
			s_SavedStateBlock->Release();
			s_SavedStateBlock = nullptr;
		}
		if (s_AlphaShader)
		{
			s_AlphaShader->Release();
			s_AlphaShader = nullptr;
		}
		if (s_ResolvedSurf)
		{
			s_ResolvedSurf->Release();
			s_ResolvedSurf = nullptr;
		}
		if (s_ResolvedTex)
		{
			s_ResolvedTex->Release();
			s_ResolvedTex = nullptr;
		}
		s_Device = nullptr;
	}

	bool EqualsIgnoreCaseAscii(const char* a, const char* b)
	{
		if (!a || !b)
			return false;
		return _stricmp(a, b) == 0;
	}
}

namespace InfraRender
{
	bool SubtitlesOverlay::HasVisibleCaptions()
	{
		return s_CapturedAnyThisFrame.load(std::memory_order_acquire) &&
		       s_CaptionsVisibleNow.load(std::memory_order_acquire);
	}

	void SubtitlesOverlay::ClearFrameCaptureState()
	{
		s_SeenCaptionPanelThisFrame.store(0u, std::memory_order_release);
		s_CapturedAnyThisFrame.store(false, std::memory_order_release);
		s_CaptionsVisibleNow.store(false, std::memory_order_release);
	}

	void SubtitlesOverlay::ResetMapState()
	{
		s_SeenCaptionPanelThisFrame.store(0u, std::memory_order_release);
		s_CapturingPanelId.store(0u, std::memory_order_release);
		s_PaintedDuringCapture.store(false, std::memory_order_release);
		s_CapturedAnyThisFrame.store(false, std::memory_order_release);
		s_CaptionsVisibleNow.store(false, std::memory_order_release);
	}

	bool SubtitlesOverlay::OnPanelPaintTraverse(Game* game, VR* vr, unsigned int vguiPanel, bool& outSuppressWorldDraw)
	{
		outSuppressWorldDraw = false;
		if (!game || !game->m_VguiPanel || !vr || !vr->m_IsVREnabled)
		{
			s_SeenCaptionPanelThisFrame.store(0u, std::memory_order_release);
			s_CaptionsVisibleNow.store(false, std::memory_order_release);
			return false;
		}

		if (s_CapturingMainThread.load(std::memory_order_acquire))
		{
			if (s_CapturingPanelId.load(std::memory_order_acquire) != 0u && game->m_VguiPanel->IsVisible(vguiPanel))
				s_PaintedDuringCapture.store(true, std::memory_order_release);
			return false;
		}

		if (vguiPanel == 0u)
			return false;

		const char* panelName = game->m_VguiPanel->GetName(vguiPanel);
		if (!panelName || (panelName[0] != 'H' && panelName[0] != 'h') ||
		    (!EqualsIgnoreCaseAscii(panelName, "HudCloseCaption") &&
		     !EqualsIgnoreCaseAscii(panelName, "HudSubtitles")))
		{
			return false;
		}

		if (!vr->m_SubtitlesTexture || vr->m_SubtitlesOverlayHandle == vr::k_ulOverlayHandleInvalid ||
		    vr->m_In3DViewControlMenu ||
		    !game->m_EngineClient || !game->m_EngineClient->IsInGame() ||
		    game->m_EngineClient->IsLevelMainMenuBackground() ||
		    game->m_EngineClient->IsPaused() ||
		    (game->m_VguiSurface && game->m_VguiSurface->IsCursorVisible()))
		{
			s_SeenCaptionPanelThisFrame.store(0u, std::memory_order_release);
			s_CaptionsVisibleNow.store(false, std::memory_order_release);
			return false;
		}

		const bool vis = game->m_VguiPanel->IsVisible(vguiPanel);
		// Latch the raw VPANEL only during Eye 1 (immediately consumed by CaptureMainThread at end of Eye 1);
		// on Eye 2 or non-VR passes still suppress world draw without leaving a cross-frame VPANEL handle behind.
		if (vr->m_ActiveEyePass == 1)
		{
			s_SeenCaptionPanelThisFrame.store(vis ? vguiPanel : 0u, std::memory_order_release);
			s_CaptionsVisibleNow.store(vis, std::memory_order_release);
		}

		// Suppress drawing closed captions into the world HUD when isolated VR overlay is active.
		outSuppressWorldDraw = true;
		return true;
	}

	void SubtitlesOverlay::CaptureMainThread(Game* game, VR* vr)
	{
		// Always consume and clear the per-frame latched VPANEL so raw VPanel* never outlives this pass.
		const unsigned int panelId = s_SeenCaptionPanelThisFrame.exchange(0u, std::memory_order_acq_rel);

		if (!game || !vr || !vr->m_IsVREnabled || !vr->m_SubtitlesTexture ||
		    !game->m_MaterialSystem || !game->m_VguiSurface || !game->m_VguiPanel)
		{
			s_CapturedAnyThisFrame.store(false, std::memory_order_release);
			return;
		}

		if (panelId == 0u)
		{
			s_CapturedAnyThisFrame.store(false, std::memory_order_release);
			return;
		}

		if (!s_CaptionsVisibleNow.load(std::memory_order_acquire) || !game->m_VguiPanel->IsVisible(panelId))
		{
			s_CapturedAnyThisFrame.store(false, std::memory_order_release);
			return;
		}

		IMatRenderContext* ctx = game->m_MaterialSystem->GetRenderContext();
		if (!ctx)
		{
			s_CapturedAnyThisFrame.store(false, std::memory_order_release);
			return;
		}

		int oldX = 0, oldY = 0;
		int panelW = 0, panelH = 0;
		game->m_VguiPanel->GetPos(panelId, oldX, oldY);
		game->m_VguiPanel->GetSize(panelId, panelW, panelH);

		ctx->PushRenderTargetAndViewport(vr->m_SubtitlesTexture, 0, 0, kTexWidth, kTexHeight);
		ctx->ClearColor4ub(0, 0, 0, 0);
		ctx->ClearBuffers(true, false, false);

		// Temporarily clamp oversized caption panels (e.g. >1080p) so text wraps cleanly inside 1024x256.
		int targetW = panelW;
		int targetH = panelH;
		bool resizedPanel = false;
		if (panelW > kTexWidth || panelH > kTexHeight)
		{
			targetW = std::clamp(panelW, 1, kTexWidth);
			targetH = std::clamp(panelH, 1, kTexHeight);
			game->m_VguiPanel->SetSize(panelId, targetW, targetH);
			resizedPanel = true;
		}

		// Anchor the caption box at bottom-center of the 1024x256 overlay target without clipping.
		const int targetX = std::clamp((kTexWidth - targetW) / 2, 0, kTexWidth - 1);
		const int targetY = std::clamp(kTexHeight - targetH, 0, kTexHeight - 1);
		game->m_VguiPanel->SetPos(panelId, targetX, targetY);
		game->m_VguiPanel->Solve(panelId);

		{
			struct CaptureFlagGuard
			{
				explicit CaptureFlagGuard(unsigned int id)
				{
					s_CapturingPanelId.store(id, std::memory_order_release);
					s_CapturingMainThread.store(true, std::memory_order_release);
				}
				~CaptureFlagGuard()
				{
					s_CapturingMainThread.store(false, std::memory_order_release);
					s_CapturingPanelId.store(0u, std::memory_order_release);
				}
			} captureGuard(panelId);
			s_PaintedDuringCapture.store(false, std::memory_order_release);
			game->m_VguiSurface->PaintTraverseEx(panelId, false);
		}

		if (resizedPanel)
			game->m_VguiPanel->SetSize(panelId, panelW, panelH);
		game->m_VguiPanel->SetPos(panelId, oldX, oldY);
		game->m_VguiPanel->Solve(panelId);
		ctx->PopRenderTargetAndViewport();
		ctx->Release();

		s_CapturedAnyThisFrame.store(s_PaintedDuringCapture.load(std::memory_order_acquire), std::memory_order_release);
	}

	IDirect3DSurface9* SubtitlesOverlay::ProcessAlphaOnRenderThread(
		IDirect3DDevice9* rawDev,
		IDirect3DTexture9* rawSubTex,
		bool& outHasVisibleCaptions)
	{
		outHasVisibleCaptions = s_CapturedAnyThisFrame.load(std::memory_order_acquire) &&
		                        s_CaptionsVisibleNow.load(std::memory_order_acquire);

		if (!outHasVisibleCaptions || !rawDev || !rawSubTex)
			return nullptr;

		std::lock_guard<std::mutex> lock(s_GpuMutex);
		if (s_Device != rawDev)
		{
			ReleaseGpuLocked();
			s_Device = rawDev;
		}

		if (!s_ResolvedTex)
		{
			if (FAILED(rawDev->CreateTexture(
				kTexWidth, kTexHeight, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &s_ResolvedTex, nullptr)) ||
				!s_ResolvedTex)
			{
				outHasVisibleCaptions = false;
				return nullptr;
			}
			if (FAILED(s_ResolvedTex->GetSurfaceLevel(0, &s_ResolvedSurf)) || !s_ResolvedSurf)
			{
				ReleaseGpuLocked();
				outHasVisibleCaptions = false;
				return nullptr;
			}
		}

		if (!s_AlphaShader)
		{
			if (FAILED(rawDev->CreatePixelShader(reinterpret_cast<const DWORD*>(kSubAlphaPs20), &s_AlphaShader)) || !s_AlphaShader)
			{
				ReleaseGpuLocked();
				outHasVisibleCaptions = false;
				return nullptr;
			}
		}

		if (!s_SavedStateBlock)
		{
			if (FAILED(rawDev->CreateStateBlock(D3DSBT_ALL, &s_SavedStateBlock)) || !s_SavedStateBlock)
			{
				outHasVisibleCaptions = false;
				return nullptr;
			}
		}
		s_SavedStateBlock->Capture();

		D3DVIEWPORT9 oldVp{};
		const bool haveOldVp = SUCCEEDED(rawDev->GetViewport(&oldVp));
		IDirect3DSurface9* oldRt = nullptr;
		rawDev->GetRenderTarget(0, &oldRt);
		IDirect3DSurface9* oldDs = nullptr;
		rawDev->GetDepthStencilSurface(&oldDs);

		bool drew = false;
		if (SUCCEEDED(rawDev->SetRenderTarget(0, s_ResolvedSurf)))
		{
			rawDev->SetDepthStencilSurface(nullptr);

			const D3DVIEWPORT9 vp{ 0, 0, static_cast<DWORD>(kTexWidth), static_cast<DWORD>(kTexHeight), 0.0f, 1.0f };
			rawDev->SetViewport(&vp);

			if (SUCCEEDED(rawDev->BeginScene()))
			{
				rawDev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(0, 0, 0, 0), 1.0f, 0);

				rawDev->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
				rawDev->SetRenderState(D3DRS_MULTISAMPLEMASK, 0xFFFFFFFFu);
				rawDev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
				rawDev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
				rawDev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
				rawDev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
				rawDev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
				rawDev->SetRenderState(D3DRS_FOGENABLE, FALSE);
				rawDev->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
				rawDev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
				rawDev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
				rawDev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
				rawDev->SetRenderState(D3DRS_COLORWRITEENABLE,
					D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);

				rawDev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
				rawDev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
				rawDev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
				rawDev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
				rawDev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, 0);

				rawDev->SetVertexShader(nullptr);
				rawDev->SetPixelShader(s_AlphaShader);
				rawDev->SetTexture(0, rawSubTex);
				rawDev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);

				const float w = static_cast<float>(kTexWidth);
				const float h = static_cast<float>(kTexHeight);
				const SubtitleQuadVertex quad[4] = {
					{ -0.5f,    -0.5f,     0.0f, 1.0f, 0.0f, 0.0f },
					{  w - 0.5f, -0.5f,    0.0f, 1.0f, 1.0f, 0.0f },
					{ -0.5f,     h - 0.5f, 0.0f, 1.0f, 0.0f, 1.0f },
					{  w - 0.5f, h - 0.5f, 0.0f, 1.0f, 1.0f, 1.0f },
				};
				drew = SUCCEEDED(rawDev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(SubtitleQuadVertex)));

				rawDev->EndScene();
			}

			rawDev->SetTexture(0, nullptr);
			rawDev->SetPixelShader(nullptr);
		}

		if (oldRt)
		{
			rawDev->SetRenderTarget(0, oldRt);
			oldRt->Release();
		}
		rawDev->SetDepthStencilSurface(oldDs);
		if (oldDs)
			oldDs->Release();

		s_SavedStateBlock->Apply();
		if (haveOldVp)
			rawDev->SetViewport(&oldVp);

		if (!drew)
		{
			outHasVisibleCaptions = false;
			return nullptr;
		}

		if (s_ResolvedSurf)
			s_ResolvedSurf->AddRef();
		return s_ResolvedSurf;
	}

	void SubtitlesOverlay::OnDeviceReset(IDirect3DDevice9* rawDev)
	{
		std::lock_guard<std::mutex> lock(s_GpuMutex);
		if (rawDev && s_Device && s_Device != rawDev)
			return;
		ReleaseGpuLocked();
	}

	void SubtitlesOverlay::Shutdown()
	{
		ResetMapState();
		OnDeviceReset(nullptr);
	}
}
