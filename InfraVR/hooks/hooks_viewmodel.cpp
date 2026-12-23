#include "hooks_internal.h"

#include "../engine/cvar.h"
#include "../engine/game.h"
#include "../engine/offsets.h"
#include "../engine/sigscanner.h"
#include "../engine/source_materials.h"
#include "../vr/vr_session.h"
#include "../hands/vr_hands.h"
#include "../gameplay/vr_grab.h"
#include "../gameplay/vr_inventory.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace
{
	struct StudioLodDataLocal
	{
		void*       m_pMeshData;
		float       m_SwitchPoint;
		int         numMaterials;
		IMaterial** ppMaterials;
		int*        pMaterialFlags;
		int*        m_pHWMorphDecalBoneRemap;
		int         m_nDecalBoneCount;
		uint32_t    _pad;
	};
	static_assert(sizeof(StudioLodDataLocal) == 32, "studioloddata_t size mismatch");

	struct StudioHWDataLocal
	{
		int                 m_RootLOD;
		int                 m_NumLODs;
		StudioLodDataLocal* m_pLODs;
		int                 m_NumStudioMeshes;
		uint32_t            m_Reserved[4];
	};

	struct DrawModelStateLocal
	{
		void*              m_pStudioHdr;
		StudioHWDataLocal* m_pStudioHWData;
		void*              m_pRenderable;
		const matrix3x4_t* m_pModelToWorld;
		void*              m_decals;
		int                m_drawFlags;
		int                m_lod;
	};

	PinnedMaterialSlot s_BlackInteriorMat;
	PinnedMaterialSlot s_NoDrawMat;
	std::atomic<IMaterial*> s_PinnedBlackInteriorMat{ nullptr };
	std::atomic<IMaterial*> s_PinnedNoDrawMat{ nullptr };
	std::atomic<void*>      s_CachedModelRender{ nullptr };
	IMaterial* s_PrevBlackMat        = nullptr;
	IMaterial* s_PrevNoDrawMat       = nullptr;
	IMaterial* s_FailedBlackMat      = nullptr;
	IMaterial* s_FailedNoDrawMat     = nullptr;
	unsigned long long s_RetryBlackMs  = 0ULL;
	unsigned long long s_RetryNoDrawMs = 0ULL;

	void DrawHandInteriorBlackPass(
		void* modelRenderThis,
		void* ctx,
		void* state,
		const ModelRenderInfo_t& info,
		void* pCustomBoneToWorld,
		Game* game,
		VR* vr,
		bool alreadyFlipped)
	{
		const tDrawModelExecute origDme = Hooks::hkDrawModelExecute.fOriginal.Load();
		if (!vr || !vr->m_IsVREnabled || !game || !game->m_MaterialSystem ||
		    !modelRenderThis || !ctx || !state || !pCustomBoneToWorld || !origDme)
		{
			return;
		}

		if ((info.flags & 0x48000000) != 0)
			return;

		IMaterial* blackMat  = s_PinnedBlackInteriorMat.load(std::memory_order_acquire);
		IMaterial* noDrawMat = s_PinnedNoDrawMat.load(std::memory_order_acquire);
		if (!blackMat || !noDrawMat)
			return;

		const auto* srcState = reinterpret_cast<const DrawModelStateLocal*>(state);
		const StudioHWDataLocal* srcHW = srcState->m_pStudioHWData;
		if (!srcHW || !srcHW->m_pLODs || srcHW->m_NumLODs <= 0 || srcHW->m_NumLODs > 8)
			return;

		static DrawModelStateLocal      s_InteriorState[64]{};
		static StudioHWDataLocal        s_InteriorHWData[64]{};
		static StudioLodDataLocal       s_InteriorLODs[64][8]{};
		static IMaterial*               s_InteriorMats[64][8][32]{};
		static std::atomic<uint32_t>    s_InteriorRingCounter{ 0u };

		const uint32_t slot = s_InteriorRingCounter.fetch_add(1u, std::memory_order_relaxed) & 63u;
		DrawModelStateLocal& dstState = s_InteriorState[slot];
		StudioHWDataLocal& dstHW = s_InteriorHWData[slot];
		dstState = *srcState;
		dstHW = *srcHW;
		dstState.m_pStudioHWData = &dstHW;
		dstHW.m_pLODs = s_InteriorLODs[slot];

		bool foundHandMat = false;
		const int numLODs = srcHW->m_NumLODs;
		for (int l = 0; l < numLODs; ++l)
		{
			const StudioLodDataLocal& srcLod = srcHW->m_pLODs[l];
			StudioLodDataLocal& dstLod = s_InteriorLODs[slot][l];
			dstLod = srcLod;
			if (srcLod.numMaterials > 0 && srcLod.numMaterials <= 32 && srcLod.ppMaterials != nullptr)
			{
				for (int m = 0; m < srcLod.numMaterials; ++m)
				{
					IMaterial* origMat = srcLod.ppMaterials[m];
					const char* matName = origMat ? origMat->GetName() : nullptr;
					if (HooksInternal::ContainsCaseInsensitive(matName, "player_hands"))
					{
						s_InteriorMats[slot][l][m] = blackMat;
						foundHandMat = true;
					}
					else
					{
						s_InteriorMats[slot][l][m] = noDrawMat;
					}
				}
				dstLod.ppMaterials = s_InteriorMats[slot][l];
			}
		}

		if (!foundHandMat)
			return;

		const HooksInternal::tFlipCullMode fnFlipCullMode = HooksInternal::ResolveFlipCullMode(ctx);
		if (!fnFlipCullMode)
			return;

		if (!alreadyFlipped)
			fnFlipCullMode(ctx);
		origDme(modelRenderThis, ctx, &dstState, info, pCustomBoneToWorld);
		if (!alreadyFlipped)
			fnFlipCullMode(ctx);
	}
}

