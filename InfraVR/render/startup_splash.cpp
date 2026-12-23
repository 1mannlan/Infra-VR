#include "startup_splash.h"

#include "../core/log.h"
#include "../vr/vr_session.h"
#include "openvr.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#pragma comment(lib, "windowscodecs.lib")

namespace
{
	using Microsoft::WRL::ComPtr;

	struct SplashVtx { float x, y, z, u, v; };
	constexpr DWORD kSplashFvf = D3DFVF_XYZ | D3DFVF_TEX1;

	float EaseOutCubic(float t)
	{
		const float inv = 1.0f - std::clamp(t, 0.0f, 1.0f);
		return 1.0f - inv * inv * inv;
	}

	bool DecodeImageWicBgra(IWICImagingFactory* factory, const std::filesystem::path& path,
		std::vector<uint8_t>& outBgra, uint32_t& outW, uint32_t& outH)
	{
		if (!factory || path.empty())
			return false;

		ComPtr<IWICBitmapDecoder> decoder;
		ComPtr<IWICBitmapFrameDecode> frame;
		ComPtr<IWICFormatConverter> conv;
		UINT w = 0, h = 0;
		if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) ||
			FAILED(decoder->GetFrame(0, &frame)) ||
			FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0 || w > 6144u || h > 6144u ||
			FAILED(factory->CreateFormatConverter(&conv)) ||
			FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
		{
			return false;
		}

		const UINT stride = w * 4u;
		outBgra.resize(static_cast<size_t>(stride) * static_cast<size_t>(h));
		if (FAILED(conv->CopyPixels(nullptr, stride, static_cast<UINT>(outBgra.size()), outBgra.data())))
		{
			outBgra.clear();
			return false;
		}
		outW = w;
		outH = h;
		return true;
	}

	IDirect3DTexture9* UploadBgraToGpuTexture(IDirect3DDevice9* dev, const uint8_t* bgra, uint32_t w, uint32_t h, bool wantMips)
	{
		if (!dev || !bgra || w == 0 || h == 0)
			return nullptr;

		IDirect3DTexture9* tex = nullptr;
		if (wantMips)
			dev->CreateTexture(w, h, 0, D3DUSAGE_AUTOGENMIPMAP, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &tex, nullptr);
		if (!tex && FAILED(dev->CreateTexture(w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &tex, nullptr)))
			return nullptr;

		IDirect3DSurface9* sysSurf = nullptr;
		bool ok = false;
		if (SUCCEEDED(dev->CreateOffscreenPlainSurface(w, h, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sysSurf, nullptr)) && sysSurf)
		{
			D3DLOCKED_RECT lr{};
			if (SUCCEEDED(sysSurf->LockRect(&lr, nullptr, 0)))
			{
				const size_t rowBytes = static_cast<size_t>(w) * 4u;
				if (lr.pBits && lr.Pitch >= static_cast<INT>(rowBytes))
				{
					auto* dst = static_cast<uint8_t*>(lr.pBits);
					for (uint32_t y = 0; y < h; ++y)
						std::memcpy(dst + static_cast<size_t>(y) * static_cast<size_t>(lr.Pitch), bgra + static_cast<size_t>(y) * rowBytes, rowBytes);
					ok = true;
				}
				sysSurf->UnlockRect();
			}
			if (ok)
			{
				IDirect3DSurface9* dstSurf = nullptr;
				ok = SUCCEEDED(tex->GetSurfaceLevel(0, &dstSurf)) && dstSurf &&
				     SUCCEEDED(dev->UpdateSurface(sysSurf, nullptr, dstSurf, nullptr));
				if (dstSurf)
					dstSurf->Release();
			}
			sysSurf->Release();
		}

		if (!ok) { tex->Release(); return nullptr; }
		if (wantMips) tex->GenerateMipSubLevels();
		return tex;
	}

	IDirect3DTexture9* CreateRadialFlashTexture(IDirect3DDevice9* dev)
	{
		constexpr uint32_t kW = 128, kH = 72;
		std::vector<uint8_t> buf(kW * kH * 4u);
		for (uint32_t y = 0; y < kH; ++y)
		{
			const float ny = ((static_cast<float>(y) + 0.5f) / kH - 0.5f) * 2.0f;
			for (uint32_t x = 0; x < kW; ++x)
			{
				const float nx = ((static_cast<float>(x) + 0.5f) / kW - 0.5f) * 2.0f;
				const float r = std::sqrt(nx * nx + ny * ny);
				float a = 0.0f;
				if (r < 0.95f) { const float c = std::cos((r / 0.95f) * 1.5707963f); a = c * c * c; }
				const size_t i = (static_cast<size_t>(y) * kW + x) * 4u;
				buf[i] = 238; buf[i + 1] = 250; buf[i + 2] = 255;
				buf[i + 3] = static_cast<uint8_t>(std::clamp(a * 255.0f, 0.0f, 255.0f));
			}
		}
		return UploadBgraToGpuTexture(dev, buf.data(), kW, kH, false);
	}

	void DrawSplashQuad(IDirect3DDevice9* dev, IDirect3DTexture9* tex, float alpha,
		const Vector& center, const Vector& rightHalf, const Vector& upHalf)
	{
		if (!tex || alpha <= 0.001f)
			return;
		const uint8_t aByte = static_cast<uint8_t>(std::clamp(alpha * 255.0f + 0.5f, 0.0f, 255.0f));
		dev->SetRenderState(D3DRS_TEXTUREFACTOR, D3DCOLOR_ARGB(aByte, 255, 255, 255));
		dev->SetTexture(0, tex);

		const Vector tl = center - rightHalf + upHalf;
		const Vector tr = center + rightHalf + upHalf;
		const Vector bl = center - rightHalf - upHalf;
		const Vector br = center + rightHalf - upHalf;
		const SplashVtx verts[4] = {
			{ tl.x, tl.y, tl.z, 0.0f, 0.0f }, { tr.x, tr.y, tr.z, 1.0f, 0.0f },
			{ bl.x, bl.y, bl.z, 0.0f, 1.0f }, { br.x, br.y, br.z, 1.0f, 1.0f },
		};
		dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, verts, sizeof(SplashVtx));
	}
}

