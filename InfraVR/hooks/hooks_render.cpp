#include "hooks_internal.h"

#include "../core/config.h"
#include "../core/crash_handler.h"
#include "../core/log.h"
#include "../core/vr_math.h"
#include "../engine/cvar.h"
#include "../engine/game.h"
#include "../engine/sigscanner.h"
#include "../engine/source_entities.h"
#include "../engine/source_materials.h"
#include "../engine/source_trace.h"
#include "../render/screen_quad.h"
#include "../render/subtitles_overlay.h"
#include "../vr/vr_session.h"
#include "../audio/vr_audio.h"
#include "../gameplay/vr_camera_flash.h"
#include "../gameplay/vr_grab.h"
#include "../hands/vr_hands.h"
#include "../gameplay/vr_inventory.h"

#include <Windows.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>

namespace
{
	using VRMath::Dot3;

	void DrawFlashlightLensGlow(const CViewSetup& eyeView, ITexture* eyeTexture)
	{
		VR* vr = Hooks::m_VR;
		Game* game = Hooks::m_Game;
		if (!vr || !game || !game->m_MaterialSystem || !eyeTexture)
			return;
		if (!vr->m_FlashlightEquipped || !vr->m_FlashlightBeamOn)
			return;

		const VRHands::ViewModelLensInfo lens = VRHands::GetViewModelLensSnapshot();
		if (!lens.updated)
			return;

		static PinnedMaterialSlot s_GlowMatSlot;
		IMaterial* glowMat = s_GlowMatSlot.Get(game->m_MaterialSystem, "vr/flashlight_glow", "Other textures");
		if (!glowMat)
			return;

		if (!VRMath::IsFiniteVec(lens.pos) || !VRMath::IsFiniteVec(eyeView.origin) ||
		    !std::isfinite(eyeView.fov) || !VRMath::IsFiniteVec(eyeView.angles))
		{
			return;
		}

		Vector lensDir = lens.normal;
		const float nLen = VRMath::IsFiniteVec(lensDir) ? VectorLength(lensDir) : 0.0f;
		if (nLen > 0.0001f)
			lensDir = lensDir * (1.0f / nLen);
		else
		{
			const QAngle beamAng = vr->ResolvePhysicalHand(false) ? vr->GetLeftControllerAbsAngle() : vr->GetRightControllerAbsAngle();
			Vector beamRight, beamUp;
			QAngle::AngleVectors(beamAng, &lensDir, &beamRight, &beamUp);
		}

		const Vector toEye = eyeView.origin - lens.pos;
		const float dist = VectorLength(toEye);
		if (!std::isfinite(dist) || dist < 0.5f)
			return;
		const float facing = Dot3(lensDir, toEye) / dist;
		const float facingStart = 0.15f;
		if (!std::isfinite(facing) || facing <= facingStart)
			return;

		if (game->m_EngineTrace)
		{
			CTraceFilterWorldOnly filter;
			CGameTrace tr;
			Ray_t ray;
			ray.Init(eyeView.origin, lens.pos);
			game->m_EngineTrace->TraceRay(ray, CONTENTS_SOLID, &filter, &tr);
			if (!tr.startsolid && (1.0f - tr.fraction) * dist > 1.0f)
				return;
		}

		Vector vf, vr_, vu;
		QAngle::AngleVectors(QAngle(eyeView.angles.x, eyeView.angles.y, eyeView.angles.z), &vf, &vr_, &vu);
		const Vector v = lens.pos - eyeView.origin;
		const float z = Dot3(v, vf);
		if (!std::isfinite(z) || z < 1.0f)
			return;

		const float W = static_cast<float>(vr->m_RenderWidth);
		const float H = static_cast<float>(vr->m_RenderHeight);
		if (W <= 1.0f || H <= 1.0f)
			return;
		const float safeFov = VRMath::ClampFinite(eyeView.fov, 10.0f, 170.0f, 90.0f);
		const float tanX = std::tan(safeFov * 0.5f * VRMath::kDegToRad);
		if (!std::isfinite(tanX) || tanX <= 1e-4f)
			return;
		const float aspect = VRMath::ResolveOverlayProjectionAspect(
			vr->m_ViewModelAspect, eyeView.m_flAspectRatio, W, H);
		const float tanY = tanX / aspect;
		const float sx = (0.5f + 0.5f * Dot3(v, vr_) / (z * tanX)) * W;
		const float sy = (0.5f - 0.5f * Dot3(v, vu) / (z * tanY)) * H;
		if (!std::isfinite(sx) || !std::isfinite(sy))
			return;

		constexpr int texSize = 256;
		auto drawGlowPass = [&](float pixRadius, int passes) {
			if (!std::isfinite(pixRadius) || pixRadius < 2.0f || passes <= 0)
				return;
			const int size = static_cast<int>(pixRadius * 2.0f);
			const int x = static_cast<int>(sx - pixRadius);
			const int y = static_cast<int>(sy - pixRadius);
			if (x + size < 0 || y + size < 0 || x > static_cast<int>(W) || y > static_cast<int>(H))
				return;
			for (int p = 0; p < passes; ++p)
			{
				InfraRender::DrawScreenSpaceQuad(
					game->m_MaterialSystem, eyeTexture, glowMat,
					x, y, size, size, texSize, texSize,
					static_cast<int>(W), static_cast<int>(H), true);
			}
		};

		const float cmToUnits = 0.01f * vr->GetSafeVRScale();
		const float worldToPix = (W * 0.5f) / (z * tanX);
		if (!std::isfinite(worldToPix))
			return;

		const float coreFactor = std::clamp((facing - facingStart) / (1.0f - facingStart), 0.0f, 1.0f);
		const float coreWorldRad = (2.8f + 3.8f * coreFactor) * cmToUnits;
		const float corePixRad = std::clamp(coreWorldRad * worldToPix, 4.0f, W * 0.22f);
		drawGlowPass(corePixRad, (facing > 0.60f) ? 2 : 1);

		if (facing > 0.50f)
		{
			const float halo = std::clamp((facing - 0.50f) / 0.50f, 0.0f, 1.0f);
			const float haloWorldRad = (8.0f + 26.0f * halo * halo) * cmToUnits;
			const float haloPixRad = std::clamp(haloWorldRad * worldToPix, corePixRad * 1.5f, W * 0.42f);
			drawGlowPass(haloPixRad, (facing > 0.82f) ? 2 : 1);
		}

		if (facing > 0.74f)
		{
			const float blind = std::clamp((facing - 0.74f) / 0.26f, 0.0f, 1.0f);
			const float blindSmooth = blind * blind * (3.0f - 2.0f * blind);
			const float dazzlePixRad = (0.14f + 0.46f * blindSmooth) * W;
			const int dazzlePasses = 1 + static_cast<int>(blindSmooth * 2.5f);
			drawGlowPass(dazzlePixRad, dazzlePasses);
		}
	}

	struct VRScreenFadeState
	{
		float r = 0.0f;
		float g = 0.0f;
		float b = 0.0f;
		float a = 0.0f;
		uint8_t blend = 0;
		bool active = false;
	};

	struct RenderSessionState
	{
		uintptr_t                      cachedFadeBaseClient = 0;
		const float*                   cachedFadeColor = nullptr;
		const uint8_t*                 cachedFadeBlend = nullptr;
		IMaterial*                     lastFadeMat = nullptr;
		float                          lastFadeR = -1.0f;
		float                          lastFadeG = -1.0f;
		float                          lastFadeB = -1.0f;
		float                          lastFadeA = -1.0f;

		float                          headClipFade = 0.0f;
		LARGE_INTEGER                  lastHeadClipQpc{};
		LARGE_INTEGER                  headClipFreq{};
		bool                           wasActiveGameplay = false;
		float                          realCrouchViewComp = 0.0f;
		Vector                         lastOrigSetupOrigin{ 0.0f, 0.0f, 0.0f };
		bool                           hasLastOrigSetupOrigin = false;
		bool                           wasInViewEntity = false;
		float                          prevViewEntityYaw = 0.0f;
		bool                           wasInVehicle = false;
		void*                          prevTrackRotEnt = nullptr;
		float                          prevTrackRotYaw = 0.0f;
		bool                           pendingAutoRecenter = false;
		bool                           pendingResetCrouchBaseline = false;
		bool                           wasMainMenuLevel = false;
		std::chrono::steady_clock::time_point menuAnchorTime{};
		int                            menuFramesSinceEntry = 0;
		float                          introChairSitZ = 0.0f;
		bool                           hasIntroChairSitZ = false;
		float                          carSitZ = 0.0f;
		bool                           hasCarSitZ = false;
		unsigned long long             lastCreateTexturesAttemptMs = 0ULL;
		unsigned long long             lastWaterRtCaptureAttemptMs = 0ULL;

		void ResetOnTransition() noexcept
		{
			lastFadeMat = nullptr;
			lastFadeR = -1.0f;
			lastFadeG = -1.0f;
			lastFadeB = -1.0f;
			lastFadeA = -1.0f;
			headClipFade = 0.0f;
			wasActiveGameplay = false;
			realCrouchViewComp = 0.0f;
			lastOrigSetupOrigin = { 0.0f, 0.0f, 0.0f };
			hasLastOrigSetupOrigin = false;
			wasInViewEntity = false;
			prevViewEntityYaw = 0.0f;
			wasInVehicle = false;
			prevTrackRotEnt = nullptr;
			prevTrackRotYaw = 0.0f;
			pendingAutoRecenter = true;
			pendingResetCrouchBaseline = true;
			wasMainMenuLevel = false;
			hasIntroChairSitZ = false;
			introChairSitZ = 0.0f;
			hasCarSitZ = false;
			carSitZ = 0.0f;
			lastCreateTexturesAttemptMs = 0ULL;
			lastWaterRtCaptureAttemptMs = 0ULL;
		}
	};

	RenderSessionState s_RenderSession;

	// Stereo shadow-depth reuse state (main-thread only inside dRenderView).
	struct StereoShadowFrameState
	{
		bool  allowDeferUnlock = false;
		bool  depthReadyThisFrame = false;
		bool  unlockDeferred = false;
		void* deferredShadowMgr = nullptr;

		void Reset() noexcept
		{
			allowDeferUnlock = false;
			depthReadyThisFrame = false;
			unlockDeferred = false;
			deferredShadowMgr = nullptr;
		}
	};
	StereoShadowFrameState s_StereoShadow{};

	// Exact client.dll+0x18CC90 water render structs.
	struct VisibleFogVolumeInfoSubset
	{
		int        m_nVisibleFogVolume;     // +0x00
		int        m_nVisibleFogVolumeLeaf; // +0x04
		bool       m_bEyeInFogVolume;       // +0x08
		uint8_t    _pad09[3];
		float      m_flDistanceToWater;     // +0x0C
		float      m_flWaterHeight;         // +0x10
		IMaterial* m_pFogVolumeMaterial;    // +0x14
	};
	static_assert(sizeof(VisibleFogVolumeInfoSubset) == 0x18u);