namespace HooksInternal
{
	void SyncAndPrePinViewModelMaterialsOnMainThread(IMaterialSystem* matSys, bool phoneEquipped, bool resetHandMatCheck)
	{
		if (!matSys)
			return;

		VRHands::SyncViewModelMaterialFlags(matSys, phoneEquipped, resetHandMatCheck);

		IMaterial* blackMat  = s_BlackInteriorMat.Get(matSys, "vr/hand_interior_black", "Model textures");
		IMaterial* noDrawMat = s_NoDrawMat.Get(matSys, "vr/hand_nodraw", "Model textures");
		const unsigned long long nowMs = GetTickCount64();

		const bool blackInBackoff = !resetHandMatCheck && blackMat && (blackMat == s_FailedBlackMat) &&
			(nowMs - s_RetryBlackMs) < 1000ULL;
		const bool noDrawInBackoff = !resetHandMatCheck && noDrawMat && (noDrawMat == s_FailedNoDrawMat) &&
			(nowMs - s_RetryNoDrawMs) < 1000ULL;

		const bool blackChanged  = (blackMat != s_PrevBlackMat);
		const bool noDrawChanged = (noDrawMat != s_PrevNoDrawMat);
		const bool needNoDrawSet = (noDrawMat != nullptr) && !noDrawInBackoff && (resetHandMatCheck || noDrawChanged);
		const bool needBlackSet  = (blackMat != nullptr) && !blackInBackoff && (resetHandMatCheck || blackChanged);

		bool noDrawReady = (noDrawMat != nullptr) && (noDrawMat == s_PrevNoDrawMat) && !needNoDrawSet;
		bool blackReady  = (blackMat != nullptr) && (blackMat == s_PrevBlackMat) && !needBlackSet;
		if (needNoDrawSet || needBlackSet)
		{
			ScopedMaterialSystemLock matLock(matSys);
			if (matLock.IsLocked())
			{
				if (needNoDrawSet)
				{
					noDrawReady = SafeSetMaterialVarFlag(noDrawMat, MATERIAL_VAR_NO_DRAW, true);
					if (!noDrawReady)
					{
						s_FailedNoDrawMat = noDrawMat;
						s_RetryNoDrawMs = nowMs;
					}
					else
					{
						s_FailedNoDrawMat = nullptr;
						s_RetryNoDrawMs = 0ULL;
					}
				}
				if (needBlackSet)
				{
					const bool okNoDraw = SafeSetMaterialVarFlag(blackMat, MATERIAL_VAR_NO_DRAW, false);
					const bool okNoCull = SafeSetMaterialVarFlag(blackMat, MATERIAL_VAR_NOCULL, false);
					blackReady = okNoDraw && okNoCull;
					if (!blackReady)
					{
						s_FailedBlackMat = blackMat;
						s_RetryBlackMs = nowMs;
					}
					else
					{
						s_FailedBlackMat = nullptr;
						s_RetryBlackMs = 0ULL;
					}
				}
			}
			else
			{
				if (needNoDrawSet) { s_FailedNoDrawMat = noDrawMat; s_RetryNoDrawMs = nowMs; }
				if (needBlackSet)  { s_FailedBlackMat  = blackMat;  s_RetryBlackMs  = nowMs; }
			}
		}

		s_PinnedBlackInteriorMat.store(blackReady ? blackMat : nullptr, std::memory_order_release);
		s_PinnedNoDrawMat.store(noDrawReady ? noDrawMat : nullptr, std::memory_order_release);

		s_PrevBlackMat  = blackReady ? blackMat : nullptr;
		s_PrevNoDrawMat = noDrawReady ? noDrawMat : nullptr;
	}

	void ResetPinnedViewModelMaterials()
	{
		s_PinnedBlackInteriorMat.store(nullptr, std::memory_order_release);
		s_PinnedNoDrawMat.store(nullptr, std::memory_order_release);
		s_CachedModelRender.store(nullptr, std::memory_order_release);
		s_PrevBlackMat    = nullptr;
		s_PrevNoDrawMat   = nullptr;
		s_FailedBlackMat  = nullptr;
		s_FailedNoDrawMat = nullptr;
		s_RetryBlackMs    = 0ULL;
		s_RetryNoDrawMs   = 0ULL;
	}
}

