#include "controller_ghost_renderer.h"

#include "../core/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace InfraRender
{
	namespace
	{
		// Exact bit-for-bit match with vr::RenderModel_Vertex_t (pos[3], normal[3], uv[2]).
		static_assert(sizeof(vr::RenderModel_Vertex_t) == 32u, "Unexpected RenderModel_Vertex_t layout");
		constexpr DWORD kControllerFvf = D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX1;

		D3DMATRIX OpenVrToD3DWorld(const vr::HmdMatrix34_t& m) noexcept
		{
			// OpenVR HmdMatrix34_t uses column vectors (p_world = R * p_local + t);
			// D3D9 uses row vectors (p_world = p_local * matWorld), so transpose R and place t in row 3.
			D3DMATRIX out{};
			out.m[0][0] = m.m[0][0]; out.m[0][1] = m.m[1][0]; out.m[0][2] = m.m[2][0]; out.m[0][3] = 0.0f;
			out.m[1][0] = m.m[0][1]; out.m[1][1] = m.m[1][1]; out.m[1][2] = m.m[2][1]; out.m[1][3] = 0.0f;
			out.m[2][0] = m.m[0][2]; out.m[2][1] = m.m[1][2]; out.m[2][2] = m.m[2][2]; out.m[2][3] = 0.0f;
			out.m[3][0] = m.m[0][3]; out.m[3][1] = m.m[1][3]; out.m[3][2] = m.m[2][3]; out.m[3][3] = 1.0f;
			return out;
		}

		D3DMATRIX BuildEyeViewMatrix(const vr::HmdMatrix34_t& hmd, float eyeLocalX, float eyeLocalY, float eyeLocalZ) noexcept
		{
			// Inverse of orthonormal HMD pose in D3D9 row-vector form:
			// p_eye = R_hmd^T * (p_world - t_hmd) - eyeLocal.
			const float tx = hmd.m[0][3];
			const float ty = hmd.m[1][3];
			const float tz = hmd.m[2][3];

			D3DMATRIX view{};
			for (int r = 0; r < 3; ++r)
			{
				for (int c = 0; c < 3; ++c)
					view.m[r][c] = hmd.m[r][c];
			}
			view.m[3][0] = -(tx * hmd.m[0][0] + ty * hmd.m[1][0] + tz * hmd.m[2][0]) - eyeLocalX;
			view.m[3][1] = -(tx * hmd.m[0][1] + ty * hmd.m[1][1] + tz * hmd.m[2][1]) - eyeLocalY;
			view.m[3][2] = -(tx * hmd.m[0][2] + ty * hmd.m[1][2] + tz * hmd.m[2][2]) - eyeLocalZ;
			view.m[3][3] = 1.0f;
			return view;
		}

		IDirect3DTexture9* UploadOpenVrTextureLifted(IDirect3DDevice9* dev, const vr::RenderModel_TextureMap_t& texMap)
		{
			if (!dev || !texMap.rubTextureMapData || texMap.unWidth == 0 || texMap.unHeight == 0)
				return nullptr;

			const uint32_t w = static_cast<uint32_t>(texMap.unWidth);
			const uint32_t h = static_cast<uint32_t>(texMap.unHeight);

			IDirect3DTexture9* tex = nullptr;
			if (FAILED(dev->CreateTexture(w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &tex, nullptr)) || !tex)
				return nullptr;

			IDirect3DSurface9* sysSurf = nullptr;
			bool ok = false;
			if (SUCCEEDED(dev->CreateOffscreenPlainSurface(w, h, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sysSurf, nullptr)) && sysSurf)
			{
				D3DLOCKED_RECT lr{};
				if (SUCCEEDED(sysSurf->LockRect(&lr, nullptr, 0)))
				{
					if (lr.pBits && lr.Pitch >= static_cast<INT>(w * 4u))
					{
						// Convert OpenVR RGBA8 -> D3D9 BGRA8 with a gentle brightness floor
						// so matte-black controllers (Index, Pimax, Quest, Vive) stay clearly readable in dark rooms.
						auto liftChannel = [](uint8_t c) noexcept -> uint8_t {
							return static_cast<uint8_t>(48u + (static_cast<uint32_t>(c) * 207u) / 255u);
						};
						const uint8_t* src = texMap.rubTextureMapData;
						auto* dstBase = static_cast<uint8_t*>(lr.pBits);
						for (uint32_t y = 0; y < h; ++y)
						{
							uint8_t* dstRow = dstBase + static_cast<size_t>(y) * static_cast<size_t>(lr.Pitch);
							const uint8_t* srcRow = src + static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
							for (uint32_t x = 0; x < w; ++x)
							{
								const size_t s = static_cast<size_t>(x) * 4u;
								dstRow[s + 0u] = liftChannel(srcRow[s + 2u]); // B
								dstRow[s + 1u] = liftChannel(srcRow[s + 1u]); // G
								dstRow[s + 2u] = liftChannel(srcRow[s + 0u]); // R
								dstRow[s + 3u] = 255u;                         // A (ghost opacity controlled via TFACTOR)
							}
						}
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

			if (!ok)
			{
				tex->Release();
				return nullptr;
			}
			return tex;
		}
	}

	ControllerGhostRenderer::~ControllerGhostRenderer()
	{
		Shutdown();
	}

	void ControllerGhostRenderer::SyncControllerModelNames(
		vr::IVRSystem* system,
		vr::TrackedDeviceIndex_t leftIdx,
		vr::TrackedDeviceIndex_t rightIdx)
	{
		if (!system)
			return;

		const vr::TrackedDeviceIndex_t idxs[2] = { leftIdx, rightIdx };
		for (int i = 0; i < 2; ++i)
		{
			const vr::TrackedDeviceIndex_t devIdx = idxs[i];
			bool needQuery = false;
			{
				std::lock_guard<std::mutex> lock(m_NamesMutex);
				if (m_CachedDevIdx[i] != devIdx)
				{
					m_CachedDevIdx[i] = devIdx;
					m_CachedModelNames[i].clear();
					if (devIdx < vr::k_unMaxTrackedDeviceCount)
						needQuery = true;
				}
				else if (devIdx < vr::k_unMaxTrackedDeviceCount && m_CachedModelNames[i].empty())
				{
					needQuery = true;
				}
			}

			if (needQuery)
			{
				char buf[256]{};
				vr::ETrackedPropertyError err = vr::TrackedProp_Success;
				const uint32_t len = system->GetStringTrackedDeviceProperty(
					devIdx, vr::Prop_RenderModelName_String, buf, sizeof(buf), &err);
				if (err == vr::TrackedProp_Success && len > 1u && buf[0] != '\0')
				{
					std::lock_guard<std::mutex> lock(m_NamesMutex);
					if (m_CachedDevIdx[i] == devIdx)
						m_CachedModelNames[i] = buf;
				}
			}
		}
	}

	void ControllerGhostRenderer::ReleaseSlotGpuLocked(ControllerSlot& slot)
	{
		if (slot.vb) { slot.vb->Release(); slot.vb = nullptr; }
		if (slot.ib) { slot.ib->Release(); slot.ib = nullptr; }
		if (slot.tex) { slot.tex->Release(); slot.tex = nullptr; }
		slot.loadedName.clear();
		slot.failed = false;
		slot.texLoaded = false;
		slot.texFailed = false;
		slot.diffuseTexId = vr::INVALID_TEXTURE_ID;
		slot.vertexCount = 0u;
		slot.primitiveCount = 0u;
	}

	void ControllerGhostRenderer::ReleaseGpuResourcesLocked()
	{
		for (ControllerSlot& s : m_Slots)
			ReleaseSlotGpuLocked(s);
		if (m_StateBlock) { m_StateBlock->Release(); m_StateBlock = nullptr; }
		if (m_DepthSurf)  { m_DepthSurf->Release();  m_DepthSurf = nullptr; }
		m_DepthW = 0u;
		m_DepthH = 0u;
		m_Device = nullptr;
	}

	void ControllerGhostRenderer::ReleaseGpuResources()
	{
		std::lock_guard<std::mutex> lock(m_GpuMutex);
		ReleaseGpuResourcesLocked();
	}

	void ControllerGhostRenderer::Shutdown()
	{
		{
			std::lock_guard<std::mutex> lock(m_GpuMutex);
			ReleaseGpuResourcesLocked();
			for (int i = 0; i < 2; ++i)
				m_Slots[i].requestedName.clear();
		}
		{
			std::lock_guard<std::mutex> lock(m_NamesMutex);
			for (int i = 0; i < 2; ++i)
			{
				m_CachedDevIdx[i] = vr::k_unTrackedDeviceIndexInvalid;
				m_CachedModelNames[i].clear();
			}
		}
	}

	bool ControllerGhostRenderer::EnsureSlotGpuReadyLocked(
		IDirect3DDevice9* dev, ControllerSlot& slot, const std::string& modelName)
	{
		if (modelName.empty())
			return false;

		if (slot.requestedName != modelName)
		{
			ReleaseSlotGpuLocked(slot);
			slot.requestedName = modelName;
		}

		if (slot.failed)
			return false;

		vr::IVRRenderModels* rm = vr::VRRenderModels();
		if (!rm)
			return false;

		// 1. Load 3D controller mesh asynchronously from SteamVR
		if (!slot.vb || !slot.ib)
		{
			vr::RenderModel_t* pModel = nullptr;
			const vr::EVRRenderModelError err = rm->LoadRenderModel_Async(modelName.c_str(), &pModel);
			if (err == vr::VRRenderModelError_Loading)
				return false;
			if (err != vr::VRRenderModelError_None || !pModel ||
			    !pModel->rVertexData || !pModel->rIndexData ||
			    pModel->unVertexCount == 0u || pModel->unVertexCount > 65536u ||
			    pModel->unTriangleCount == 0u || pModel->unTriangleCount > 1000000u)
			{
				if (pModel)
					rm->FreeRenderModel(pModel);
				slot.failed = true;
				VRLog::Warn("ControllerGhostRenderer: failed to load SteamVR render model '%s' (err %d).",
					modelName.c_str(), static_cast<int>(err));
				return false;
			}

			const UINT vbBytes = static_cast<UINT>(pModel->unVertexCount * sizeof(vr::RenderModel_Vertex_t));
			const UINT ibBytes = static_cast<UINT>(pModel->unTriangleCount * 3u * sizeof(uint16_t));
			IDirect3DVertexBuffer9* vb = nullptr;
			IDirect3DIndexBuffer9*  ib = nullptr;
			bool ok = SUCCEEDED(dev->CreateVertexBuffer(vbBytes, D3DUSAGE_WRITEONLY, kControllerFvf, D3DPOOL_DEFAULT, &vb, nullptr)) && vb &&
			          SUCCEEDED(dev->CreateIndexBuffer(ibBytes, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ib, nullptr)) && ib;
			if (ok)
			{
				void* vPtr = nullptr;
				if (SUCCEEDED(vb->Lock(0, vbBytes, &vPtr, 0)) && vPtr)
				{
					std::memcpy(vPtr, pModel->rVertexData, vbBytes);
					vb->Unlock();
				}
				else
				{
					ok = false;
				}
			}
			if (ok)
			{
				void* iPtr = nullptr;
				if (SUCCEEDED(ib->Lock(0, ibBytes, &iPtr, 0)) && iPtr)
				{
					std::memcpy(iPtr, pModel->rIndexData, ibBytes);
					ib->Unlock();
				}
				else
				{
					ok = false;
				}
			}

			const uint32_t vCount = pModel->unVertexCount;
			const uint32_t tCount = pModel->unTriangleCount;
			const vr::TextureID_t texId = pModel->diffuseTextureId;
			rm->FreeRenderModel(pModel);

			if (!ok)
			{
				if (vb) vb->Release();
				if (ib) ib->Release();
				slot.failed = true;
				return false;
			}

			slot.vb = vb;
			slot.ib = ib;
			slot.vertexCount = vCount;
			slot.primitiveCount = tCount;
			slot.diffuseTexId = texId;
			slot.loadedName = modelName;
			slot.texLoaded = (texId == vr::INVALID_TEXTURE_ID);
			slot.texFailed = false;
			VRLog::Info("ControllerGhostRenderer: loaded SteamVR render model '%s' (%u verts, %u tris).",
				modelName.c_str(), vCount, tCount);
		}

		// 2. Load diffuse texture asynchronously (mesh can already draw shaded even while texture streams in)
		if (!slot.texLoaded && !slot.texFailed && slot.diffuseTexId != vr::INVALID_TEXTURE_ID)
		{
			vr::RenderModel_TextureMap_t* pTex = nullptr;
			const vr::EVRRenderModelError tErr = rm->LoadTexture_Async(slot.diffuseTexId, &pTex);
			if (tErr == vr::VRRenderModelError_None && pTex)
			{
				slot.tex = UploadOpenVrTextureLifted(dev, *pTex);
				rm->FreeTexture(pTex);
				slot.texLoaded = (slot.tex != nullptr);
				slot.texFailed = !slot.texLoaded;
			}
			else if (tErr != vr::VRRenderModelError_Loading)
			{
				if (pTex)
					rm->FreeTexture(pTex);
				slot.texFailed = true;
			}
		}

		return (slot.vb != nullptr && slot.ib != nullptr && slot.primitiveCount > 0u);
	}

	void ControllerGhostRenderer::RenderDirect(
		IDirect3DDevice9* dev,
		IDirect3DSurface9* leftEyeSurf,
		IDirect3DSurface9* rightEyeSurf,
		uint32_t renderWidth,
		uint32_t renderHeight,
		const FrameParams& params)
	{
		if (!dev || !leftEyeSurf || !rightEyeSurf || renderWidth == 0u || renderHeight == 0u || !params.hmdPoseValid)
			return;
		if (!params.ctrlValid[0] && !params.ctrlValid[1])
			return;

		std::string modelNames[2];
		{
			std::lock_guard<std::mutex> nameLock(m_NamesMutex);
			modelNames[0] = m_CachedModelNames[0];
			modelNames[1] = m_CachedModelNames[1];
		}

		std::lock_guard<std::mutex> lock(m_GpuMutex);

		if (m_Device && m_Device != dev)
			ReleaseGpuResourcesLocked();
		m_Device = dev;

		bool slotReady[2]{ false, false };
		for (int i = 0; i < 2; ++i)
		{
			if (params.ctrlValid[i] && !modelNames[i].empty())
				slotReady[i] = EnsureSlotGpuReadyLocked(dev, m_Slots[i], modelNames[i]);
		}
		if (!slotReady[0] && !slotReady[1])
			return;

		// Ensure matching depth surface for self-occlusion pre-pass (Proxy substitutes MSAA DS automatically if AA > 1x).
		if (!m_DepthSurf || m_DepthW != renderWidth || m_DepthH != renderHeight)
		{
			if (m_DepthSurf) { m_DepthSurf->Release(); m_DepthSurf = nullptr; }
			if (SUCCEEDED(dev->CreateDepthStencilSurface(
				    renderWidth, renderHeight, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, TRUE, &m_DepthSurf, nullptr)) && m_DepthSurf)
			{
				m_DepthW = renderWidth;
				m_DepthH = renderHeight;
			}
			else
			{
				m_DepthW = 0u;
				m_DepthH = 0u;
			}
		}

		if (!m_StateBlock)
			dev->CreateStateBlock(D3DSBT_ALL, &m_StateBlock);
		if (!m_StateBlock)
			return;

		// RAII save/restore of RTs, DepthStencil, Viewport, and full D3D9 StateBlock.
		struct RestoreGuard
		{
			IDirect3DDevice9*     dev = nullptr;
			IDirect3DSurface9*    oldRts[4]{};
			IDirect3DSurface9*    oldDs = nullptr;
			D3DVIEWPORT9          oldVp{};
			bool                  hasVp = false;
			bool                  begun = false;
			IDirect3DStateBlock9* sb = nullptr;

			explicit RestoreGuard(IDirect3DDevice9* d) : dev(d)
			{
				hasVp = SUCCEEDED(dev->GetViewport(&oldVp));
				for (DWORD i = 0; i < 4u; ++i)
					dev->GetRenderTarget(i, &oldRts[i]);
				dev->GetDepthStencilSurface(&oldDs);
			}

			~RestoreGuard()
			{
				if (begun)
					dev->EndScene();
				if (oldRts[0])
					dev->SetRenderTarget(0, oldRts[0]);
				for (DWORD i = 1; i < 4u; ++i)
				{
					if (oldRts[i])
						dev->SetRenderTarget(i, oldRts[i]);
				}
				dev->SetDepthStencilSurface(oldDs);
				if (sb)
					sb->Apply();
				if (hasVp)
					dev->SetViewport(&oldVp);
				for (DWORD i = 0; i < 4u; ++i)
				{
					if (oldRts[i])
						oldRts[i]->Release();
				}
				if (oldDs)
					oldDs->Release();
			}
		} guard(dev);

		m_StateBlock->Capture();
		guard.sb = m_StateBlock;

		for (DWORD i = 1; i < 4u; ++i)
		{
			if (guard.oldRts[i])
				dev->SetRenderTarget(i, nullptr);
		}

		// Right-handed projection matching Source Engine's symmetric VR eye projection (meters).
		constexpr float zn = 0.02f;
		constexpr float zf = 20.0f;
		D3DMATRIX matProj{};
		matProj._11 = 1.0f / std::max(params.tanHalfFovX, 0.1f);
		matProj._22 = 1.0f / std::max(params.tanHalfFovY, 0.1f);
		matProj._33 = -zf / (zf - zn);
		matProj._34 = -1.0f;
		matProj._43 = -(zn * zf) / (zf - zn);

		// Head-relative directional key light (upper-left behind HMD -> illuminates held controllers clearly).
		const vr::HmdMatrix34_t& hm = params.hmdPose;
		float lx = (-hm.m[0][2]) * 0.65f + (-hm.m[0][1]) * 0.60f + (hm.m[0][0]) * 0.40f;
		float ly = (-hm.m[1][2]) * 0.65f + (-hm.m[1][1]) * 0.60f + (hm.m[1][0]) * 0.40f;
		float lz = (-hm.m[2][2]) * 0.65f + (-hm.m[2][1]) * 0.60f + (hm.m[2][0]) * 0.40f;
		const float lLen = std::sqrt(lx * lx + ly * ly + lz * lz);
		if (lLen > 1e-4f) { lx /= lLen; ly /= lLen; lz /= lLen; }
		else { lx = 0.0f; ly = -0.7f; lz = -0.7f; }

		D3DLIGHT9 keyLight{};
		keyLight.Type = D3DLIGHT_DIRECTIONAL;
		keyLight.Diffuse  = { 0.92f, 0.98f, 1.00f, 1.0f };
		keyLight.Ambient  = { 0.25f, 0.30f, 0.36f, 1.0f };
		keyLight.Direction = { lx, ly, lz };

		D3DMATERIAL9 ghostMat{};
		ghostMat.Diffuse  = { 0.80f, 0.94f, 1.00f, 1.0f };
		ghostMat.Ambient  = { 0.68f, 0.82f, 0.96f, 1.0f };
		ghostMat.Emissive = { 0.12f, 0.24f, 0.32f, 1.0f };

		dev->SetVertexShader(nullptr);
		dev->SetPixelShader(nullptr);
		dev->SetFVF(kControllerFvf);
		dev->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
		dev->SetRenderState(D3DRS_MULTISAMPLEANTIALIAS, TRUE);
		dev->SetRenderState(D3DRS_MULTISAMPLEMASK, 0xFFFFFFFFu);
		dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_CW); // Keep OpenVR right-handed CCW front faces
		dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
		dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
		dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
		dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
		dev->SetRenderState(D3DRS_CLIPPLANEENABLE, 0u);
		dev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
		dev->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
		dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
		dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
		dev->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
		dev->SetRenderState(D3DRS_SPECULARENABLE, FALSE);
		dev->SetRenderState(D3DRS_NORMALIZENORMALS, TRUE);
		dev->SetRenderState(D3DRS_AMBIENT, D3DCOLOR_XRGB(115, 145, 175));
		dev->SetRenderState(D3DRS_TEXTUREFACTOR, D3DCOLOR_ARGB(122, 255, 255, 255)); // ~48% ghost opacity
		dev->SetLight(0, &keyLight);
		dev->LightEnable(0, TRUE);
		for (DWORD li = 1; li < 4u; ++li)
			dev->LightEnable(li, FALSE);
		dev->SetMaterial(&ghostMat);

		dev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
		dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
		dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
		dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
		dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
		dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
		dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
		dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TFACTOR);
		dev->SetTextureStageState(0, D3DTSS_RESULTARG, D3DTA_CURRENT);
		dev->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
		dev->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
		dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
		dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
		dev->SetTransform(D3DTS_PROJECTION, &matProj);

		D3DMATRIX ctrlWorld[2]{};
		for (int i = 0; i < 2; ++i)
		{
			if (slotReady[i])
				ctrlWorld[i] = OpenVrToD3DWorld(params.ctrlPose[i]);
		}

		const float halfIpd = 0.5f * params.eyeIpd * params.eyeIpdScale;
		const float eyeLocalX[2] = { -halfIpd, +halfIpd };
		const D3DVIEWPORT9 fullVp{ 0u, 0u, renderWidth, renderHeight, 0.0f, 1.0f };
		IDirect3DSurface9* eyes[2] = { leftEyeSurf, rightEyeSurf };

		guard.begun = SUCCEEDED(dev->BeginScene());
		if (!guard.begun)
			return;

		for (int e = 0; e < 2; ++e)
		{
			dev->SetRenderTarget(0, eyes[e]);
			dev->SetDepthStencilSurface(m_DepthSurf);
			dev->SetViewport(&fullVp);

			const D3DMATRIX matView = BuildEyeViewMatrix(params.hmdPose, eyeLocalX[e], 0.0f, params.eyeZ);
			dev->SetTransform(D3DTS_VIEW, &matView);

			// Pass 1: Depth-only pre-pass for crisp self-occlusion (prevents back faces bleeding through front).
			if (m_DepthSurf)
			{
				dev->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
				dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0u);
				dev->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
				dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
				dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
				dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
				dev->SetRenderState(D3DRS_LIGHTING, FALSE);
				dev->SetTexture(0, nullptr);

				for (int i = 0; i < 2; ++i)
				{
					if (!slotReady[i])
						continue;
					dev->SetTransform(D3DTS_WORLD, &ctrlWorld[i]);
					dev->SetStreamSource(0, m_Slots[i].vb, 0, sizeof(vr::RenderModel_Vertex_t));
					dev->SetIndices(m_Slots[i].ib);
					dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, m_Slots[i].vertexCount, 0, m_Slots[i].primitiveCount);
				}
			}

			// Pass 2: Semi-transparent shaded ghost pass over the rendered VR eye.
			dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0x0Fu);
			dev->SetRenderState(D3DRS_ZENABLE, m_DepthSurf ? D3DZB_TRUE : D3DZB_FALSE);
			dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
			dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
			dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
			dev->SetRenderState(D3DRS_LIGHTING, TRUE);

			for (int i = 0; i < 2; ++i)
			{
				if (!slotReady[i])
					continue;
				if (m_Slots[i].tex)
				{
					dev->SetTexture(0, m_Slots[i].tex);
					dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
					dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
					dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
				}
				else
				{
					dev->SetTexture(0, nullptr);
					dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
					dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
				}
				dev->SetTransform(D3DTS_WORLD, &ctrlWorld[i]);
				dev->SetStreamSource(0, m_Slots[i].vb, 0, sizeof(vr::RenderModel_Vertex_t));
				dev->SetIndices(m_Slots[i].ib);
				dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, m_Slots[i].vertexCount, 0, m_Slots[i].primitiveCount);
			}
		}
	}
}