	struct WaterRenderInfoBits
	{
		uint8_t flags0; // 0x01=Cheap, 0x02=Reflect, 0x04=Refract, 0x08=ReflectEntities, 0x10=ReflectOnlyMarked, 0x20=DrawSurface, 0x40=Opaque
		uint8_t flags1; // 0x01=Reflect2DSkybox, 0x02=ForceWaterLeaf
	};
	static_assert(sizeof(WaterRenderInfoBits) == 2u);

	struct StereoWaterFrameState
	{
		uint64_t                   frameId = 0ULL;
		bool                       hasEye1Info = false;
		VisibleFogVolumeInfoSubset eye1Fog{};
		WaterRenderInfoBits        eye1Info{};

		void BeginFrame(uint64_t id) noexcept
		{
			frameId = id;
			hasEye1Info = false;
		}
	};
	StereoWaterFrameState s_StereoWater{};

	void EnsureWaterMsaaTargetsCaptured(IMaterialSystem* matSys, VR* vr)
	{
		auto bridge = D3D9Proxy::AcquireActiveBridge();
		if (!bridge || !matSys || !vr)
			return;

		WaterReflectionMode waterMode = WaterReflectionMode::WorldOnly;
		uint32_t activeAA = 0u;
		{
			std::lock_guard<std::mutex> cfgLock(vr->m_ConfigMutex);
			waterMode = vr->m_WaterReflections;
			activeAA = vr->m_AntiAliasing;
		}
		if (waterMode == WaterReflectionMode::Cheap || VRMath::ComputeWaterMsaaSamples(activeAA) == 0u)
		{
			if (bridge->IsWaterRtCaptured())
				bridge->ReleaseWaterMsaaResources();
			return;
		}
		if (bridge->IsWaterRtCaptured())
			return;

		const unsigned long long nowMs = GetTickCount64();
		if (s_RenderSession.lastWaterRtCaptureAttemptMs != 0ULL &&
		    (nowMs - s_RenderSession.lastWaterRtCaptureAttemptMs) < 500ULL)
		{
			return;
		}
		s_RenderSession.lastWaterRtCaptureAttemptMs = nowMs;

		ITexture* reflTex = matSys->FindTexture("_rt_WaterReflection", "RenderTargets", false);
		ITexture* refrTex = matSys->FindTexture("_rt_WaterRefraction", "RenderTargets", false);
		if (IsErrorTexture(reflTex) || IsErrorTexture(refrTex))
			return;

		ScopedMaterialSystemLock matLock(matSys);
		if (!matLock.IsLocked())
			return;
		IMatRenderContext* ctx = matSys->GetRenderContext();
		if (ctx)
		{
			struct WaterCaptureSlotGuard
			{
				D3D9Proxy::Bridge* b;
				~WaterCaptureSlotGuard() noexcept { if (b) b->SetWaterRtCaptureSlot(0); }
			} slotGuard{ bridge.Get() };
			ctx->PushRenderTargetAndViewport();
			bridge->SetWaterRtCaptureSlot(1);
			ctx->SetRenderTarget(reflTex);
			ctx->Flush();
			bridge->SetWaterRtCaptureSlot(2);
			ctx->SetRenderTarget(refrTex);
			ctx->Flush();
			bridge->SetWaterRtCaptureSlot(0);
			ctx->PopRenderTargetAndViewport();
			ctx->Release();
		}
	}