namespace InfraRender
{
	void StartupSplashController::Init()
	{
		Destroy();

		static constexpr const wchar_t* kDir[6] = { L"ft", L"rt", L"bk", L"lf", L"up", L"dn" };
		std::filesystem::path filePaths[kSplashFileCount];
		std::error_code ec;

		m_HasStereoSky = true;
		for (int i = 0; i < 6; ++i)
		{
			const auto lPath = VRLog::ResolveGameRelativePathW(std::wstring(L"VR\\startup_sky_L_") + kDir[i] + L".jpg");
			const auto rPath = VRLog::ResolveGameRelativePathW(std::wstring(L"VR\\startup_sky_R_") + kDir[i] + L".jpg");
			if (std::filesystem::exists(lPath, ec) && !ec && std::filesystem::exists(rPath, ec) && !ec)
			{
				filePaths[i] = lPath;
				filePaths[6 + i] = rPath;
			}
			else
			{
				m_HasStereoSky = false;
				break;
			}
		}

		if (m_HasStereoSky)
		{
			m_HasAllSixSky = true;
		}
		else
		{
			for (int i = 0; i < 12; ++i) filePaths[i].clear();
			m_HasAllSixSky = true;
			for (int i = 0; i < 6; ++i)
			{
				const auto jpg = VRLog::ResolveGameRelativePathW(std::wstring(L"VR\\startup_sky_") + kDir[i] + L".jpg");
				const auto png = VRLog::ResolveGameRelativePathW(std::wstring(L"VR\\startup_sky_") + kDir[i] + L".png");
				if (std::filesystem::exists(jpg, ec) && !ec)      filePaths[i] = jpg;
				else if (std::filesystem::exists(png, ec) && !ec) filePaths[i] = png;
				else                                              m_HasAllSixSky = false;
			}
		}

		const auto infraLogo = VRLog::ResolveGameRelativePathW(L"VR\\startup_logo_infra.png");
		const auto vrLogo    = VRLog::ResolveGameRelativePathW(L"VR\\startup_logo_vr.png");
		if (std::filesystem::exists(infraLogo, ec) && !ec) filePaths[kSlotLogoInfra] = infraLogo;
		if (std::filesystem::exists(vrLogo, ec) && !ec)    filePaths[kSlotLogoVr] = vrLogo;
		if (!m_HasAllSixSky && filePaths[kSlotLogoInfra].empty())
			return;

		m_LoadStop.store(false, std::memory_order_release);
		m_LoadDone.store(false, std::memory_order_release);
		m_GpuReady = m_ClockStarted = m_Anchored = m_FadingOut = false;
		m_PlayedAmbience = m_PlayedGag = m_PlayedFocus = m_PlayedSnap = false;
		m_AudioPlayer.ResetStopFlag();

		std::vector<std::filesystem::path> pathsVec(filePaths, filePaths + kSplashFileCount);
		const std::filesystem::path vpkPath = VRLog::ResolveGameRelativePathW(L"infra\\pak01_dir.vpk");

		m_Active.store(true, std::memory_order_release);
		m_LoaderThread = std::thread([this, paths = std::move(pathsVec), vpkPath]() {
			const bool coInit = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
			DecodedImage imgs[kSplashFileCount];
			ComPtr<IWICImagingFactory> factory;
			if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) && factory)
			{
				for (int i = 0; i < kSplashFileCount && !m_LoadStop.load(std::memory_order_acquire); ++i)
					DecodeImageWicBgra(factory.Get(), paths[i], imgs[i].bgra, imgs[i].w, imgs[i].h);
			}
			factory.Reset();
			if (coInit)
				CoUninitialize();

			std::vector<uint8_t> amb, gag, foc, snp;
			if (!m_LoadStop.load(std::memory_order_acquire))
			{
				std::vector<VpkWavParser::VpkFileRequest> reqs = {
					{ "wav", "sound/ambient/ambience",      "ambience_002",                                    &amb, false },
					{ "wav", "sound/voice/player/monologue", "im_pretty_sure_thats_not_meant_to_be_like_that_1", &gag, false },
					{ "wav", "sound/items/camera",          "focus",                                           &foc, false },
					{ "wav", "sound/items/camera",          "snap",                                            &snp, false },
				};
				VpkWavParser::ReadFilesFromVpk(vpkPath, reqs);
			}

			std::lock_guard<std::mutex> lock(m_Mutex);
			if (!m_LoadStop.load(std::memory_order_acquire))
			{
				for (int i = 0; i < kSplashFileCount; ++i)
					m_DecodedImages[i] = std::move(imgs[i]);
				m_AmbienceWav = std::move(amb);
				m_GagWav      = std::move(gag);
				m_FocusWav    = std::move(foc);
				m_SnapWav     = std::move(snp);
				m_LoadDone.store(true, std::memory_order_release);
			}
		});
	}

	void StartupSplashController::ReleaseGpuResourcesLocked()
	{
		for (auto*& t : m_GpuTex)
			if (t) { t->Release(); t = nullptr; }
		if (m_StateBlock) { m_StateBlock->Release(); m_StateBlock = nullptr; }
		m_Device = nullptr;
		m_GpuReady = false;
	}

	void StartupSplashController::Destroy()
	{
		m_Active.store(false, std::memory_order_release);
		m_LoadStop.store(true, std::memory_order_release);
		m_AudioPlayer.StopAndJoinAll();

		std::thread loaderToJoin;
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			loaderToJoin = std::move(m_LoaderThread);
		}
		if (loaderToJoin.joinable())
			loaderToJoin.join();

		std::lock_guard<std::mutex> lock(m_Mutex);
		for (auto& img : m_DecodedImages)
			std::vector<uint8_t>().swap(img.bgra);
		std::vector<uint8_t>().swap(m_AmbienceWav);
		std::vector<uint8_t>().swap(m_FocusWav);
		std::vector<uint8_t>().swap(m_SnapWav);
		std::vector<uint8_t>().swap(m_GagWav);
		ReleaseGpuResourcesLocked();
	}

	void StartupSplashController::RenderDirect(
		IDirect3DDevice9* dev, VR* vr, IDirect3DSurface9* leftEyeSurf, IDirect3DSurface9* rightEyeSurf,
		uint32_t renderWidth, uint32_t renderHeight)
	{
		if (!m_Active.load(std::memory_order_acquire) || !dev || !vr || !leftEyeSurf || !rightEyeSurf || renderWidth == 0 || renderHeight == 0)
			return;

		bool finished = false;
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			if (!m_Active.load(std::memory_order_acquire))
				return;

			if (m_Device && m_Device != dev)
				ReleaseGpuResourcesLocked();
			m_Device = dev;

			if (!m_GpuReady && m_LoadDone.load(std::memory_order_acquire))
			{
				for (int i = 0; i < kSplashFileCount; ++i)
				{
					if (!m_DecodedImages[i].bgra.empty())
					{
						m_GpuTex[i] = UploadBgraToGpuTexture(dev, m_DecodedImages[i].bgra.data(), m_DecodedImages[i].w, m_DecodedImages[i].h, i < 12);
						std::vector<uint8_t>().swap(m_DecodedImages[i].bgra);
					}
				}
				m_GpuTex[kSlotFlash] = CreateRadialFlashTexture(dev);
				m_GpuReady = true;
			}

			// Save and restore D3D9 render targets, viewport, and state block via RAII
			struct RestoreGuard
			{
				IDirect3DDevice9* dev = nullptr;
				IDirect3DSurface9* oldRT = nullptr;
				IDirect3DSurface9* oldDS = nullptr;
				D3DVIEWPORT9 oldVp{};
				bool hasVp = false, begun = false;
				IDirect3DStateBlock9* sb = nullptr;
				explicit RestoreGuard(IDirect3DDevice9* d) : dev(d)
				{
					hasVp = SUCCEEDED(dev->GetViewport(&oldVp));
					dev->GetRenderTarget(0, &oldRT);
					dev->GetDepthStencilSurface(&oldDS);
				}
				~RestoreGuard()
				{
					if (begun) dev->EndScene();
					if (oldRT) { dev->SetRenderTarget(0, oldRT); oldRT->Release(); }
					dev->SetDepthStencilSurface(oldDS);
					if (oldDS) oldDS->Release();
					if (sb) sb->Apply();
					if (hasVp) dev->SetViewport(&oldVp);
				}
			} guard(dev);

			const D3DVIEWPORT9 fullVp = { 0, 0, renderWidth, renderHeight, 0.0f, 1.0f };
			IDirect3DSurface9* eyes[2] = { leftEyeSurf, rightEyeSurf };
			const bool dashVisible = vr::VROverlay() && vr::VROverlay()->IsDashboardVisible();

			if (!m_GpuReady || (!m_ClockStarted && dashVisible))
			{
				DWORD prevScissor = FALSE;
				const bool hasScissor = SUCCEEDED(dev->GetRenderState(D3DRS_SCISSORTESTENABLE, &prevScissor));
				dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
				for (IDirect3DSurface9* eye : eyes)
				{
					dev->SetRenderTarget(0, eye);
					dev->SetDepthStencilSurface(nullptr);
					dev->SetViewport(&fullVp);
					dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(255, 0, 0, 0), 1.0f, 0);
				}
				if (hasScissor) dev->SetRenderState(D3DRS_SCISSORTESTENABLE, prevScissor);
				return;
			}

			const auto now = Clock::now();
			vr::HmdMatrix34_t hmdMat{};
			const bool poseValid = vr->PeekPendingFramePose(hmdMat);
			if (!poseValid) hmdMat.m[0][0] = hmdMat.m[1][1] = hmdMat.m[2][2] = 1.0f;

			if (!m_ClockStarted) { m_ClockStarted = true; m_StartTime = now; }
			if (!m_Anchored && poseValid)
			{
				const float yaw = std::atan2(hmdMat.m[0][2], hmdMat.m[2][2]);
				if (std::isfinite(yaw)) { m_AnchorYaw = yaw; m_Anchored = true; }
			}

			const float elapsed = std::chrono::duration<float>(now - m_StartTime).count();
			constexpr float kFadeOutStart = 7.40f, kFadeOutDur = 2.20f;

			if (!m_FadingOut)
			{
				if (!m_PlayedAmbience)                   { m_PlayedAmbience = true; m_AudioPlayer.PlayAsync(m_AmbienceWav, 0.28f, kFadeOutStart + kFadeOutDur + 0.1f, 0.8f, kFadeOutDur); }
				if (!m_PlayedGag && elapsed >= 1.40f)    { m_PlayedGag = true;      m_AudioPlayer.PlayAsync(m_GagWav, 1.0f); }
				if (!m_PlayedFocus && elapsed >= 4.55f)  { m_PlayedFocus = true;    m_AudioPlayer.PlayAsync(m_FocusWav, 0.90f); }
				if (!m_PlayedSnap && elapsed >= 5.15f)   { m_PlayedSnap = true;     m_AudioPlayer.PlayAsync(m_SnapWav, 0.95f); }
				if (elapsed >= kFadeOutStart)            { m_FadingOut = true;      m_FadeStartTime = now; }
			}

			float masterFade = 1.0f;
			if (m_FadingOut)
			{
				const float fadeElapsed = std::chrono::duration<float>(now - m_FadeStartTime).count();
				const float u = std::clamp(fadeElapsed / kFadeOutDur, 0.0f, 1.0f);
				masterFade = 1.0f - u * u * (3.0f - 2.0f * u);
				if (fadeElapsed >= kFadeOutDur) finished = true;
			}

			if (!finished)
			{
				if (!m_StateBlock) dev->CreateStateBlock(D3DSBT_ALL, &m_StateBlock);
				if (!m_StateBlock) return;
				m_StateBlock->Capture();
				guard.sb = m_StateBlock;

				const float zn = 0.05f, zf = 100.0f;
				D3DMATRIX matProj{}, matIdent{};
				matProj._11 = 1.0f / std::max(vr->m_TanHalfFovX, 0.1f);
				matProj._22 = 1.0f / std::max(vr->m_TanHalfFovY, 0.1f);
				matProj._33 = -zf / (zf - zn); matProj._34 = -1.0f; matProj._43 = -(zn * zf) / (zf - zn);
				matIdent._11 = matIdent._22 = matIdent._33 = matIdent._44 = 1.0f;

				const float cY = std::cos(m_AnchorYaw), sY = std::sin(m_AnchorYaw);
				const Vector vRight{ cY, 0.0f, -sY }, vUp{ 0.0f, 1.0f, 0.0f }, vFwd{ -sY, 0.0f, -cY };
				D3DMATRIX matViewSky{};
				for (int r = 0; r < 3; ++r)
					for (int c = 0; c < 3; ++c)
						matViewSky.m[r][c] = hmdMat.m[r][c];
				matViewSky._44 = 1.0f;

				Vector eyeLocal[2] = { { -0.032f, 0.0f, 0.0f }, { 0.032f, 0.0f, 0.0f } };
				if (vr->m_System)
				{
					for (int e = 0; e < 2; ++e)
					{
						const auto em = vr->m_System->GetEyeToHeadTransform(e == 0 ? vr::Eye_Left : vr::Eye_Right);
						eyeLocal[e] = { em.m[0][3], em.m[1][3], em.m[2][3] };
					}
				}

				const float envAlpha   = EaseOutCubic(elapsed / 0.90f) * masterFade;
				const float dtFlash    = elapsed - 5.15f;
				const float flashAlpha = (dtFlash >= 0.0f && dtFlash < 0.45f) ? (0.62f * std::exp(-dtFlash * 10.0f) * masterFade) : 0.0f;
				const float infraIn    = EaseOutCubic((elapsed - 4.55f) / 0.35f);
				const float infraAlpha = infraIn * masterFade;
				const float vrAlpha    = EaseOutCubic((elapsed - 5.15f) / 0.22f) * masterFade;
				const float floatZ     = (elapsed > 5.35f) ? (0.022f * std::sin((elapsed - 5.35f) * 2.1f)) : 0.0f;
				const float floatY     = (elapsed > 5.35f) ? (0.007f * std::sin((elapsed - 5.35f) * 1.4f)) : 0.0f;
				const Vector logoCenter  = vFwd * (2.00f + floatZ) + Vector{ 0.0f, 0.02f + floatY, 0.0f };
				const Vector flashCenter = vFwd * 2.25f;

				struct CubeFace { Vector fwd, right, up; };
				const CubeFace faces[6] = {
					{ vFwd, vRight, vUp }, { vRight, vFwd * -1.0f, vUp }, { vFwd * -1.0f, vRight * -1.0f, vUp },
					{ vRight * -1.0f, vFwd, vUp }, { vUp, vRight, vFwd * -1.0f }, { vUp * -1.0f, vRight, vFwd },
				};

				dev->SetVertexShader(nullptr); dev->SetPixelShader(nullptr); dev->SetFVF(kSplashFvf);
				dev->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
				dev->SetRenderState(D3DRS_MULTISAMPLEMASK, 0xFFFFFFFFu);
				dev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
				dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
				dev->SetRenderState(D3DRS_LIGHTING, FALSE);
				dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
				dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
				dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
				dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
				dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
				dev->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
				dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0x0F);
				dev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
				dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
				dev->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
				dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
				dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
				dev->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
				dev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
				dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
				dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
				dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
				dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_ANISOTROPIC);
				dev->SetSamplerState(0, D3DSAMP_MAXANISOTROPY, 16);
				const float lodBias = -0.85f;
				DWORD lodBiasBits = 0; std::memcpy(&lodBiasBits, &lodBias, 4u);
				dev->SetSamplerState(0, D3DSAMP_MIPMAPLODBIAS, lodBiasBits);
				dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
				dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
				dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
				dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
				dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_TFACTOR);
				dev->SetTextureStageState(0, D3DTSS_RESULTARG, D3DTA_CURRENT);
				dev->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
				dev->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
				dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
				dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
				dev->SetTransform(D3DTS_WORLD, &matIdent);
				dev->SetTransform(D3DTS_PROJECTION, &matProj);

				guard.begun = SUCCEEDED(dev->BeginScene());
				if (guard.begun)
				{
					const float lookDot = -(hmdMat.m[0][2] * vFwd.x + hmdMat.m[1][2] * vFwd.y + hmdMat.m[2][2] * vFwd.z);
					const float primaryMix = std::clamp((lookDot + 0.25f) * 2.0f, 0.0f, 1.0f);

					for (int e = 0; e < 2; ++e)
					{
						dev->SetRenderTarget(0, eyes[e]);
						dev->SetDepthStencilSurface(nullptr);
						dev->SetViewport(&fullVp);
						if (!m_FadingOut)
							dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(255, 0, 0, 0), 1.0f, 0);

						if (m_HasAllSixSky && envAlpha > 0.001f)
						{
							dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
							dev->SetTransform(D3DTS_VIEW, &matViewSky);
							const int pri = m_HasStereoSky ? (e * 6) : 0;
							const int flp = m_HasStereoSky ? ((1 - e) * 6) : 0;
							for (int f = 0; f < 6; ++f)
							{
								constexpr float S = 10.0f;
								if (!m_HasStereoSky || primaryMix >= 0.999f)
									DrawSplashQuad(dev, m_GpuTex[pri + f], envAlpha, faces[f].fwd * S, faces[f].right * S, faces[f].up * S);
								else if (primaryMix <= 0.001f)
									DrawSplashQuad(dev, m_GpuTex[flp + f], envAlpha, faces[f].fwd * S, faces[f].right * S, faces[f].up * S);
								else
								{
									DrawSplashQuad(dev, m_GpuTex[flp + f], envAlpha, faces[f].fwd * S, faces[f].right * S, faces[f].up * S);
									DrawSplashQuad(dev, m_GpuTex[pri + f], envAlpha * primaryMix, faces[f].fwd * S, faces[f].right * S, faces[f].up * S);
								}
							}
						}

						D3DMATRIX matViewStereo = matViewSky;
						matViewStereo._41 = -eyeLocal[e].x; matViewStereo._42 = -eyeLocal[e].y; matViewStereo._43 = -eyeLocal[e].z;
						dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
						dev->SetTransform(D3DTS_VIEW, &matViewStereo);

						if (flashAlpha > 0.002f)
							DrawSplashQuad(dev, m_GpuTex[kSlotFlash], flashAlpha, flashCenter, vRight * 1.50f, vUp * (1.50f * 9.0f / 16.0f));
						if (infraAlpha > 0.001f)
						{
							const float hw = 0.5f * (1.36f + 0.08f * infraIn);
							DrawSplashQuad(dev, m_GpuTex[kSlotLogoInfra], infraAlpha, logoCenter, vRight * hw, vUp * (hw * 0.25f));
						}
						if (vrAlpha > 0.001f)
							DrawSplashQuad(dev, m_GpuTex[kSlotLogoVr], vrAlpha, logoCenter, vRight * 0.72f, vUp * 0.18f);
					}
				}
			}
		}

		if (finished)
			Destroy();
	}
}