void __fastcall Hooks::dDrawViewModels(void* ecx, void* /*edx*/, CViewSetup& viewViewmodel, bool drawViewmodel)
{
	HooksInternal::ScopedHookCall hookCall;
	const tDrawViewModels orig = hkDrawViewModels.fOriginal.Load();
	if (!hookCall.IsActive() || !m_VR || !m_VR->m_IsVREnabled)
	{
		if (orig)
			orig(ecx, viewViewmodel, drawViewmodel);
		return;
	}

	if (m_VR->m_ActiveEyePass == 1 && HooksInternal::s_UpdateCameraScreenOnEye1 &&
	    m_Game && m_Game->m_BaseClient && m_Game->m_MaterialSystem)
	{
		HooksInternal::s_UpdateCameraScreenOnEye1 = false;

		void* pCamRTMgr = nullptr;
		SigScanner::ClientRanges().Update(m_Game->m_BaseClient);
		const void* camRtMgrAddr = reinterpret_cast<const void*>(m_Game->m_BaseClient + Offsets::ClientRva::CameraRTManagerGlobal);
		if (SigScanner::ClientRanges().IsReadable(camRtMgrAddr, sizeof(void*), true))
			pCamRTMgr = *reinterpret_cast<void* const*>(camRtMgrAddr);
		ITexture* pCamTex = nullptr;
		if (SigScanner::IsPlausibleUserPtr(pCamRTMgr, 0x20u))
			pCamTex = *reinterpret_cast<ITexture* const*>(reinterpret_cast<const uint8_t*>(pCamRTMgr) + 0x1Cu);
		if (pCamTex)
		{
			float targetAspect = 0.0f;
			using tGetAspectRatioInfo = const void* (__thiscall*)(void* thisptr);
			static SigScanner::VtableSlotCache<> s_AspectCache;
			if (auto fnAspect = s_AspectCache.Resolve<tGetAspectRatioInfo>(m_Game->m_MaterialSystem, 35u))
			{
				const void* pAspectInfo = fnAspect(m_Game->m_MaterialSystem);
				if (SigScanner::IsPlausibleUserPtr(pAspectInfo, 8u))
					targetAspect = *reinterpret_cast<const float*>(reinterpret_cast<const uint8_t*>(pAspectInfo) + 4);
			}
			if (!std::isfinite(targetAspect) || targetAspect < 0.25f || targetAspect > 8.0f)
			{
				int bbW = 0, bbH = 0;
				m_Game->m_MaterialSystem->GetBackBufferDimensions(bbW, bbH);
				targetAspect = (bbW > 0 && bbH > 0) ? (static_cast<float>(bbW) / static_cast<float>(bbH)) : (16.0f / 9.0f);
			}

			const int eyeW = (viewViewmodel.width > 0) ? viewViewmodel.width : static_cast<int>(m_VR->m_RenderWidth);
			const int eyeH = (viewViewmodel.height > 0) ? viewViewmodel.height : static_cast<int>(m_VR->m_RenderHeight);
			const float tanX = (m_VR->m_TanHalfFovX > 0.1f && std::isfinite(m_VR->m_TanHalfFovX)) ? m_VR->m_TanHalfFovX : 1.0f;
			const float tanY = (m_VR->m_TanHalfFovY > 0.1f && std::isfinite(m_VR->m_TanHalfFovY)) ? m_VR->m_TanHalfFovY : 1.0f;

			if (eyeW > 0 && eyeH > 0)
			{
				constexpr float kCameraWideTanHalfFovY = 0.76f;
				const float zoom = VRMath::ClampFinite(m_VR->m_CameraZoomFactor, 1.0f, 3.0f, 1.0f);
				const float effTanHalfFovY = kCameraWideTanHalfFovY / zoom;
				float fracY = effTanHalfFovY / tanY;
				float fracX = (effTanHalfFovY * targetAspect) / tanX;
				const float maxFrac = (fracX > fracY) ? fracX : fracY;
				if (std::isfinite(maxFrac) && maxFrac > 1.0f)
				{
					fracX /= maxFrac;
					fracY /= maxFrac;
				}
				fracX = VRMath::ClampFinite(fracX, 0.05f, 1.0f, 1.0f);
				fracY = VRMath::ClampFinite(fracY, 0.05f, 1.0f, 1.0f);

				Rect_t srcRect{};
				srcRect.width  = std::clamp(static_cast<int>(std::lround(static_cast<float>(eyeW) * fracX)), 1, eyeW);
				srcRect.height = std::clamp(static_cast<int>(std::lround(static_cast<float>(eyeH) * fracY)), 1, eyeH);
				srcRect.x      = viewViewmodel.x + (eyeW - srcRect.width) / 2;
				srcRect.y      = viewViewmodel.y + (eyeH - srcRect.height) / 2;

				const int dstW = pCamTex->GetActualWidth();
				const int dstH = pCamTex->GetActualHeight();
				Rect_t dstRect = { 0, 0, dstW, dstH };
				Rect_t* pDstRect = (dstW > 0 && dstH > 0) ? &dstRect : nullptr;

				IMatRenderContext* ctx = m_Game->m_MaterialSystem->GetRenderContext();
				if (ctx)
				{
					Hooks::EnsureDepthRangeHooked(ctx);
					typedef void(__thiscall* tCopyRTToTexEx)(void* thisptr, ITexture* pTexture, int nRenderTargetID, Rect_t* pSrcRect, Rect_t* pDstRect);
					static SigScanner::VtableSlotCache<> s_CopyRtCache;
					if (auto fnCopyRt = s_CopyRtCache.Resolve<tCopyRTToTexEx>(ctx, 113u))
						fnCopyRt(ctx, pCamTex, 0, &srcRect, pDstRect);
					ctx->Release();
				}
			}
		}
	}

	const bool isMainMenuLevel = (m_Game && m_Game->m_EngineClient)
		? m_Game->m_EngineClient->IsLevelMainMenuBackground()
		: false;
	const bool enableVmDepth = m_VR->m_IsVREnabled && !m_VR->m_In3DViewControlMenu && !isMainMenuLevel;

	ScopeRestore<bool> depthGuard(HooksInternal::t_ForceFullViewmodelDepth, enableVmDepth);
	{
		// Binary-verified (client.dll CViewRender::DrawViewModels @ 0x1019897E):
		// Source overwrites viewmodel.m_flAspectRatio with engine->GetScreenAspectRatio(w, h),
		// which returns w/h unless ConVar r_aspectratio > 0. On non-square VR eye targets
		// (e.g. 3006x3584 -> 0.839 while eye m_flAspectRatio is ~1.00), that squashes viewmodels
		// vertically relative to the world depth buffer and screen-space overlays (flashlight
		// battery LED ring, lens glow, camera flash glare). Scope r_aspectratio = m_VR->m_Aspect
		// around DrawViewModels so world, viewmodels, and overlays share one exact projection.
		static VRCvar::RawConVarView* s_AspectRatioVar = nullptr;
		if (!s_AspectRatioVar && VRCvar::IsAvailable())
			s_AspectRatioVar = VRCvar::FindVar("r_aspectratio");

		const float targetVmAspect =
			(std::isfinite(m_VR->m_Aspect) && m_VR->m_Aspect > 0.1f && m_VR->m_Aspect < 10.0f)
			? m_VR->m_Aspect
			: 0.0f;

		struct ScopedViewModelAspectGuard
		{
			VRCvar::RawConVarView* var = nullptr;
			float   origFloat = 0.0f;
			int32_t origInt   = 0;
			bool    active    = false;

			ScopedViewModelAspectGuard(VRCvar::RawConVarView* v, float newAspect) noexcept
			{
				if (!v || VRCvar::g_ShuttingDown.load(std::memory_order_acquire) ||
				    !std::isfinite(newAspect) || newAspect <= 0.1f)
				{
					return;
				}
				origFloat = VRCvar::ReadFloatDirect(v, 0.0f);
				origInt   = VRCvar::ReadIntDirect(v, 0);
				if (VRCvar::WriteRawFloatAndInt(v, newAspect, static_cast<int>(newAspect)))
				{
					var = v;
					active = true;
				}
			}

			~ScopedViewModelAspectGuard() noexcept
			{
				if (active && var)
					VRCvar::WriteRawFloatAndInt(var, origFloat, origInt);
			}

			ScopedViewModelAspectGuard(const ScopedViewModelAspectGuard&) = delete;
			ScopedViewModelAspectGuard& operator=(const ScopedViewModelAspectGuard&) = delete;
		};

		const bool isRealVrEyeVmPass = (m_VR->m_ActiveEyePass != 0) && drawViewmodel;
		const int vmW = (viewViewmodel.width > 0) ? viewViewmodel.width : static_cast<int>(m_VR->m_RenderWidth);
		const int vmH = (viewViewmodel.height > 0) ? viewViewmodel.height : static_cast<int>(m_VR->m_RenderHeight);
		const float fallbackPixelAspect = (vmW > 0 && vmH > 0) ? (static_cast<float>(vmW) / static_cast<float>(vmH)) : 1.0f;

		ScopedViewModelAspectGuard vmAspectGuard(isRealVrEyeVmPass ? s_AspectRatioVar : nullptr, targetVmAspect);
		if (isRealVrEyeVmPass)
			m_VR->m_ViewModelAspect = vmAspectGuard.active ? targetVmAspect : fallbackPixelAspect;
		if (orig)
			orig(ecx, viewViewmodel, drawViewmodel);
	}

	// Fallback when both hand viewmodels are frustum-culled (e.g., looking straight down at the waist belt):
	// ensure 3D belt world models still render on every real eye pass without flickering.
	if (enableVmDepth && drawViewmodel && m_VR->m_ActiveEyePass != 0 &&
	    m_Game && m_Game->m_MaterialSystem)
	{
		void* modelRender = s_CachedModelRender.load(std::memory_order_acquire);
		if (!modelRender)
		{
			modelRender = m_Game->GetInterface("engine.dll", "VEngineModel016");
			if (modelRender)
				s_CachedModelRender.store(modelRender, std::memory_order_release);
		}
		if (modelRender)
		{
			if (const tDrawModelExecute origDme = hkDrawModelExecute.fOriginal.Load())
			{
				if (IMatRenderContext* invCtx = m_Game->m_MaterialSystem->GetRenderContext())
				{
					VRInventory::OnDrawViewModelsComplete(modelRender, invCtx, drawViewmodel, origDme);
					invCtx->Release();
				}
			}
		}
	}
}