	VRScreenFadeState ReadVRScreenFadeState(Game* game)
	{
		VRScreenFadeState out{};
		if (!game || !game->m_BaseClient)
			return out;

		if (s_RenderSession.cachedFadeBaseClient != game->m_BaseClient ||
		    !s_RenderSession.cachedFadeColor || !s_RenderSession.cachedFadeBlend)
		{
			const uintptr_t colorOpAddr = game->m_BaseClient + Offsets::ClientRva::ViewFadeColorImmediate;
			const uintptr_t blendOpAddr = game->m_BaseClient + Offsets::ClientRva::ViewFadeBlendImmediate;
			const uint8_t* pColorOp = reinterpret_cast<const uint8_t*>(colorOpAddr);
			const uint8_t* pBlendOp = reinterpret_cast<const uint8_t*>(blendOpAddr);
			if (!SigScanner::IsReadableMemoryRange(pColorOp, 6u) ||
			    !SigScanner::IsReadableMemoryRange(pBlendOp, 6u) ||
			    pColorOp[0] != 0x81 || pColorOp[1] != 0xC1 ||
			    pBlendOp[0] != 0x88 || pBlendOp[1] != 0x88)
			{
				return out;
			}

			const float* fadeColor = *reinterpret_cast<const float* const*>(colorOpAddr + 2u);
			const uint8_t* fadeBlend = *reinterpret_cast<const uint8_t* const*>(blendOpAddr + 2u);
			if (!SigScanner::IsReadableMemoryRange(fadeColor, sizeof(float) * 4u) ||
			    !SigScanner::IsReadableMemoryRange(fadeBlend, sizeof(uint8_t)))
			{
				return out;
			}
			s_RenderSession.cachedFadeBaseClient = game->m_BaseClient;
			s_RenderSession.cachedFadeColor = fadeColor;
			s_RenderSession.cachedFadeBlend = fadeBlend;
		}

		const float* fadeColor = s_RenderSession.cachedFadeColor;
		const uint8_t* fadeBlend = s_RenderSession.cachedFadeBlend;
		const float r = fadeColor[0];
		const float g = fadeColor[1];
		const float b = fadeColor[2];
		const float a = fadeColor[3];
		if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b) || !std::isfinite(a))
			return out;

		out.r = std::clamp(r, 0.0f, 1.0f);
		out.g = std::clamp(g, 0.0f, 1.0f);
		out.b = std::clamp(b, 0.0f, 1.0f);
		out.a = std::clamp(a, 0.0f, 1.0f);
		out.blend = *fadeBlend;
		out.active = (out.a > 0.002f);
		return out;
	}

	void DrawVRScreenFade(ITexture* eyeTexture, const VRScreenFadeState& fade)
	{
		VR* vr = Hooks::m_VR;
		Game* game = Hooks::m_Game;
		if (!fade.active || !vr || !game || !game->m_MaterialSystem || !eyeTexture)
			return;

		const int W = static_cast<int>(vr->m_RenderWidth);
		const int H = static_cast<int>(vr->m_RenderHeight);
		if (W <= 0 || H <= 0)
			return;

		IMatRenderContext* ctx = game->m_MaterialSystem->GetRenderContext();
		if (!ctx)
			return;

		ctx->SetRenderTarget(eyeTexture);
		ctx->Viewport(0, 0, W, H);

		const bool isOpaqueSolid = (fade.a >= 0.996f) &&
			(fade.blend == 0 || (fade.r <= 0.01f && fade.g <= 0.01f && fade.b <= 0.01f));
		if (isOpaqueSolid)
		{
			const unsigned char cr = static_cast<unsigned char>(std::clamp(static_cast<int>(std::lround(fade.r * 255.0f)), 0, 255));
			const unsigned char cg = static_cast<unsigned char>(std::clamp(static_cast<int>(std::lround(fade.g * 255.0f)), 0, 255));
			const unsigned char cb = static_cast<unsigned char>(std::clamp(static_cast<int>(std::lround(fade.b * 255.0f)), 0, 255));
			ctx->ClearColor4ub(cr, cg, cb, 255);
			ctx->ClearBuffers(true, false, false);
			ctx->Release();
			return;
		}

		ctx->Release();

		static PinnedMaterialSlot s_FadeMatSlot;
		IMaterial* fadeMat = s_FadeMatSlot.Get(game->m_MaterialSystem, "vr/screen_fade", "Other textures");
		if (!fadeMat)
			return;

		if (fadeMat != s_RenderSession.lastFadeMat ||
		    fade.r != s_RenderSession.lastFadeR || fade.g != s_RenderSession.lastFadeG ||
		    fade.b != s_RenderSession.lastFadeB || fade.a != s_RenderSession.lastFadeA)
		{
			bool modulated = false;
			{
				ScopedMaterialSystemLock matLock(game->m_MaterialSystem);
				if (matLock.IsLocked())
				{
					fadeMat->ColorModulate(fade.r, fade.g, fade.b);
					fadeMat->AlphaModulate(fade.a);
					modulated = true;
				}
			}
			if (!modulated)
				return;
			s_RenderSession.lastFadeMat = fadeMat;
			s_RenderSession.lastFadeR = fade.r;
			s_RenderSession.lastFadeG = fade.g;
			s_RenderSession.lastFadeB = fade.b;
			s_RenderSession.lastFadeA = fade.a;
		}

		const int tw = std::max(fadeMat->GetMappingWidth(), 1);
		const int th = std::max(fadeMat->GetMappingHeight(), 1);
		InfraRender::DrawScreenSpaceQuad(
			game->m_MaterialSystem, eyeTexture, fadeMat,
			0, 0, W, H, tw, th, W, H, true);
	}

	VRScreenFadeState CombineVRScreenFades(const VRScreenFadeState& envFade, float headClipFade)
	{
		const float headAlpha = std::clamp(headClipFade, 0.0f, 1.0f);
		if (headAlpha <= 0.002f)
			return envFade;

		VRScreenFadeState out{};
		if (!envFade.active || envFade.a <= 0.002f)
		{
			out.r = 0.0f;
			out.g = 0.0f;
			out.b = 0.0f;
			out.a = headAlpha;
			out.blend = 0;
			out.active = true;
			return out;
		}

		const float envAlpha = std::clamp(envFade.a, 0.0f, 1.0f);
		const float outAlpha = std::clamp(envAlpha + headAlpha - (envAlpha * headAlpha), 0.0f, 1.0f);
		if (outAlpha > 1e-5f)
		{
			const float scale = (envAlpha * (1.0f - headAlpha)) / outAlpha;
			out.r = std::clamp(envFade.r * scale, 0.0f, 1.0f);
			out.g = std::clamp(envFade.g * scale, 0.0f, 1.0f);
			out.b = std::clamp(envFade.b * scale, 0.0f, 1.0f);
		}
		out.a = outAlpha;
		out.blend = (headAlpha >= 0.996f) ? 0 : envFade.blend;
		out.active = (out.a > 0.002f);
		return out;
	}

	VRScreenFadeState CompositeWhiteFadeOver(const VRScreenFadeState& baseFade, float whiteAlpha)
	{
		const float a = std::clamp(whiteAlpha, 0.0f, 1.0f);
		if (a <= 0.002f)
			return baseFade;

		VRScreenFadeState out{};
		if (!baseFade.active || baseFade.a <= 0.002f)
		{
			out.r = 1.0f;
			out.g = 0.98f;
			out.b = 0.94f;
			out.a = a;
			out.blend = 0;
			out.active = true;
			return out;
		}

		const float baseA = std::clamp(baseFade.a, 0.0f, 1.0f);
		const float outA = std::clamp(baseA + a - (baseA * a), 0.0f, 1.0f);
		if (outA > 1e-5f)
		{
			const float baseScale = baseA * (1.0f - a);
			out.r = std::clamp((baseFade.r * baseScale + 1.0f * a) / outA, 0.0f, 1.0f);
			out.g = std::clamp((baseFade.g * baseScale + 0.98f * a) / outA, 0.0f, 1.0f);
			out.b = std::clamp((baseFade.b * baseScale + 0.94f * a) / outA, 0.0f, 1.0f);
		}
		else
		{
			out.r = 1.0f;
			out.g = 0.98f;
			out.b = 0.94f;
		}
		out.a = outA;
		out.blend = baseFade.blend;
		out.active = (out.a > 0.002f);
		return out;
	}

	float ComputeHeadClipFadeRamp(float penetrationUnits, float rampUnits)
	{
		if (penetrationUnits <= 0.0f || rampUnits <= 0.0f)
			return 0.0f;
		const float t = std::clamp(penetrationUnits / rampUnits, 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	}

	float AdvanceHeadClipFade(float currentFade, float targetFade, float dtSec)
	{
		const float cur = std::clamp(currentFade, 0.0f, 1.0f);
		const float tgt = std::clamp(targetFade, 0.0f, 1.0f);
		const float dt = std::clamp(dtSec, 0.001f, 0.05f);
		constexpr float kFadeInRate = 8.5f;
		constexpr float kFadeOutRate = 5.0f;
		if (tgt > cur)
			return std::min(tgt, cur + kFadeInRate * dt);
		if (tgt < cur)
			return std::max(tgt, cur - kFadeOutRate * dt);
		return cur;
	}

	class CTraceFilterHeadClip final : public CTraceFilter
	{
	public:
		CTraceFilterHeadClip(void* localPlayer, void* attachedObj, void* heldObj, void* heldObj2, void* vehicleEnt)
			: CTraceFilter(reinterpret_cast<IHandleEntity*>(localPlayer), 0)
			, m_pLocalPlayer(localPlayer)
			, m_pAttachedObj(attachedObj)
			, m_pHeldObj(heldObj)
			, m_pHeldObj2(heldObj2)
			, m_pVehicleEnt(vehicleEnt)
		{}

		bool ShouldHitEntity(IHandleEntity* pServerEntity, int /*contentsMask*/) override
		{
			if (!pServerEntity)
				return false;
			if (IsIgnoredPtr(pServerEntity))
				return false;
			if (!SigScanner::IsPlausibleUserPtr(pServerEntity, sizeof(void*)))
				return false;

			IClientUnknown* pUnk = reinterpret_cast<IClientUnknown*>(pServerEntity);
			void* pBaseVoid = pUnk->GetBaseEntity();
			if (!pBaseVoid)
				return true;
			if (IsIgnoredPtr(pBaseVoid))
				return false;
			if (!SigScanner::IsPlausibleUserPtr(pBaseVoid, sizeof(void*)))
				return true;

			C_BasePlayer* pEntity = static_cast<C_BasePlayer*>(pBaseVoid);
			if (pEntity->IsNPC() || pEntity->IsPlayer())
				return false;

			if (void* pNet = pUnk->GetClientNetworkable())
			{
				if (SigScanner::IsPlausibleUserPtr(pNet, sizeof(void*)))
				{
					const auto cliSnap = SigScanner::ClientRanges().ReadSnapshot();
					typedef void*(__thiscall* tGetClientClass)(void*);
					void** netVt = *reinterpret_cast<void***>(pNet);
					if (netVt && cliSnap.IsReadable(netVt, sizeof(void*) * 3u) &&
					    cliSnap.IsCode(netVt[2]))
					{
						auto fnGetClientClass = reinterpret_cast<tGetClientClass>(netVt[2]);
						if (void* pClientClass = fnGetClientClass(pNet))
						{
							if (cliSnap.IsReadable(pClientClass, 0x0Cu))
							{
								const char* netName = *reinterpret_cast<const char* const*>(reinterpret_cast<const char*>(pClientClass) + 0x08);
								if (ShouldSkipNetworkClass(netName))
									return false;
							}
						}
					}
				}
			}
			return true;
		}

		TraceType GetTraceType() const override { return TraceType::TRACE_EVERYTHING; }

	private:
		bool IsIgnoredPtr(const void* ptr) const
		{
			return ptr == m_pLocalPlayer ||
			       (m_pAttachedObj && ptr == m_pAttachedObj) ||
			       (m_pHeldObj && ptr == m_pHeldObj) ||
			       (m_pHeldObj2 && ptr == m_pHeldObj2) ||
			       (m_pVehicleEnt && ptr == m_pVehicleEnt);
		}

		static bool ShouldSkipNetworkClass(const char* netName)
		{
			if (!netName)
				return false;
			static const char* const kSkipTokens[] = {
				"ViewModel", "Weapon", "Tool", "Ragdoll", "Collectible", "Pickup", "Flashlight", "Trigger",
			};
			for (const char* tok : kSkipTokens)
			{
				if (HooksInternal::ContainsCaseInsensitive(netName, tok))
					return true;
			}
			return false;
		}

		void* m_pLocalPlayer;
		void* m_pAttachedObj;
		void* m_pHeldObj;
		void* m_pHeldObj2;
		void* m_pVehicleEnt;
	};

	float ComputeHeadClipTargetFade(
		Game* game,
		VR* vr,
		C_BasePlayer* localPlayer,
		const Vector& bodyEyePos,
		const Vector& eyeOriginBase,
		const Vector& hmdCenter)
	{
		if (!game || !vr || !localPlayer || !game->m_EngineTrace)
			return 0.0f;

		const Vector leftEye = vr->GetViewOriginLeft(eyeOriginBase);
		const Vector rightEye = vr->GetViewOriginRight(eyeOriginBase);
		if ((game->m_EngineTrace->GetPointContents_WorldOnly(hmdCenter, CONTENTS_SOLID) & CONTENTS_SOLID) != 0 ||
		    (game->m_EngineTrace->GetPointContents_WorldOnly(leftEye, CONTENTS_SOLID) & CONTENTS_SOLID) != 0 ||
		    (game->m_EngineTrace->GetPointContents_WorldOnly(rightEye, CONTENTS_SOLID) & CONTENTS_SOLID) != 0)
		{
			return 1.0f;
		}

		auto resolvePlayerHandle = [&](uintptr_t offset) -> void* {
			if (!game->m_ClientEntityList)
				return nullptr;
			const uint32_t handle = *reinterpret_cast<const uint32_t*>(reinterpret_cast<const char*>(localPlayer) + offset);
			if (handle == 0 || handle == SourceEntities::kInvalidEHandle)
				return nullptr;
			return game->m_ClientEntityList->GetClientEntityFromHandle(static_cast<int>(handle));
		};

		void* attachedObj = resolvePlayerHandle(0x2160);
		void* heldObj     = resolvePlayerHandle(0x2514);
		void* heldObj2    = resolvePlayerHandle(0x2518);
		void* vehicleEnt  = resolvePlayerHandle(0x1708);

		CTraceFilterHeadClip filter(localPlayer, attachedObj, heldObj, heldObj2, vehicleEnt);
		constexpr unsigned int kHeadClipMask = CONTENTS_SOLID | CONTENTS_MOVEABLE | CONTENTS_WINDOW;
		constexpr float kProbeHalf = 2.6f;
		constexpr float kFadeRamp  = 2.6f;

		float targetFade = 0.0f;

		const float segLen = VectorLength(hmdCenter - bodyEyePos);
		if (segLen > 0.5f)
		{
			CGameTrace boxTrace;
			Ray_t boxRay;
			boxRay.Init(bodyEyePos, hmdCenter,
			            Vector(-kProbeHalf, -kProbeHalf, -kProbeHalf),
			            Vector(kProbeHalf, kProbeHalf, kProbeHalf));
			game->m_EngineTrace->TraceRay(boxRay, kHeadClipMask, &filter, &boxTrace);

			if (!boxTrace.startsolid)
			{
				if (boxTrace.fraction < 1.0f)
				{
					const float pen = (1.0f - boxTrace.fraction) * segLen;
					targetFade = std::max(targetFade, ComputeHeadClipFadeRamp(pen, kFadeRamp));
				}
			}
			else
			{
				CGameTrace lineTrace;
				Ray_t lineRay;
				lineRay.Init(bodyEyePos, hmdCenter);
				game->m_EngineTrace->TraceRay(lineRay, kHeadClipMask, &filter, &lineTrace);
				if (lineTrace.startsolid || lineTrace.fraction < 1.0f)
					targetFade = 1.0f;
			}
		}

		const float leftEyeLen = VectorLength(leftEye - hmdCenter);
		const float rightEyeLen = VectorLength(rightEye - hmdCenter);
		const float headBroadHalf = std::clamp(std::max(1.4f, std::max(leftEyeLen, rightEyeLen) + 1.25f), 1.4f, 4.5f);

		// Single superset broadphase box around the head/eyes: in open space this skips the
		// separate center (+/-1.4u) and left/right eye box sweeps (saving 2 box traces/frame).
		bool headNearSolid = true;
		{
			CGameTrace broadTrace;
			Ray_t broadRay;
			broadRay.Init(hmdCenter, hmdCenter,
			              Vector(-headBroadHalf, -headBroadHalf, -headBroadHalf),
			              Vector(headBroadHalf, headBroadHalf, headBroadHalf));
			game->m_EngineTrace->TraceRay(broadRay, kHeadClipMask, &filter, &broadTrace);
			headNearSolid = broadTrace.startsolid || (broadTrace.fraction < 1.0f);
		}

		if (headNearSolid)
		{
			{
				CGameTrace centerTrace;
				Ray_t centerRay;
				centerRay.Init(hmdCenter, hmdCenter,
				               Vector(-1.4f, -1.4f, -1.4f),
				               Vector(1.4f, 1.4f, 1.4f));
				game->m_EngineTrace->TraceRay(centerRay, kHeadClipMask, &filter, &centerTrace);
				if (centerTrace.startsolid || centerTrace.fraction < 1.0f)
					targetFade = 1.0f;
			}

			const Vector eyePositions[2] = { leftEye, rightEye };
			const float eyeLens[2] = { leftEyeLen, rightEyeLen };
			for (int ei = 0; ei < 2; ++ei)
			{
				const Vector& eyePos = eyePositions[ei];
				const float eyeSegLen = eyeLens[ei];
				if (eyeSegLen > 0.25f)
				{
					CGameTrace eyeTrace;
					Ray_t eyeRay;
					eyeRay.Init(hmdCenter, eyePos,
					            Vector(-1.2f, -1.2f, -1.2f),
					            Vector(1.2f, 1.2f, 1.2f));
					game->m_EngineTrace->TraceRay(eyeRay, kHeadClipMask, &filter, &eyeTrace);
					if (!eyeTrace.startsolid)
					{
						if (eyeTrace.fraction < 1.0f)
						{
							const float pen = (1.0f - eyeTrace.fraction) * eyeSegLen;
							targetFade = std::max(targetFade, ComputeHeadClipFadeRamp(pen, 1.2f));
						}
					}
					else
					{
						CGameTrace eyeLineTrace;
						Ray_t eyeLineRay;
						eyeLineRay.Init(hmdCenter, eyePos);
						game->m_EngineTrace->TraceRay(eyeLineRay, kHeadClipMask, &filter, &eyeLineTrace);
						if (eyeLineTrace.startsolid || eyeLineTrace.fraction < 1.0f)
							targetFade = 1.0f;
					}
				}
			}
		}

		return std::clamp(targetFade, 0.0f, 1.0f);
	}

	AudioState_t BuildVRAudioState(Game* game, C_BasePlayer* localPlayer, const Vector& hmdOrigin, const Vector& hmdAngle)
	{
		AudioState_t audioState{};
		audioState.m_Origin = hmdOrigin;
		audioState.m_Angles = QAngle(hmdAngle.x, hmdAngle.y, hmdAngle.z);
		audioState.m_bIsUnderwater = false;

		if (game && game->m_EngineTrace)
		{
			constexpr int kMaskWater = 0x4030;
			audioState.m_bIsUnderwater = (game->m_EngineTrace->GetPointContents_WorldOnly(hmdOrigin, kMaskWater) & kMaskWater) != 0;
		}
		else if (localPlayer)
		{
			audioState.m_bIsUnderwater = (*reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(localPlayer) + 0x356) >= 3);
		}
		return audioState;
	}

	VRCvar::RawConVarView* g_CvarDynTonemap  = nullptr;
	VRCvar::RawConVarView* g_CvarDisableBloom = nullptr;
	VRCvar::RawConVarView* g_CvarBloomScale   = nullptr;
	VRCvar::RawConVarView* g_CvarPostProcess  = nullptr;
	VRCvar::RawConVarView* g_CvarMotionBlur   = nullptr;
	VRCvar::RawConVarView* g_CvarDof          = nullptr;

	bool ResolveAndSyncPostProcessingCvars(VR* vr)
	{
		if (!g_CvarDynTonemap)  g_CvarDynTonemap  = VRCvar::FindVar("mat_dynamic_tonemapping");
		if (!g_CvarDisableBloom) g_CvarDisableBloom = VRCvar::FindVar("mat_disable_bloom");
		if (!g_CvarBloomScale)   g_CvarBloomScale   = VRCvar::FindVar("mat_bloomscale");
		if (!g_CvarPostProcess)  g_CvarPostProcess  = VRCvar::FindVar("mat_postprocess_enable");
		if (!g_CvarMotionBlur)   g_CvarMotionBlur   = VRCvar::FindVar("mat_motion_blur_enabled");
		if (!g_CvarDof)          g_CvarDof          = VRCvar::FindVar("mat_dof_enabled");

		const bool vrPostActive = (vr != nullptr) && vr->m_VRPostProcessing;

		VRCvar::WriteRawFloat(g_CvarDynTonemap, 0.0f);
		VRCvar::WriteRawInt(g_CvarDynTonemap, 0);
		VRCvar::WriteRawFloat(g_CvarMotionBlur, 0.0f);
		VRCvar::WriteRawInt(g_CvarMotionBlur, 0);
		VRCvar::WriteRawFloat(g_CvarDof, 0.0f);
		VRCvar::WriteRawInt(g_CvarDof, 0);
		if (vrPostActive)
		{
			VRCvar::WriteRawFloat(g_CvarDisableBloom, 0.0f);
			VRCvar::WriteRawInt(g_CvarDisableBloom, 0);
			VRCvar::WriteRawFloat(g_CvarBloomScale, 1.0f);
			VRCvar::WriteRawInt(g_CvarBloomScale, 1);
			VRCvar::WriteRawFloat(g_CvarPostProcess, 1.0f);
			VRCvar::WriteRawInt(g_CvarPostProcess, 1);
		}
		else
		{
			VRCvar::WriteRawFloat(g_CvarDisableBloom, 1.0f);
			VRCvar::WriteRawInt(g_CvarDisableBloom, 1);
			VRCvar::WriteRawFloat(g_CvarBloomScale, 0.0f);
			VRCvar::WriteRawInt(g_CvarBloomScale, 0);
			VRCvar::WriteRawFloat(g_CvarPostProcess, 0.0f);
			VRCvar::WriteRawInt(g_CvarPostProcess, 0);
		}
		return vrPostActive;
	}

	Vector ComputeAdjustedSetupOrigin(
		Game*         game,
		VR*           vr,
		C_BasePlayer* localPlayer,
		const Vector& baseOrigin,
		bool          in3DViewControlMenu,
		bool          isMainMenuLevel,
		bool          inGameViewEntity,
		bool          inIntroChair,
		bool          onLadder,
		bool          hasMoveParent,
		float         frameDt,
		float&        inOutRealCrouchViewComp,
		Vector&       outBodyEyePosUncomp)
	{
		Vector position = baseOrigin;

		const float cmUnits = 0.01f * vr->GetSafeVRScale();
		if (in3DViewControlMenu)
		{
			const float yawRad = vr->m_MenuAnchorYaw * VRMath::kDegToRad;
			position = vr->m_MenuAnchorOrigin;
			position.x += std::cos(yawRad) * (vr->m_MenuSeatForwardCm * cmUnits);
			position.y += std::sin(yawRad) * (vr->m_MenuSeatForwardCm * cmUnits);
			position.z += vr->m_MenuSeatHeightCm * cmUnits;
		}

		if (!in3DViewControlMenu && inIntroChair)
		{
			if (!inGameViewEntity)
			{
				s_RenderSession.introChairSitZ = baseOrigin.z;
				s_RenderSession.hasIntroChairSitZ = true;
				position.z += vr->m_IntroSeatHeightCm * cmUnits;
			}
			else
			{
				const float baseZ = s_RenderSession.hasIntroChairSitZ ? s_RenderSession.introChairSitZ : baseOrigin.z;
				const float riseFrac = std::clamp((baseOrigin.z - baseZ) / 14.0f, 0.0f, 1.0f);
				position.z += (1.0f - riseFrac) * (vr->m_IntroSeatHeightCm * cmUnits);
			}
		}
		else
		{
			s_RenderSession.hasIntroChairSitZ = false;
		}

		bool inChapter2Car = false;
		if (!in3DViewControlMenu && inGameViewEntity)
		{
			const char* levelName = game->m_EngineClient->GetLevelNameShort();
			if (levelName && HooksInternal::ContainsCaseInsensitive(levelName, "infra_c2_m1_reserve1"))
				inChapter2Car = true;
		}
		if (inChapter2Car)
		{
			if (!s_RenderSession.hasCarSitZ)
			{
				s_RenderSession.carSitZ = baseOrigin.z;
				s_RenderSession.hasCarSitZ = true;
			}
			const float riseFrac = std::clamp((baseOrigin.z - (s_RenderSession.carSitZ + 0.5f)) / 7.0f, 0.0f, 1.0f);
			position.z += (1.0f - riseFrac) * (vr->m_CarSeatHeightCm * cmUnits);
		}
		else
		{
			s_RenderSession.hasCarSitZ = false;
		}

		// Compensate Source's synthetic duck view drop while physically crouched so real HMD height drives eye Z cleanly.
		outBodyEyePosUncomp = position;
		const bool physicalCrouchOnly = vr->IsRealCrouchActive() && !vr->m_StickCrouchActive &&
			!in3DViewControlMenu && !isMainMenuLevel && !inGameViewEntity &&
			!inIntroChair && !onLadder && !hasMoveParent && (localPlayer != nullptr);
		float viewOffZ = 64.0f;
		if (physicalCrouchOnly &&
		    SigScanner::IsPlausibleUserPtr(
		        reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(localPlayer) + SourceEntities::kClientPlayerViewOffset + 8u),
		        sizeof(float)))
		{
			const float rawViewOffZ = *reinterpret_cast<const float*>(
				reinterpret_cast<uintptr_t>(localPlayer) + SourceEntities::kClientPlayerViewOffset + 8u);
			viewOffZ = (std::isfinite(rawViewOffZ) && rawViewOffZ >= 20.0f && rawViewOffZ <= 70.0f) ? rawViewOffZ : 28.0f;
		}
		const float compTarget = physicalCrouchOnly ? std::clamp(64.0f - viewOffZ, 0.0f, 36.0f) : 0.0f;
		const float maxStep = 70.0f * frameDt;
		if (isMainMenuLevel || !localPlayer || in3DViewControlMenu || inGameViewEntity || inIntroChair)
			inOutRealCrouchViewComp = 0.0f;
		else if (inOutRealCrouchViewComp < compTarget)
			inOutRealCrouchViewComp = std::min(compTarget, inOutRealCrouchViewComp + maxStep);
		else if (inOutRealCrouchViewComp > compTarget)
			inOutRealCrouchViewComp = std::max(compTarget, inOutRealCrouchViewComp - maxStep);
		position.z += inOutRealCrouchViewComp;
		return position;
	}

	void RenderSingleEyePass(
		void*              clientViewRender,
		CViewSetup&        eyeView,
		CViewSetup&        hudViewSetup,
		int                nClearFlags,
		int                whatToDraw,
		int                eyeIndex,
		ITexture*          eyeTexture,
		bool               fullyBlackHeadClip,
		bool               vrPostActive,
		bool               activeGameplay,
		bool               inPausedOrMenu,
		float              headClipFade,
		VRScreenFadeState& inOutScreenFade)
	{
		VR* vr = Hooks::m_VR;
		Game* game = Hooks::m_Game;
		if (!vr || !game || !game->m_MaterialSystem)
			return;
		IMatRenderContext* ctx = game->m_MaterialSystem->GetRenderContext();
		if (!ctx)
			return;
		vr->m_ActiveEyePass = eyeIndex;
		ctx->SetRenderTarget(eyeTexture);
		if (fullyBlackHeadClip)
		{
			if (eyeIndex == 1)
				InfraRender::SubtitlesOverlay::ClearFrameCaptureState();
			ctx->Viewport(0, 0, static_cast<int>(vr->m_RenderWidth), static_cast<int>(vr->m_RenderHeight));
			ctx->ClearColor4ub(0, 0, 0, 255);
			ctx->ClearBuffers(true, true, true);
			ctx->Release();
			return;
		}

		ctx->Release();
		if (eyeIndex == 1)
			InfraRender::SubtitlesOverlay::ClearFrameCaptureState();
		// Binary-verified (engine.dll CModelRender::DrawModelEx @ 0xE4FFC): IVModelRender::DrawModelExecute
		// runs synchronously on the main thread inside hkRenderView.fOriginal even under mat_queue_mode 2.
		// Updating activeEye synchronously keeps ShouldDrawWorldModelsNow() and DrawEyeOverlays() in lockstep.
		VRInventory::BeginEyeRender(eyeIndex);
		// Always clear stencil (VIEW_CLEAR_STENCIL = 0x10) per eye so Eye 1's CGlowObjectManager
		// outline stencil mask cannot leak into Eye 2 on the shared MSAA depth/stencil surface.
		const int eyeClearFlags = nClearFlags | 0x10;
		{
			ScopeRestore<bool> postGuard(HooksInternal::t_OverrideBackBufferForVRPost, vrPostActive);
			if (const tRenderView origRender = Hooks::hkRenderView.fOriginal.Load())
				origRender(clientViewRender, eyeView, hudViewSetup, eyeClearFlags, whatToDraw);
		}
		if (eyeIndex == 1 && activeGameplay && !inPausedOrMenu)
		{
			InfraRender::SubtitlesOverlay::CaptureMainThread(game, vr);
		}
		DrawFlashlightLensGlow(eyeView, eyeTexture);
		if (activeGameplay)
		{
			VRInventory::DrawEyeOverlays(eyeView, eyeTexture);
			VRCameraFlash::DrawCameraFlashGlare(eyeView, eyeTexture);
		}
		if (eyeIndex == 1)
		{
			VRScreenFadeState envFade = vrPostActive ? VRScreenFadeState{} : ReadVRScreenFadeState(game);
			if (!vrPostActive)
			{
				const float sincePhotoMs = std::chrono::duration<float, std::milli>(
					std::chrono::steady_clock::now() - HooksInternal::s_LastCameraPhotoTime).count();
				const bool suppressPhotoWhiteout = (VRCameraFlash::IsFlashActive() || (sincePhotoMs >= 0.0f && sincePhotoMs < 650.0f)) &&
					envFade.active && envFade.r > 0.85f && envFade.g > 0.85f && envFade.b > 0.85f;
				if (suppressPhotoWhiteout)
					envFade = VRScreenFadeState{};
			}
			inOutScreenFade = CombineVRScreenFades(envFade, headClipFade);
			const float blindWhite = VRCameraFlash::GetScreenWhiteoutOverride();
			if (blindWhite > 0.002f)
				inOutScreenFade = CompositeWhiteFadeOver(inOutScreenFade, blindWhite);
		}
		DrawVRScreenFade(eyeTexture, inOutScreenFade);
	}
}

void __fastcall Hooks::dGetBackBufferDimensions(void* ecx, void* /*edx*/, int& width, int& height)
{
	HooksInternal::ScopedHookCall hookCall;
	if (const tGetBackBufferDimensions orig = hkGetBackBufferDimensions.fOriginal.Load())
		orig(ecx, width, height);
	if (hookCall.IsActive() && HooksInternal::t_OverrideBackBufferForVRPost &&
	    HooksInternal::t_VRPostWidth > 0 && HooksInternal::t_VRPostHeight > 0)
	{
		width  = HooksInternal::t_VRPostWidth;
		height = HooksInternal::t_VRPostHeight;
	}
}

void __fastcall Hooks::dRenderGlowEffects(void* ecx, void* /*edx*/, const CViewSetup* pSetup, int nSplitScreenSlot, int arg3)
{
	HooksInternal::ScopedHookCall hookCall;
	const tRenderGlowEffects orig = hkRenderGlowEffects.fOriginal.Load();
	if (!orig)
		return;

	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled && m_VR->m_ActiveEyePass != 0 &&
	    pSetup && m_Game && m_Game->m_MaterialSystem)
	{
		// CGlowObjectManager::ApplyEntityGlowEffects renders into _rt_FullFrameFB and quarter-res
		// _rt_SmallFB0/_rt_SmallFB1 using pSetup->width/height as their viewports. In VR, eye views
		// exceed the desktop-sized _rt_FullFrameFB (e.g. 2900x3104 vs 1280x720), which makes D3D9/DXVK
		// reject SetViewport with D3DERR_INVALIDCALL. Clamping only the CViewSetup copy passed to
		// RenderGlowEffects keeps all offscreen viewports 100% valid while the stencil mask and final
		// halo composite still run at full VR eye resolution via ctx->GetViewport().
		ITexture* fullFb = m_Game->m_MaterialSystem->FindTexture("_rt_FullFrameFB", "RenderTargets", false);
		ITexture* smallFb = m_Game->m_MaterialSystem->FindTexture("_rt_SmallFB0", "RenderTargets", false);
		if (!IsErrorTexture(fullFb))
		{
			int maxW = fullFb->GetActualWidth();
			int maxH = fullFb->GetActualHeight();
			if (!IsErrorTexture(smallFb))
			{
				const int sw4 = smallFb->GetActualWidth() * 4;
				const int sh4 = smallFb->GetActualHeight() * 4;
				if (sw4 > 0) maxW = std::min(maxW, sw4);
				if (sh4 > 0) maxH = std::min(maxH, sh4);
			}
			maxW &= ~3;
			maxH &= ~3;
			if (maxW >= 64 && maxH >= 64 && (pSetup->width > maxW || pSetup->height > maxH))
			{
				CViewSetup clamped = *pSetup;
				clamped.width  = std::min(clamped.width, maxW);
				clamped.height = std::min(clamped.height, maxH);
				orig(ecx, &clamped, nSplitScreenSlot, arg3);
				return;
			}
		}
	}

	orig(ecx, pSetup, nSplitScreenSlot, arg3);
}