void __fastcall Hooks::dCalcViewModelView(void* ecx, void* /*edx*/, const Vector& eyePosition, const QAngle& eyeAngles)
{
	HooksInternal::ScopedHookCall hookCall;
	if (const tCalcViewModelView orig = hkCalcViewModelView.fOriginal.Load())
		orig(ecx, eyePosition, eyeAngles);

	if (!hookCall.IsActive() || !m_VR || !m_VR->m_IsVREnabled || !ecx || !m_Game || !m_Game->m_BaseClient || !m_Game->m_MaterialSystem || !m_Game->m_EngineClient)
		return;

	typedef void*(__thiscall* tGetViewModel)(void* thisptr, int index);
	typedef void(__thiscall* tSetLocalOrigin)(void* thisptr, const Vector& origin);
	typedef void(__thiscall* tSetLocalAngles)(void* thisptr, const QAngle& angles);
	typedef void(__thiscall* tClientSetWeaponModel)(void* thisptr, const char* modelname, void* weapon);
	typedef void(__thiscall* tClientRemoveEffects)(void* thisptr, int nEffects);
	typedef void*(__thiscall* tClientGetOwningWeapon)(void* thisptr);
	typedef void(__thiscall* tClientUpdateVisibility)(void* thisptr);
	typedef void(__thiscall* tClientSendVmMatchingSeq)(void* thisptr, int seq);

	auto fnGetViewModel          = reinterpret_cast<tGetViewModel>(m_Game->m_BaseClient + Offsets::ClientRva::GetViewModel);
	auto fnSetLocalOrigin        = reinterpret_cast<tSetLocalOrigin>(m_Game->m_BaseClient + Offsets::ClientRva::SetLocalOrigin);
	auto fnSetLocalAngles        = reinterpret_cast<tSetLocalAngles>(m_Game->m_BaseClient + Offsets::ClientRva::SetLocalAngles);
	auto fnClientSetWeaponModel  = reinterpret_cast<tClientSetWeaponModel>(m_Game->m_BaseClient + Offsets::ClientRva::SetWeaponModel);
	auto fnClientRemoveEffects   = reinterpret_cast<tClientRemoveEffects>(m_Game->m_BaseClient + Offsets::ClientRva::RemoveEffects);
	auto fnClientGetOwningWeapon = reinterpret_cast<tClientGetOwningWeapon>(m_Game->m_BaseClient + Offsets::ClientRva::GetOwningWeapon);
	auto fnClientUpdateVis       = reinterpret_cast<tClientUpdateVisibility>(m_Game->m_BaseClient + Offsets::ClientRva::UpdateVisibility);

	static uintptr_t s_CachedSendSeqBase = 0u;
	static tClientSendVmMatchingSeq s_CachedSendSeqFn = nullptr;
	if (s_CachedSendSeqBase != m_Game->m_BaseClient)
	{
		s_CachedSendSeqBase = m_Game->m_BaseClient;
		s_CachedSendSeqFn = nullptr;
		const uint8_t* pSendSeq = reinterpret_cast<const uint8_t*>(m_Game->m_BaseClient + Offsets::ClientRva::SendViewModelMatchingSeq);
		if (SigScanner::IsReadableMemoryRange(pSendSeq, 8u) &&
		    pSendSeq[0] == 0x55 && pSendSeq[1] == 0x8B && pSendSeq[2] == 0xEC &&
		    pSendSeq[3] == 0x8B && pSendSeq[4] == 0x45 && pSendSeq[5] == 0x08 &&
		    pSendSeq[6] == 0x56 && pSendSeq[7] == 0x50)
		{
			s_CachedSendSeqFn = reinterpret_cast<tClientSendVmMatchingSeq>(m_Game->m_BaseClient + Offsets::ClientRva::SendViewModelMatchingSeq);
		}
	}
	const tClientSendVmMatchingSeq fnClientSendVmMatchingSeq = s_CachedSendSeqFn;

	Vector primaryPos, fwd0, right0, up0;
	QAngle primaryAng;
	VRGrab::GetGimbalFreeControllerBasis(m_VR, m_VR->m_LeftHanded, eyePosition, primaryPos, fwd0, right0, up0, primaryAng);

	Vector secondaryPos, fwd1, right1, up1;
	QAngle secondaryAng;
	VRGrab::GetGimbalFreeControllerBasis(m_VR, !m_VR->m_LeftHanded, eyePosition, secondaryPos, fwd1, right1, up1, secondaryAng);

	const bool inMainMenu = m_VR->m_In3DViewControlMenu || m_Game->m_EngineClient->IsLevelMainMenuBackground();
	const float sideSign = m_VR->m_LeftHanded ? -1.0f : 1.0f;

	static void* s_LastValidatedVm0 = nullptr;
	void* vm0 = fnGetViewModel(ecx, 0);
	const bool vm0Writable = (vm0 != nullptr && !inMainMenu) &&
		(vm0 == s_LastValidatedVm0 ||
		 (SigScanner::IsWritableMemoryRange(vm0, 0xCF8u) && ((s_LastValidatedVm0 = vm0) != nullptr)));
	if (vm0Writable)
	{
		void* clientWeapon = fnClientGetOwningWeapon(vm0);
		const HooksInternal::ClientVm0WeaponInfo wInfo =
			HooksInternal::ClassifyClientVm0Weapon(m_Game->m_BaseClient, clientWeapon);
		const uintptr_t clientHandsVtable = m_Game->m_BaseClient + Offsets::ClientRva::HandsWeaponVtable;
		const uintptr_t weaponVtable = wInfo.vtable;
		const bool isClientEmptyHands = wInfo.isEmptyHands;
		const bool isPhoneEquipped = wInfo.isPhone;
		m_VR->m_RightHandEmpty = isClientEmptyHands;
		m_VR->m_PhoneEquipped = isPhoneEquipped;

		if (isClientEmptyHands)
		{
			int targetModelIdx = -1;
			const char* targetBareHandMdl = SelectBareHandModel(&targetModelIdx);

			if (clientWeapon && weaponVtable == clientHandsVtable)
			{
				HooksInternal::PatchWeaponViewModelString(clientWeapon, 0x4D4u, targetBareHandMdl);
				if (SigScanner::IsPlausibleUserPtr(reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(clientWeapon) + 0xE8u), sizeof(uint32_t)) &&
				    (*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(clientWeapon) + 0xE8) & 0x20u) != 0u)
					fnClientRemoveEffects(clientWeapon, 0x20);
			}

			if (*reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(vm0) + 0x68) == nullptr ||
			    (targetModelIdx != -1 && *reinterpret_cast<int16_t*>(reinterpret_cast<uintptr_t>(vm0) + 0x350) != static_cast<int16_t>(targetModelIdx)))
			{
				fnClientSetWeaponModel(vm0, targetBareHandMdl, clientWeapon);
			}

			*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(vm0) + 0x370) = 1;
			*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(vm0) + 0xE0) &= ~1u;
			if ((*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(vm0) + 0xE8) & 0x20u) != 0u)
			{
				fnClientRemoveEffects(vm0, 0x20);
			}
			else if (*reinterpret_cast<uint16_t*>(reinterpret_cast<uintptr_t>(vm0) + 0x3D4) == 0xFFFFu)
			{
				fnClientUpdateVis(vm0);
			}
			if (fnClientSendVmMatchingSeq && *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(vm0) + 0xCF4) != 0)
			{
				fnClientSendVmMatchingSeq(vm0, 0);
			}
		}
		else if (clientWeapon && weaponVtable)
		{
			SigScanner::ClientRanges().Update(m_Game->m_BaseClient);
			const auto cliSnap = SigScanner::ClientRanges().ReadSnapshot();
			if (cliSnap.IsReadable(reinterpret_cast<const void*>(weaponVtable + 0x4D4u), sizeof(void*)))
			{
				auto fnClientWeaponGetViewModel = *reinterpret_cast<char*(__thiscall**)(void*, int)>(weaponVtable + 0x4D4);
				if (fnClientWeaponGetViewModel &&
				    cliSnap.IsCode(reinterpret_cast<const void*>(fnClientWeaponGetViewModel)) &&
				    m_Game->m_ModelInfo)
				{
					const char* weaponVmMdl = fnClientWeaponGetViewModel(clientWeapon, 0);
					if (weaponVmMdl && weaponVmMdl[0] != '\0')
					{
						const int expectedIdx = m_Game->m_ModelInfo->GetModelIndex(weaponVmMdl);
						if (expectedIdx != -1 && *reinterpret_cast<int16_t*>(reinterpret_cast<uintptr_t>(vm0) + 0x350) != static_cast<int16_t>(expectedIdx))
						{
							fnClientSetWeaponModel(vm0, weaponVmMdl, clientWeapon);
						}
					}
				}
			}
			HooksInternal::ResetWeaponViewModelSequenceIfNeeded(
				vm0, 0xCF4u, wInfo.isCamera, isPhoneEquipped, fnClientSendVmMatchingSeq);
		}

		// Mirror lateral VM0 grip offset in LeftHanded mode (shared constants from VRMath).
		Vector targetOrigin0 = primaryPos + (fwd0 * VRMath::kVm0ShiftFwd) + (right0 * (VRMath::kVm0ShiftRight * sideSign)) + (up0 * VRMath::kVm0ShiftUp);
		if (isPhoneEquipped)
		{
			VRHands::ApplyEquippedPhoneTilt(targetOrigin0, fwd0, right0, up0, &primaryAng, m_VR->m_LeftHanded);
		}
		else if (!isClientEmptyHands)
		{
			const float camShiftUnits = 0.01f * m_VR->GetSafeVRScale();
			targetOrigin0 = targetOrigin0 + (up0 * camShiftUnits) - (fwd0 * camShiftUnits);
		}
		Vector visOrigin0 = targetOrigin0;
		QAngle visAngles0 = primaryAng;
		VRHands::GetVisualViewModelTransform(m_VR, true, eyePosition, targetOrigin0, primaryAng, visOrigin0, visAngles0);
		fnSetLocalAngles(vm0, visAngles0);
		fnSetLocalOrigin(vm0, visOrigin0);
	}
	else
	{
		m_VR->m_PhoneEquipped = false;
	}

	static void* s_LastValidatedVm1 = nullptr;
	void* vm1 = fnGetViewModel(ecx, 1);
	const bool vm1Writable = (vm1 != nullptr && !inMainMenu) &&
		(vm1 == s_LastValidatedVm1 ||
		 (SigScanner::IsWritableMemoryRange(vm1, 0x3D8u) && ((s_LastValidatedVm1 = vm1) != nullptr)));
	if (vm1Writable)
	{
		const char* targetVm1Mdl = HooksInternal::SelectVm1HandModel(
			m_Game->m_ModelInfo, m_VR->m_FlashlightEquipped, m_VR->m_HasSuperFlashlight);
		const int targetIdx1 = m_Game->m_ModelInfo ? m_Game->m_ModelInfo->GetModelIndex(targetVm1Mdl) : -1;
		if (*reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(vm1) + 0x68) == nullptr ||
		    (targetIdx1 != -1 && *reinterpret_cast<int16_t*>(reinterpret_cast<uintptr_t>(vm1) + 0x350) != static_cast<int16_t>(targetIdx1)))
		{
			fnClientSetWeaponModel(vm1, targetVm1Mdl, fnClientGetOwningWeapon(vm1));
		}

		*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(vm1) + 0x370) = 1;
		*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(vm1) + 0xE0) &= ~1u;
		if ((*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(vm1) + 0xE8) & 0x20u) != 0u)
		{
			fnClientRemoveEffects(vm1, 0x20);
		}
		else if (*reinterpret_cast<uint16_t*>(reinterpret_cast<uintptr_t>(vm1) + 0x3D4) == 0xFFFFu)
		{
			fnClientUpdateVis(vm1);
		}

		// Mirror lateral VM1 offset in LeftHanded mode (shared constants from VRMath).
		const Vector targetOrigin1 = secondaryPos + (fwd1 * VRMath::kVm1ShiftFwd) + (right1 * (VRMath::kVm1ShiftRight * sideSign)) + (up1 * VRMath::kVm1ShiftUp);
		Vector visOrigin1 = targetOrigin1;
		QAngle visAngles1 = secondaryAng;
		VRHands::GetVisualViewModelTransform(m_VR, false, eyePosition, targetOrigin1, secondaryAng, visOrigin1, visAngles1);
		fnSetLocalAngles(vm1, visAngles1);
		fnSetLocalOrigin(vm1, visOrigin1);
	}
}