void __fastcall Hooks::dComputeShadowDepthTextures(void* ecx, void* /*edx*/, const CViewSetup& pView)
{
	HooksInternal::ScopedHookCall hookCall;
	const tComputeShadowDepthTextures orig = hkComputeShadowDepthTextures.fOriginal.Load();
	if (!orig)
		return;

	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled && s_StereoShadow.allowDeferUnlock)
	{
		const int eye = m_VR->m_ActiveEyePass;
		if (eye == 1)
		{
			CViewSetup centered = pView;
			if (VRMath::IsFiniteVec(m_VR->m_StereoCenterViewOrigin))
				centered.origin = m_VR->m_StereoCenterViewOrigin;
			{
				VRPerf::ScopedTimer perfShad(VRPerf::ShadowDepth);
				orig(ecx, centered);
			}
			s_StereoShadow.depthReadyThisFrame = true;
			return;
		}
		if (eye == 2 && s_StereoShadow.depthReadyThisFrame && s_StereoShadow.unlockDeferred)
		{
			return;
		}
	}

	VRPerf::ScopedTimer perfShad(VRPerf::ShadowDepth);
	orig(ecx, pView);
}

void __fastcall Hooks::dUnlockAllShadowDepthTextures(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	const tUnlockAllShadowDepthTextures orig = hkUnlockAllShadowDepthTextures.fOriginal.Load();
	if (!orig)
		return;

	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled &&
	    m_VR->m_ActiveEyePass == 1 &&
	    s_StereoShadow.allowDeferUnlock &&
	    s_StereoShadow.depthReadyThisFrame)
	{
		s_StereoShadow.unlockDeferred = true;
		s_StereoShadow.deferredShadowMgr = ecx;
		return;
	}

	s_StereoShadow.depthReadyThisFrame = false;
	s_StereoShadow.unlockDeferred = false;
	s_StereoShadow.deferredShadowMgr = nullptr;
	orig(ecx);
}

void __fastcall Hooks::dDetermineWaterRenderInfo(void* ecx, void* /*edx*/, void* fogVolumeInfo, void* outWaterInfo)
{
	HooksInternal::ScopedHookCall hookCall;
	const tDetermineWaterRenderInfo orig = hkDetermineWaterRenderInfo.fOriginal.Load();
	if (!orig)
		return;

	orig(ecx, fogVolumeInfo, outWaterInfo);

	if (!hookCall.IsActive() || !m_VR || !m_VR->m_IsVREnabled || !fogVolumeInfo || !outWaterInfo)
		return;

	const int eye = m_VR->m_ActiveEyePass;
	if (eye != 1 && eye != 2)
		return;

	auto* fog = reinterpret_cast<VisibleFogVolumeInfoSubset*>(fogVolumeInfo);
	auto* info = reinterpret_cast<WaterRenderInfoBits*>(outWaterInfo);

	WaterReflectionMode waterMode = WaterReflectionMode::WorldOnly;
	{
		std::lock_guard<std::mutex> cfgLock(m_VR->m_ConfigMutex);
		waterMode = m_VR->m_WaterReflections;
	}
	info->flags0 = VRMath::ApplyWaterReflectionModeBits(info->flags0, static_cast<int>(waterMode));

	if (eye == 1)
	{
		s_StereoWater.eye1Fog = *fog;
		s_StereoWater.eye1Info = *info;
		s_StereoWater.hasEye1Info = true;
	}
	else if (eye == 2 && s_StereoWater.hasEye1Info &&
	         s_StereoWater.frameId == HooksInternal::s_RenderFrameId)
	{
		// Lock Eye 2 to Eye 1's water plane & shader mode whenever both eyes are on the same side of water.
		if (fog->m_bEyeInFogVolume == s_StereoWater.eye1Fog.m_bEyeInFogVolume)
		{
			*info = s_StereoWater.eye1Info;
			fog->m_nVisibleFogVolume = s_StereoWater.eye1Fog.m_nVisibleFogVolume;
			fog->m_nVisibleFogVolumeLeaf = s_StereoWater.eye1Fog.m_nVisibleFogVolumeLeaf;
			fog->m_flDistanceToWater = s_StereoWater.eye1Fog.m_flDistanceToWater;
			fog->m_flWaterHeight = s_StereoWater.eye1Fog.m_flWaterHeight;
			fog->m_pFogVolumeMaterial = s_StereoWater.eye1Fog.m_pFogVolumeMaterial;
		}
	}
}

void __fastcall Hooks::dWaterReflectionViewDrawInternal(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	const tWaterPassDrawInternal orig = hkWaterReflectionViewDrawInternal.fOriginal.Load();
	if (!orig)
		return;

	VRPerf::ScopedTimer perfWater(VRPerf::WaterPasses);
	orig(ecx);
}

void __fastcall Hooks::dWaterRefractionViewDrawInternal(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	const tWaterPassDrawInternal orig = hkWaterRefractionViewDrawInternal.fOriginal.Load();
	if (!orig)
		return;

	VRPerf::ScopedTimer perfWater(VRPerf::WaterPasses);
	orig(ecx);
}

void __fastcall Hooks::dRenderView(void* ecx, void* /*edx*/, CViewSetup& setup, CViewSetup& hudViewSetup, int nClearFlags, int whatToDraw)
{
	HooksInternal::ScopedHookCall hookCall;
	const tRenderView orig = hkRenderView.fOriginal.Load();
	thread_local bool t_InRenderViewPass = false;
	if (t_InRenderViewPass)
	{
		// Nested RenderView (e.g. RT_Camera / CCTV monitor / reflective pass inside an eye pass):
		// neutralize per-eye VR overrides so secondary camera views render with unmodified backbuffer/shadow/water state.
		if (m_VR)
		{
			ScopeRestore<int>  eyeGuard(m_VR->m_ActiveEyePass, 0);
			ScopeRestore<bool> shadowGuard(s_StereoShadow.allowDeferUnlock, false);
			ScopeRestore<bool> postGuard(HooksInternal::t_OverrideBackBufferForVRPost, false);
			ScopeRestore<bool> camScreenGuard(HooksInternal::s_UpdateCameraScreenOnEye1, false);
			if (orig)
				orig(ecx, setup, hudViewSetup, nClearFlags, whatToDraw);
		}
		else if (orig)
		{
			orig(ecx, setup, hudViewSetup, nClearFlags, whatToDraw);
		}
		return;
	}
	if (!hookCall.IsActive() || !m_Game || !m_VR || !m_Game->m_Initialized.load(std::memory_order_acquire) ||
	    !m_Game->m_EngineClient || !m_Game->m_MaterialSystem || !m_Game->m_VguiSurface)
	{
		if (orig)
			orig(ecx, setup, hudViewSetup, nClearFlags, whatToDraw);
		return;
	}

	if (!m_VR->m_IsVREnabled)
	{
		if (orig)
			orig(ecx, setup, hudViewSetup, nClearFlags, whatToDraw);
		return;
	}

	ScopeRestore<bool> reentrancyGuard(t_InRenderViewPass, true);

	thread_local static bool t_StackGuaranteeInstalled = false;
	if (!t_StackGuaranteeInstalled)
	{
		t_StackGuaranteeInstalled = true;
		CrashHandler::InstallThreadStackGuarantee();
	}

	struct RenderViewScopeGuard
	{
		VR* vr;
		explicit RenderViewScopeGuard(VR* v) : vr(v) { vr->m_InRenderView.store(true, std::memory_order_release); }
		~RenderViewScopeGuard() { vr->m_InRenderView.store(false, std::memory_order_release); }
		RenderViewScopeGuard(const RenderViewScopeGuard&) = delete;
		RenderViewScopeGuard& operator=(const RenderViewScopeGuard&) = delete;
	} renderViewGuard(m_VR);

	++HooksInternal::s_RenderFrameId;
	m_VR->m_LastRenderViewTickMs.store(GetTickCount64(), std::memory_order_relaxed);

	if (!m_VR->m_CreatedVRTextures)
	{
		const unsigned long long nowMs = GetTickCount64();
		if (s_RenderSession.lastCreateTexturesAttemptMs == 0ULL ||
		    (nowMs - s_RenderSession.lastCreateTexturesAttemptMs) >= 500ULL)
		{
			s_RenderSession.lastCreateTexturesAttemptMs = nowMs;
			m_VR->CreateVRTextures();
		}
		if (!m_VR->m_CreatedVRTextures || !m_VR->m_LeftEyeTexture || !m_VR->m_RightEyeTexture)
		{
			if (orig)
				orig(ecx, setup, hudViewSetup, nClearFlags, whatToDraw);
			return;
		}
	}
	s_RenderSession.lastCreateTexturesAttemptMs = 0ULL;

	{
		VRPerf::ScopedTimer perfMain(VRPerf::MainThreadUpdate);
		m_VR->MainThreadUpdate();
	}

	const bool cursorVisible = m_Game->m_VguiSurface->IsCursorVisible();
	const CViewSetup origSetup = setup;
	const CViewSetup origHudSetup = hudViewSetup;
	IMaterialSystem* matSystem = m_Game->m_MaterialSystem;

	struct ViewSetupRestoreGuard
	{
		CViewSetup& s;
		CViewSetup& hs;
		const CViewSetup& os;
		const CViewSetup& ohs;
		VR* vr;
		bool committed = false;
		~ViewSetupRestoreGuard()
		{
			vr->m_ActiveEyePass = 0;
			HooksInternal::s_UpdateCameraScreenOnEye1 = false;
			if (!committed)
			{
				s = os;
				hs = ohs;
			}
		}
	} viewGuard{ setup, hudViewSetup, origSetup, origHudSetup, m_VR };

	// Ensure IMatRenderContext::DepthRange is hooked cleanly without code patching.
	if (IMatRenderContext* initCtx = matSystem->GetRenderContext())
	{
		Hooks::EnsureDepthRangeHooked(initCtx);
		initCtx->Release();
	}

	// Reset cached level/render state if a transition occurred.
	if (HooksInternal::s_ResetRenderStatePending.exchange(false, std::memory_order_acq_rel))
		s_RenderSession.ResetOnTransition();

	const bool vrPostActive = ResolveAndSyncPostProcessingCvars(m_VR);

	const int playerIndex = m_Game->m_EngineClient->GetLocalPlayer();
	C_BasePlayer* localPlayer = (playerIndex > 0)
		? reinterpret_cast<C_BasePlayer*>(m_Game->GetClientEntity(playerIndex))
		: nullptr;

	const bool isMainMenuLevel = m_Game->m_EngineClient->IsLevelMainMenuBackground();
	const uint32_t hViewEntity = (localPlayer != nullptr &&
		SigScanner::IsPlausibleUserPtr(reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(localPlayer) + 0x1738u), sizeof(uint32_t)))
		? *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(localPlayer) + 0x1738)
		: SourceEntities::kInvalidEHandle;
	const bool hasViewEntity = (hViewEntity != SourceEntities::kInvalidEHandle);
	void* viewEnt = (hasViewEntity && m_Game->m_ClientEntityList)
		? m_Game->m_ClientEntityList->GetClientEntityFromHandle(static_cast<int>(hViewEntity))
		: nullptr;
	const char* viewEntNetName = viewEnt ? HooksInternal::GetClientEntityNetworkName(viewEnt) : nullptr;
	// point_viewproxy (C_INFRAViewProxy / CPlayerViewProxy, used by the Chapter 3 raft ride with ignoreangle=1)
	// echoes the player's own SetViewAngles back into origSetup.angles every frame. Feeding origSetup.angles
	// back into m_RotationOffset.y creates a 90 Hz positive feedback spin loop.
	const bool isViewProxy = (viewEntNetName != nullptr) &&
		HooksInternal::ContainsCaseInsensitive(viewEntNetName, "ViewProxy");
	const bool in3DViewControlMenu = isMainMenuLevel && !m_Game->m_EngineClient->Con_IsVisible();
	const bool wasIn3DMenu = m_VR->m_In3DViewControlMenu;
	m_VR->m_In3DViewControlMenu = in3DViewControlMenu;

	Vector originDelta{ 0.0f, 0.0f, 0.0f };
	float originJump = 0.0f;
	if (s_RenderSession.hasLastOrigSetupOrigin)
	{
		originDelta = origSetup.origin - s_RenderSession.lastOrigSetupOrigin;
		originJump = VRMath::IsFiniteVec(originDelta) ? VectorLength(originDelta) : 0.0f;
	}
	s_RenderSession.lastOrigSetupOrigin = origSetup.origin;
	s_RenderSession.hasLastOrigSetupOrigin = true;

	const bool inGameViewEntity = hasViewEntity && !in3DViewControlMenu;
	m_VR->m_InGameViewEntity = inGameViewEntity;
	if (inGameViewEntity)
	{
		m_VR->m_ComputerViewOrigin = origSetup.origin;
		m_VR->m_ComputerViewAngles = QAngle(origSetup.angles.x, origSetup.angles.y, origSetup.angles.z);
		m_VR->m_ComputerViewFov = origSetup.fov;
	}

	bool menuAnchorChanged = false;
	if (isMainMenuLevel)
	{
		const auto nowAnchor = std::chrono::steady_clock::now();
		if (!s_RenderSession.wasMainMenuLevel)
		{
			s_RenderSession.menuAnchorTime = nowAnchor;
			s_RenderSession.menuFramesSinceEntry = 0;
		}
		++s_RenderSession.menuFramesSinceEntry;
		const float sinceAnchor = std::chrono::duration<float>(nowAnchor - s_RenderSession.menuAnchorTime).count();
		const bool settling = (sinceAnchor < 2.0f) || (s_RenderSession.menuFramesSinceEntry < 90);
		const Vector anchorDelta = origSetup.origin - m_VR->m_MenuAnchorOrigin;
		if (!s_RenderSession.wasMainMenuLevel || (settling && VectorLength(anchorDelta) > 10.0f))
		{
			m_VR->m_MenuAnchorOrigin = origSetup.origin;
			m_VR->m_MenuAnchorYaw = origSetup.angles.y;
			menuAnchorChanged = true;
		}
	}
	s_RenderSession.wasMainMenuLevel = isMainMenuLevel;

	void* vehicleEnt = (!in3DViewControlMenu && !isMainMenuLevel)
		? HooksInternal::GetLocalPlayerVehicleEntity(m_Game, localPlayer)
		: nullptr;
	const bool inIntroChair = (!in3DViewControlMenu && HooksInternal::IsLocalPlayerInIntroChair(m_Game, localPlayer));
	const bool inVehicle = (vehicleEnt != nullptr);
	const uint32_t hMoveParent = (localPlayer != nullptr &&
	    SigScanner::IsPlausibleUserPtr(reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(localPlayer) + 0x3F8u), sizeof(uint32_t)))
		? *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(localPlayer) + 0x3F8)
		: SourceEntities::kInvalidEHandle;
	void* moveParentEnt = (!in3DViewControlMenu && !isMainMenuLevel && hMoveParent != SourceEntities::kInvalidEHandle && m_Game->m_ClientEntityList)
		? m_Game->m_ClientEntityList->GetClientEntityFromHandle(static_cast<int>(hMoveParent))
		: nullptr;
	void* trackRotEnt = (!inGameViewEntity && !inIntroChair)
		? (vehicleEnt ? vehicleEnt : moveParentEnt)
		: nullptr;

	const bool modeOrAnchorRecenter = (wasIn3DMenu != in3DViewControlMenu) || (in3DViewControlMenu && menuAnchorChanged);
	const bool teleportJumpRecenter = (!in3DViewControlMenu && !inGameViewEntity && !s_RenderSession.wasInViewEntity &&
	                                   !inVehicle && !s_RenderSession.wasInVehicle && originJump > 150.0f);
	if (modeOrAnchorRecenter || teleportJumpRecenter)
		s_RenderSession.pendingAutoRecenter = true;
	if (teleportJumpRecenter)
		s_RenderSession.pendingResetCrouchBaseline = true;

	const bool hmdPoseValid = m_VR->m_Poses[vr::k_unTrackedDeviceIndex_Hmd].bPoseIsValid;
	const bool wasInViewEntityPrev = s_RenderSession.wasInViewEntity;
	const bool wasInVehiclePrev = s_RenderSession.wasInVehicle;
	bool didRecenter = false;
	if (hmdPoseValid)
	{
		if (!m_VR->m_HasCenteredHMD || s_RenderSession.pendingAutoRecenter)
		{
			const bool snapYaw = in3DViewControlMenu || !isViewProxy;
			const float targetYaw = in3DViewControlMenu ? m_VR->m_MenuAnchorYaw : origSetup.angles.y;
			m_VR->ApplyAutoRecenter(snapYaw, targetYaw);
			m_VR->m_HasCenteredHMD = true;
			didRecenter = true;
			s_RenderSession.pendingAutoRecenter = false;
			s_RenderSession.realCrouchViewComp = 0.0f;
			if (inGameViewEntity)
				s_RenderSession.prevViewEntityYaw = origSetup.angles.y;
			if (s_RenderSession.pendingResetCrouchBaseline)
			{
				m_VR->ResetRealCrouchBaseline();
				s_RenderSession.pendingResetCrouchBaseline = false;
			}
		}
		else if (!in3DViewControlMenu && inGameViewEntity)
		{
			if (!s_RenderSession.wasInViewEntity)
			{
				m_VR->ApplyAutoRecenter(!isViewProxy, origSetup.angles.y);
				didRecenter = true;
			}
			else if (!isViewProxy)
			{
				const float deltaYaw = VRMath::WrapAngle180(origSetup.angles.y - s_RenderSession.prevViewEntityYaw);
				if (std::fabs(deltaYaw) > 0.001f)
					m_VR->RotateYawAroundHmd(deltaYaw);
			}
			s_RenderSession.prevViewEntityYaw = origSetup.angles.y;
		}
		else if (!in3DViewControlMenu && s_RenderSession.wasInViewEntity && !inGameViewEntity)
		{
			m_VR->ApplyAutoRecenter(false, 0.0f);
			didRecenter = true;
		}
		else if (!in3DViewControlMenu && inVehicle && !s_RenderSession.wasInVehicle)
		{
			m_VR->ApplyAutoRecenter(!inIntroChair, origSetup.angles.y);
			didRecenter = true;
		}
		else if (!in3DViewControlMenu && s_RenderSession.wasInVehicle && !inVehicle)
		{
			m_VR->ApplyAutoRecenter(false, 0.0f);
			didRecenter = true;
		}

		// Smoothly rotate VR reference yaw with driveable vehicles (CINFRABoat raft) or rotating moveParents.
		if (trackRotEnt)
		{
			float curEntYaw = 0.0f;
			if (HooksInternal::GetClientEntityWorldYaw(m_Game, trackRotEnt, curEntYaw))
			{
				if (trackRotEnt == s_RenderSession.prevTrackRotEnt && !didRecenter)
				{
					const float deltaYaw = VRMath::WrapAngle180(curEntYaw - s_RenderSession.prevTrackRotYaw);
					if (std::fabs(deltaYaw) > 0.001f && std::fabs(deltaYaw) < 45.0f)
						m_VR->RotateYawAroundHmd(deltaYaw);
				}
				s_RenderSession.prevTrackRotEnt = trackRotEnt;
				s_RenderSession.prevTrackRotYaw = curEntYaw;
			}
		}
		else
		{
			s_RenderSession.prevTrackRotEnt = nullptr;
		}
		s_RenderSession.wasInViewEntity = inGameViewEntity;
		s_RenderSession.wasInVehicle = inVehicle;
	}

	const bool hasMoveParent = (hMoveParent != SourceEntities::kInvalidEHandle);
	const uint8_t moveType = (localPlayer != nullptr &&
	    SigScanner::IsPlausibleUserPtr(
	        reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(localPlayer) + SourceEntities::kClientEntityMoveTypeOffset),
	        sizeof(uint8_t)))
		? *reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(localPlayer) + SourceEntities::kClientEntityMoveTypeOffset)
		: 0u;
	const bool onLadder = (moveType == 9u);
	const bool inPausedOrMenu = cursorVisible ||
		(m_Game->m_EngineClient->IsInGame() && m_Game->m_EngineClient->IsPaused());
	const bool roomscaleSyncAllowed =
		m_VR->m_RoomscaleActive && hmdPoseValid &&
		(localPlayer != nullptr) && !in3DViewControlMenu && !isMainMenuLevel &&
		!inGameViewEntity && !wasInViewEntityPrev && !inVehicle && !wasInVehiclePrev && !inIntroChair &&
		!hasMoveParent && !onLadder && !m_VR->IsCalibrationUiActive() && !inPausedOrMenu &&
		(originJump <= 40.0f);
	m_VR->m_RoomscaleSyncAllowed = roomscaleSyncAllowed;

	if (roomscaleSyncAllowed && !didRecenter && m_VR->m_RoomscaleCmdActive && m_VR->m_VRScale > 1.0f)
	{
		const float errX = m_VR->m_HmdPosRelative.x;
		const float errY = m_VR->m_HmdPosRelative.y;
		const float errLen = std::hypot(errX, errY);
		if (errLen > 0.05f)
		{
			const float dirX = errX / errLen;
			const float dirY = errY / errLen;
			const float hullAlongErr = originDelta.x * dirX + originDelta.y * dirY;
			if (hullAlongErr > 0.0f)
			{
				const float vStickAlong = std::max(0.0f, m_VR->m_RoomscaleStickVelXY.x * dirX + m_VR->m_RoomscaleStickVelXY.y * dirY);
				const float vRoomAlong  = std::max(0.0f, m_VR->m_RoomscalePullVelXY.x * dirX + m_VR->m_RoomscalePullVelXY.y * dirY);
				const float denom = vStickAlong + vRoomAlong;
				const float roomFrac = (denom > 1.0f) ? (vRoomAlong / denom) : 0.0f;
				const float absorb = std::clamp(hullAlongErr * roomFrac, 0.0f, errLen);
				if (absorb > 0.001f)
				{
					Vector deltaTracker(dirX * (absorb / m_VR->m_VRScale), dirY * (absorb / m_VR->m_VRScale), 0.0f);
					VectorPivotXY(deltaTracker, { 0.0f, 0.0f, 0.0f }, -m_VR->m_RotationOffset.y);
					m_VR->m_Center.x += deltaTracker.x;
					m_VR->m_Center.y += deltaTracker.y;
					m_VR->UpdateTracking();
				}
			}
		}
	}
	else if (!roomscaleSyncAllowed || didRecenter)
	{
		m_VR->m_RoomscaleCmdActive = false;
		m_VR->m_RoomscalePullVelXY = { 0.0f, 0.0f, 0.0f };
	}

	LARGE_INTEGER nowQpc{};
	QueryPerformanceCounter(&nowQpc);
	float frameDt = 1.0f / 90.0f;
	if (s_RenderSession.headClipFreq.QuadPart == 0)
		QueryPerformanceFrequency(&s_RenderSession.headClipFreq);
	if (s_RenderSession.lastHeadClipQpc.QuadPart != 0 && s_RenderSession.headClipFreq.QuadPart > 0)
	{
		const double elapsedSec = static_cast<double>(nowQpc.QuadPart - s_RenderSession.lastHeadClipQpc.QuadPart) / static_cast<double>(s_RenderSession.headClipFreq.QuadPart);
		if (elapsedSec > 0.0)
			frameDt = static_cast<float>(std::min(elapsedSec, 0.05));
	}
	s_RenderSession.lastHeadClipQpc = nowQpc;

	hudViewSetup.width = m_VR->m_RenderWidth;
	hudViewSetup.height = m_VR->m_RenderHeight;
	hudViewSetup.fov = m_VR->m_Fov;
	hudViewSetup.m_flAspectRatio = m_VR->m_Aspect;

	Vector bodyEyePosUncomp{};
	if (in3DViewControlMenu)
	{
		m_VR->m_MenuViewOrigin = origSetup.origin;
		m_VR->m_MenuViewAngles = QAngle(origSetup.angles.x, origSetup.angles.y, origSetup.angles.z);
		m_VR->m_MenuViewFov = origSetup.fov;
		m_Game->m_EngineClient->SetViewAngles(m_VR->m_MenuViewAngles);
	}
	else if (m_VR->m_InGameComputerActive && inGameViewEntity && !isViewProxy)
	{
		m_Game->m_EngineClient->SetViewAngles(m_VR->m_ComputerViewAngles);
	}
	const Vector position = ComputeAdjustedSetupOrigin(
		m_Game, m_VR, localPlayer, setup.origin,
		in3DViewControlMenu, isMainMenuLevel, inGameViewEntity,
		inIntroChair, onLadder, hasMoveParent, frameDt,
		s_RenderSession.realCrouchViewComp, bodyEyePosUncomp);

	m_VR->m_SetupOrigin = position;

	if (isMainMenuLevel || !localPlayer)
	{
		HooksInternal::s_LastUseServerEntIndex = -1;
		m_VR->m_PhoneEquipped = false;
		VRHands::ResetVisualHandPhysics();
	}
	else if (!in3DViewControlMenu)
	{
		VRPerf::ScopedTimer perfHands(VRPerf::HandPhysics);
		VRHands::UpdateVisualHandPhysics(m_Game, m_VR, position);
		VRGrab::UpdateHeldObjectFingerCollision(m_Game, m_VR);
	}

	const Vector hmdAngle = m_VR->GetViewAngle();
	if (!cursorVisible && !in3DViewControlMenu)
	{
		QAngle inGameAngle(hmdAngle.x, hmdAngle.y, hmdAngle.z);
		inGameAngle = HooksInternal::ConvertWorldAnglesForPlayerMoveParent(m_Game, localPlayer, inGameAngle);
		m_Game->m_EngineClient->SetViewAngles(inGameAngle);
	}

	setup.x = 0;
	setup.y = 0;
	setup.width = m_VR->m_RenderWidth;
	setup.height = m_VR->m_RenderHeight;
	setup.fov = m_VR->m_Fov;
	setup.fovViewmodel = m_VR->m_Fov;
	setup.m_flAspectRatio = m_VR->m_Aspect;
	// 3.0 Source units (~6.9 cm at VRScale=43.2): stays inside HMD housing clearance for hands/tools
	// while providing +50% 24-bit depth precision over 2.0 to reduce distant water-edge / decal Z-fighting.
	setup.zNear = 3.0f;
	setup.zNearViewmodel = 3.0f;
	if (setup.zFar > setup.zNear)
		setup.zFarViewmodel = setup.zFar;
	setup.angles = hmdAngle;

	const Vector hmdWorldCenter = m_VR->GetViewOrigin(position);
	float headClipTarget = 0.0f;
	if (!in3DViewControlMenu && !isMainMenuLevel && !inGameViewEntity && !inVehicle && localPlayer != nullptr && m_Game->m_EngineTrace)
	{
		headClipTarget = ComputeHeadClipTargetFade(m_Game, m_VR, localPlayer, bodyEyePosUncomp, position, hmdWorldCenter);
	}
	if (isMainMenuLevel || localPlayer == nullptr)
		s_RenderSession.headClipFade = 0.0f;
	else
		s_RenderSession.headClipFade = AdvanceHeadClipFade(s_RenderSession.headClipFade, headClipTarget, frameDt);

	const float headClipFade = s_RenderSession.headClipFade;
	const bool fullyBlackHeadClip = (headClipFade >= 0.996f);

	{
		const Vector audioOrigin = (headClipTarget >= 0.5f) ? position : hmdWorldCenter;
		const AudioState_t vrAudioState = BuildVRAudioState(m_Game, localPlayer, audioOrigin, hmdAngle);
		m_Game->m_EngineClient->SetAudioState(vrAudioState);
		VRAudio::UpdateListenerPose(audioOrigin, QAngle(hmdAngle.x, hmdAngle.y, hmdAngle.z), m_VR->m_IsVREnabled, m_Game);
	}

	const bool activeGameplay = !in3DViewControlMenu && !isMainMenuLevel &&
		localPlayer != nullptr && m_Game->m_EngineClient->IsInGame();
	if (activeGameplay)
	{
		const QAngle eyeQAngle(hmdAngle.x, hmdAngle.y, hmdAngle.z);
		VRCameraFlash::UpdateFrame(hmdWorldCenter, eyeQAngle);
		VRInventory::UpdateFrame(hmdWorldCenter, eyeQAngle);
	}
	else if (s_RenderSession.wasActiveGameplay)
	{
		VRInventory::Reset();
		VRCameraFlash::Reset();
		VRHands::ResetFlashlightGripAnim();
	}
	s_RenderSession.wasActiveGameplay = activeGameplay;

	void* vm0Rend = nullptr;
	void* vm1Rend = nullptr;
	bool isBareRightHand = m_VR->m_RightHandEmpty;
	if (!in3DViewControlMenu && !isMainMenuLevel && localPlayer && m_Game->m_BaseClient)
	{
		typedef void* (__thiscall* tGetViewModel)(void* thisptr, int index);
		typedef void* (__thiscall* tClientGetOwningWeapon)(void* thisptr);
		SigScanner::ClientRanges().Update(m_Game->m_BaseClient);
		const auto cliSnap = SigScanner::ClientRanges().ReadSnapshot();
		auto fnGetViewModel          = reinterpret_cast<tGetViewModel>(m_Game->m_BaseClient + Offsets::ClientRva::GetViewModel);
		auto fnClientGetOwningWeapon = reinterpret_cast<tClientGetOwningWeapon>(m_Game->m_BaseClient + Offsets::ClientRva::GetOwningWeapon);
		const bool canGetVm = cliSnap.IsCode(reinterpret_cast<const void*>(fnGetViewModel));
		void* vm0 = canGetVm ? fnGetViewModel(localPlayer, 0) : nullptr;
		void* vm1 = canGetVm ? fnGetViewModel(localPlayer, 1) : nullptr;
		if (SigScanner::IsPlausibleUserPtr(vm0, sizeof(uintptr_t)))
		{
			vm0Rend = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(vm0) + 4u);
			void* clientWeapon = cliSnap.IsCode(reinterpret_cast<const void*>(fnClientGetOwningWeapon))
				? fnClientGetOwningWeapon(vm0)
				: nullptr;
			const HooksInternal::ClientVm0WeaponInfo wInfo =
				HooksInternal::ClassifyClientVm0Weapon(m_Game->m_BaseClient, clientWeapon);
			m_VR->m_RightHandEmpty = wInfo.isEmptyHands;
			m_VR->m_PhoneEquipped  = wInfo.isPhone;
			if (wInfo.isEmptyHands)
				isBareRightHand = true;
			else if (wInfo.isCamera || wInfo.isPhone)
				isBareRightHand = false;
			else
				isBareRightHand = m_VR->m_RightHandEmpty;
		}
		if (SigScanner::IsPlausibleUserPtr(vm1, sizeof(uintptr_t)))
		{
			vm1Rend = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(vm1) + 4u);
		}
	}
	VRHands::PublishMainThreadViewModelState(m_VR, vm0Rend, vm1Rend, isBareRightHand);

	const bool resetHandMatCheck = HooksInternal::s_ResetHandMatPending.exchange(false, std::memory_order_acq_rel);
	HooksInternal::SyncAndPrePinViewModelMaterialsOnMainThread(matSystem, m_VR->m_PhoneEquipped, resetHandMatCheck);

	const bool updateCameraScreenOnLeftEye = (!m_VR->m_RightHandEmpty && !m_VR->m_PhoneEquipped && !in3DViewControlMenu && !isMainMenuLevel && !fullyBlackHeadClip);
	HooksInternal::s_UpdateCameraScreenOnEye1 = (hkDrawViewModels.isEnabled && HooksInternal::s_CameraCopySkipPatch.IsApplied() && updateCameraScreenOnLeftEye);

	CViewSetup leftEyeView = setup;
	CViewSetup rightEyeView = setup;
	leftEyeView.origin = m_VR->GetViewOriginLeft(position);
	rightEyeView.origin = m_VR->GetViewOriginRight(position);

	// Prepare capped VR eye size for selective GetBackBufferDimensions override when VRPostProcessing is enabled.
	const int maxEyeCap = std::clamp(static_cast<int>(m_VR->m_MaxEyeResolution.load(std::memory_order_relaxed)), 1280, 4096);
	HooksInternal::t_VRPostWidth  = std::clamp(static_cast<int>(m_VR->m_RenderWidth), 256, maxEyeCap);
	HooksInternal::t_VRPostHeight = std::clamp(static_cast<int>(m_VR->m_RenderHeight), 256, maxEyeCap);

	// Stage stereo shadow-depth reuse & water MSAA target capture for this frame.
	m_VR->m_StereoCenterViewOrigin = hmdWorldCenter;
	EnsureWaterMsaaTargetsCaptured(matSystem, m_VR);
	s_StereoWater.BeginFrame(HooksInternal::s_RenderFrameId);

	struct StereoShadowLockGuard
	{
		explicit StereoShadowLockGuard(bool allowDefer) noexcept
		{
			s_StereoShadow.Reset();
			s_StereoShadow.allowDeferUnlock = allowDefer;
		}
		~StereoShadowLockGuard() noexcept
		{
			const bool needUnlock = s_StereoShadow.unlockDeferred && (s_StereoShadow.deferredShadowMgr != nullptr);
			void* const mgr = s_StereoShadow.deferredShadowMgr;
			s_StereoShadow.Reset();
			if (needUnlock)
			{
				if (const tUnlockAllShadowDepthTextures origUnlock = Hooks::hkUnlockAllShadowDepthTextures.fOriginal.Load())
					origUnlock(mgr);
			}
		}
		StereoShadowLockGuard(const StereoShadowLockGuard&) = delete;
		StereoShadowLockGuard& operator=(const StereoShadowLockGuard&) = delete;
	} stereoShadowGuard(!fullyBlackHeadClip &&
	                    hkComputeShadowDepthTextures.isEnabled &&
	                    hkUnlockAllShadowDepthTextures.isEnabled);

	VRScreenFadeState screenFade{};
	{
		VRPerf::ScopedTimer perfEye1(VRPerf::Eye1RenderView);
		RenderSingleEyePass(
			ecx, leftEyeView, hudViewSetup, nClearFlags, whatToDraw, 1, m_VR->m_LeftEyeTexture,
			fullyBlackHeadClip, vrPostActive, activeGameplay, inPausedOrMenu, headClipFade, screenFade);
	}

	HooksInternal::s_UpdateCameraScreenOnEye1 = false;

	{
		VRPerf::ScopedTimer perfEye2(VRPerf::Eye2RenderView);
		RenderSingleEyePass(
			ecx, rightEyeView, hudViewSetup, nClearFlags, (whatToDraw & ~2) | 4, 2, m_VR->m_RightEyeTexture,
			fullyBlackHeadClip, vrPostActive, activeGameplay, inPausedOrMenu, headClipFade, screenFade);
	}
	VRInventory::BeginEyeRender(0);
	m_VR->m_ActiveEyePass = 0;

	setup = origSetup;
	hudViewSetup = origHudSetup;
	viewGuard.committed = true;

	const bool show2DMenuOverlay = m_Game->m_EngineClient->Con_IsVisible() || m_VR->Is2DSubMenuVisible();
	IMatRenderContext* rndrContext = matSystem->GetRenderContext();
	if (rndrContext)
	{
		rndrContext->SetRenderTarget(nullptr);
		if (origSetup.width > 0 && origSetup.height > 0)
		{
			rndrContext->Viewport(origSetup.x, origSetup.y, origSetup.width, origSetup.height);
		}
		if (show2DMenuOverlay)
		{
			rndrContext->ClearColor4ub(12, 15, 20, 255);
			rndrContext->ClearBuffers(true, true, true);
		}
		rndrContext->Release();
	}

	m_VR->m_RenderedNewFrame.store(true, std::memory_order_release);
	m_VR->PushRenderedFrame();
	VRPerf::MaybeLogSummary(GetTickCount64());
}