void Hooks::dDrawModelExecute(void* ecx, void* /*edx*/, void* ctx, void* state, const ModelRenderInfo_t& info, void* pCustomBoneToWorld)
{
	HooksInternal::ScopedHookCall hookCall;
	const tDrawModelExecute orig = hkDrawModelExecute.fOriginal.Load();
	if (!hookCall.IsActive() || !m_VR || !m_VR->m_IsVREnabled)
	{
		if (orig)
			orig(ecx, ctx, state, info, pCustomBoneToWorld);
		return;
	}

	if (ecx && !s_CachedModelRender.load(std::memory_order_relaxed))
		s_CachedModelRender.store(ecx, std::memory_order_release);

	// O(1) fast path for 99.8% of DrawModelExecute calls (scene props, chairs, walls, shadows):
	// skip GetModelName() and string compares completely when pRenderable is neither local viewmodel.
	if (!VRHands::IsPublishedViewModelRenderableOrUnknown(info.pRenderable))
	{
		if (orig)
			orig(ecx, ctx, state, info, pCustomBoneToWorld);
		return;
	}

	const char* modelName = (info.pModel && m_Game && m_Game->m_ModelInfo)
		? m_Game->m_ModelInfo->GetModelName(const_cast<model_t*>(info.pModel))
		: nullptr;
	const bool drawInvNow = VRInventory::ShouldDrawWorldModelsNow(modelName, info);

	VRHands::ViewModelLensInfo lensInfo{};
	if (pCustomBoneToWorld && VRHands::ApplyViewModelHandRig(
	        m_VR, m_Game, state, info, static_cast<matrix3x4_t*>(pCustomBoneToWorld), nullptr, &lensInfo, modelName))
	{
		const HooksInternal::tFlipCullMode fnFlipCullMode = lensInfo.flipCull
			? HooksInternal::ResolveFlipCullMode(ctx)
			: nullptr;
		if (fnFlipCullMode)
			fnFlipCullMode(ctx);
		if (orig)
			orig(ecx, ctx, state, info, pCustomBoneToWorld);
		if (fnFlipCullMode)
			fnFlipCullMode(ctx);
		DrawHandInteriorBlackPass(ecx, ctx, state, info, pCustomBoneToWorld, m_Game, m_VR, fnFlipCullMode != nullptr);
		if (drawInvNow && orig)
			VRInventory::DrawWorldModelsInDME(
				ecx, ctx, state, info, static_cast<matrix3x4_t*>(pCustomBoneToWorld), orig);
		return;
	}

	if (!lensInfo.suppressStandardDraw && orig)
		orig(ecx, ctx, state, info, pCustomBoneToWorld);
	if (drawInvNow && orig)
		VRInventory::DrawWorldModelsInDME(
			ecx, ctx, state, info, static_cast<matrix3x4_t*>(pCustomBoneToWorld), orig);
}