void Hooks::InstallTextureDownloadHook(ITexture* pTex)
{
	if (!pTex || HooksInternal::g_HooksShuttingDown.load(std::memory_order_acquire))
		return;

	std::lock_guard<std::mutex> lock(HooksInternal::s_TextureDownloadMutex);
	if (hkTextureDownload.pTarget != nullptr ||
	    HooksInternal::g_HooksShuttingDown.load(std::memory_order_acquire))
		return;

	if (!SigScanner::IsReadableMemoryRange(pTex, sizeof(void*)))
		return;
	void** vtable = *reinterpret_cast<void***>(pTex);
	if (!vtable || !SigScanner::IsReadableMemoryRange(vtable, 0x38u))
		return;
	void* pDownload = vtable[0x34 / sizeof(void*)];
	if (!pDownload || !SigScanner::IsReadableMemoryRange(pDownload, 6u))
		return;

	const uint8_t* pBytes = reinterpret_cast<const uint8_t*>(pDownload);
	if (pBytes[0] == 0x55 && pBytes[1] == 0x8B && pBytes[2] == 0xEC &&
	    pBytes[3] == 0x56 && pBytes[4] == 0x8B && pBytes[5] == 0xF1)
	{
		if (hkTextureDownload.createHook(pDownload, &dTextureDownload))
		{
			if (!hkTextureDownload.enableHook())
				hkTextureDownload.removeHook();
		}
	}
}