namespace
{
	bool QueryRenderableWorldMatrix(void* renderable, matrix3x4_t& outVmToWorld)
	{
		if (!renderable)
			return false;
		using tGetRenderOrigin = const Vector& (__thiscall*)(void*);
		using tGetRenderAngles = const QAngle& (__thiscall*)(void*);
		static SigScanner::VtableSlotCache<> s_RenderOrigCache;
		static SigScanner::VtableSlotCache<> s_RenderAngCache;
		auto fnOrig = s_RenderOrigCache.Resolve<tGetRenderOrigin>(renderable, 1u);
		auto fnAng  = s_RenderAngCache.Resolve<tGetRenderAngles>(renderable, 2u);
		if (!fnOrig || !fnAng)
			return false;
		const Vector vmPos = fnOrig(renderable);
		const QAngle vmAng = fnAng(renderable);
		if (!VRMath::IsFiniteVec(vmPos) ||
		    !std::isfinite(vmAng.x) || !std::isfinite(vmAng.y) || !std::isfinite(vmAng.z))
			return false;
		VRMath::AngleMatrix(vmAng, outVmToWorld);
		outVmToWorld[0][3] = vmPos.x;
		outVmToWorld[1][3] = vmPos.y;
		outVmToWorld[2][3] = vmPos.z;
		return VRMath::IsFiniteMatrix3x4(outVmToWorld);
	}
}

bool __fastcall Hooks::dBaseAnimatingGetAttachmentAngles(void* ecx, void* /*edx*/, int number, Vector& origin, QAngle& angles)
{
	HooksInternal::ScopedHookCall hookCall;
	const tBaseAnimatingGetAttachmentAngles orig = hkBaseAnimatingGetAttachmentAngles.fOriginal.Load();
	if (!orig)
		return false;

	const bool ok = orig(ecx, number, origin, angles);
	if (!ok || !hookCall.IsActive() || !m_VR || !m_VR->m_IsVREnabled || !m_VR->m_LeftHanded)
		return ok;

	if ((number != 1 && number != 2) || !ecx ||
	    reinterpret_cast<uintptr_t>(ecx) != VRHands::GetPublishedVm0Renderable())
	{
		return ok;
	}

	matrix3x4_t vmToWorld{};
	if (!QueryRenderableWorldMatrix(ecx, vmToWorld))
		return ok;

	const int otherNum = (number == 1) ? 2 : 1;
	Vector otherPos{};
	QAngle otherAng{};
	if (!orig(ecx, otherNum, otherPos, otherAng))
		return ok;

	const Vector& llPos = (number == 1) ? origin : otherPos;
	const QAngle& llAng = (number == 1) ? angles : otherAng;
	const Vector& urPos = (number == 1) ? otherPos : origin;

	matrix3x4_t llWorld{};
	VRMath::AngleMatrix(llAng, llWorld);
	llWorld[0][3] = llPos.x;
	llWorld[1][3] = llPos.y;
	llWorld[2][3] = llPos.z;

	matrix3x4_t mirroredWorld{};
	if (VRMath::MirrorViewModelScreenAttachment(vmToWorld, llWorld, urPos, number == 1, mirroredWorld))
	{
		origin = Vector(mirroredWorld[0][3], mirroredWorld[1][3], mirroredWorld[2][3]);
		VRMath::MatrixAngles(mirroredWorld, angles);
	}
	return ok;
}