void __fastcall Hooks::dTextureDownload(void* ecx, void* /*edx*/, void* pRect, int nAdditionalCreationFlags)
{
	HooksInternal::ScopedHookCall hookCall;
	const tTextureDownload orig = hkTextureDownload.fOriginal.Load();
	if (!orig)
		return;

	if (hookCall.IsActive() && m_VR)
	{
		int targetId = VR::Texture_None;
		if (ecx == m_VR->m_LeftEyeTexture)
			targetId = VR::Texture_LeftEye;
		else if (ecx == m_VR->m_RightEyeTexture)
			targetId = VR::Texture_RightEye;
		else if (ecx == m_VR->m_BlankTexture)
			targetId = VR::Texture_Blank;
		else if (ecx == m_VR->m_SubtitlesTexture)
			targetId = VR::Texture_Subtitles;

		if (targetId != VR::Texture_None)
		{
			ScopedMaterialSystemLock matLock(m_Game ? m_Game->m_MaterialSystem : nullptr);

			const int prevId = m_VR->m_CreatingTextureID.load(std::memory_order_acquire);
			struct CreatingIdGuard
			{
				VR* vr;
				int prev;
				~CreatingIdGuard() { vr->m_CreatingTextureID.store(prev, std::memory_order_release); }
			} guard{ m_VR, prevId };

			m_VR->m_CreatingTextureID.store(targetId, std::memory_order_release);
			orig(ecx, pRect, nAdditionalCreationFlags);
			return;
		}
	}

	orig(ecx, pRect, nAdditionalCreationFlags);
}