bool __fastcall Hooks::dBaseAnimatingGetAttachmentMatrix(void* ecx, void* /*edx*/, int number, matrix3x4_t& matrix)
{
	HooksInternal::ScopedHookCall hookCall;
	const tBaseAnimatingGetAttachmentMatrix orig = hkBaseAnimatingGetAttachmentMatrix.fOriginal.Load();
	if (!orig)
		return false;

	const bool ok = orig(ecx, number, matrix);
	if (!ok || !hookCall.IsActive() || !m_VR || !m_VR->m_IsVREnabled || !m_VR->m_LeftHanded)
		return ok;

	if ((number != 1 && number != 2) || !ecx ||
	    reinterpret_cast<uintptr_t>(ecx) != VRHands::GetPublishedVm0Renderable())
	{
		return ok;
	}

	matrix3x4_t vmToWorld{};
	if (!QueryRenderableWorldMatrix(ecx, vmToWorld))
		return ok;

	const int otherNum = (number == 1) ? 2 : 1;
	matrix3x4_t otherMat{};
	if (!orig(ecx, otherNum, otherMat))
		return ok;

	const matrix3x4_t& llWorld = (number == 1) ? matrix : otherMat;
	const matrix3x4_t& urWorld = (number == 1) ? otherMat : matrix;
	const Vector urPos(urWorld[0][3], urWorld[1][3], urWorld[2][3]);

	matrix3x4_t mirroredWorld{};
	if (VRMath::MirrorViewModelScreenAttachment(vmToWorld, llWorld, urPos, number == 1, mirroredWorld))
		matrix = mirroredWorld;
	return ok;
}

void __cdecl Hooks::dFormatViewModelAttachment(void* player, Vector& pos, bool bInverse)
{
	HooksInternal::ScopedHookCall hookCall;
	// In VR, viewmodels render with the exact same FOV as the eye world projection (setup.fov ==
	// setup.fovViewmodel == m_VR->m_Fov). CViewRender::m_View[0].fovViewmodel still retains the
	// flatscreen ClientModeShared::GetViewModelFOV() (~54 deg), so letting FormatViewModelAttachment
	// scale attachments around the HMD eye warps mirrored LeftHanded C_VGuiScreen positions by ~2.6x
	// as a function of hand rotation. Making it a no-op in VR preserves exact 1:1 world coordinates.
	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled)
		return;
	if (const tFormatViewModelAttachment orig = hkFormatViewModelAttachment.fOriginal.Load())
		orig(player, pos, bInverse);
}
