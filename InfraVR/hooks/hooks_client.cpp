#include "hooks_internal.h"

#include "../core/log.h"
#include "../core/vr_math.h"
#include "../engine/game.h"
#include "../engine/sigscanner.h"
#include "../engine/source_materials.h"
#include "../render/d3d9_proxy.h"
#include "../vr/vr_session.h"
#include "../gameplay/vr_camera_flash.h"
#include "../gameplay/vr_grab.h"
#include "../hands/vr_hands.h"

#include <Windows.h>
#include <cmath>
#include <cstring>

namespace
{
	template <typename Fn>
	inline void InvokeCameraMethodWithVROverride(VR* vr, Fn&& fn, void* ecx)
	{
		if (!vr)
		{
			if (fn)
				fn(ecx);
			return;
		}
		ScopeRestore<bool> guardOverride(vr->m_OverrideEyeAngles, true);
		ScopeRestore<bool> guardUseLeft(vr->m_UseWithLeftHand, false);
		if (fn)
			fn(ecx);
	}
}

void __fastcall Hooks::dClientShutdown(void* ecx, void* /*edx*/)
{
	struct ScopedClientShutdownInFlight
	{
		ScopedClientShutdownInFlight() noexcept
		{
			HooksInternal::g_ClientShutdownInFlight.fetch_add(1, std::memory_order_acq_rel);
		}
		~ScopedClientShutdownInFlight() noexcept
		{
			HooksInternal::g_ClientShutdownInFlight.fetch_sub(1, std::memory_order_acq_rel);
		}
		ScopedClientShutdownInFlight(const ScopedClientShutdownInFlight&) = delete;
		ScopedClientShutdownInFlight& operator=(const ScopedClientShutdownInFlight&) = delete;
	} shutdownInFlightGuard;
	VRLog::Info("ClientShutdown: draining hooks and shutting down INFRA-VR.");
	const tClientShutdown orig = hkClientShutdown.fOriginal.Load();
	InfraVRStartup::PerformCleanShutdown();
	if (orig)
		orig(ecx);
}

void __fastcall Hooks::dLevelInitPreEntity(void* ecx, void* /*edx*/, const char* mapName)
{
	HooksInternal::ScopedHookCall hookCall;
	const tLevelInitPreEntity orig = hkLevelInitPreEntity.fOriginal.Load();
	if (!hookCall.IsActive())
	{
		if (orig)
			orig(ecx, mapName);
		return;
	}
	VRLog::Info("LevelInitPreEntity: '%s'.", mapName ? mapName : "(null)");
	HooksInternal::ResetLevelTransitionState(true);
	if (orig)
		orig(ecx, mapName);
}

void __fastcall Hooks::dLevelShutdown(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	const tLevelShutdown orig = hkLevelShutdown.fOriginal.Load();
	if (!hookCall.IsActive())
	{
		if (orig)
			orig(ecx);
		return;
	}
	VRLog::Info("LevelShutdown: resetting level-scoped state and pinned materials.");
	HooksInternal::ResetLevelTransitionState(true);
	if (orig)
		orig(ecx);
	PinnedMaterialSlot::ReleaseAllForLevelTransition();
	HooksInternal::ResetPinnedViewModelMaterials();
	HooksInternal::s_ResetHandMatPending.store(true, std::memory_order_release);
}

const char* Hooks::SelectBareHandModel(int* outModelIndex)
{
	return VRHands::SelectBareHandModel(m_Game, outModelIndex);
}

void Hooks::EnsureServerBareHandViewModel(void* pWeapon, void* pVm0)
{
	if (!m_Game || !m_Game->m_BaseServer)
		return;

	const uintptr_t baseSrv = m_Game->m_BaseServer;
	typedef void(__thiscall* tSetWeaponVisible)(void* thisptr, bool visible);
	typedef void(__thiscall* tRemoveEffects)(void* thisptr, int effects);
	typedef void(__thiscall* tResetSequenceInfo)(void* thisptr);

	SigScanner::ServerRanges().Update(baseSrv);
	const auto srvSnap = SigScanner::ServerRanges().ReadSnapshot();
	auto fnSetWeaponVisible  = reinterpret_cast<tSetWeaponVisible>(baseSrv + Offsets::ServerRva::SetWeaponVisible);
	auto fnRemoveEffects     = reinterpret_cast<tRemoveEffects>(baseSrv + Offsets::ServerRva::RemoveEffects);
	auto fnResetSequenceInfo = reinterpret_cast<tResetSequenceInfo>(baseSrv + Offsets::ServerRva::ResetSequenceInfo);

	const char* targetBareHandMdl = SelectBareHandModel();

	if (pWeapon)
	{
		HooksInternal::PatchWeaponViewModelString(pWeapon, 0x4F4u, targetBareHandMdl);
		if (srvSnap.IsCode(reinterpret_cast<const void*>(fnSetWeaponVisible)))
			fnSetWeaponVisible(pWeapon, true);
	}

	if (SigScanner::IsPlausibleUserPtr(pVm0, 0x4A4u))
	{
		if ((*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(pVm0) + 0xA8) & 0x20u) != 0u &&
		    srvSnap.IsCode(reinterpret_cast<const void*>(fnRemoveEffects)))
		{
			fnRemoveEffects(pVm0, 0x20);
		}
		const char* vm0Mdl = *reinterpret_cast<const char**>(reinterpret_cast<uintptr_t>(pVm0) + 0xAC);
		if (!vm0Mdl || _stricmp(vm0Mdl, targetBareHandMdl) != 0 || *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(pVm0) + 0x4A0) == nullptr)
		{
			using tSetWeaponModel = void(__thiscall*)(void*, const char*, void*);
			if (auto fnSetWeaponModel = srvSnap.ResolveVtableFnByOffset<tSetWeaponModel>(pVm0, 0x3A8u))
			{
				fnSetWeaponModel(pVm0, targetBareHandMdl, pWeapon);
				if (srvSnap.IsCode(reinterpret_cast<const void*>(fnResetSequenceInfo)))
					fnResetSequenceInfo(pVm0);
			}
		}
		if (*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pVm0) + 0x3C0) != 0)
		{
			using tSendVmMatchingSeq = void(__thiscall*)(void*, int);
			if (auto fnSendVmMatchingSeq = srvSnap.ResolveVtableFnByOffset<tSendVmMatchingSeq>(pVm0, 0x3A4u))
				fnSendVmMatchingSeq(pVm0, 0);
		}
	}
}

Vector* Hooks::dEyePosition(void* ecx, void* /*edx*/, Vector* eyePos)
{
	HooksInternal::ScopedHookCall hookCall;
	const tEyePosition orig = hkEyePosition.fOriginal.Load();
	Vector* result = orig ? orig(ecx, eyePos) : eyePos;
	if (!hookCall.IsActive() || !m_VR || !m_Game || !m_Game->m_EngineClient || !result)
		return result;

	if (m_VR->m_OverrideEyeAngles)
	{
		const int localIndex = m_Game->m_EngineClient->GetLocalPlayer();
		const int index = EntityIndex ? EntityIndex(ecx) : -1;

		if (m_VR->m_IsVREnabled && localIndex > 0 && localIndex == index)
		{
			if (m_VR->m_InPickupUpdate)
			{
				*result = VRGrab::GetPickupShootPosition(m_VR);
			}
			else if (HooksInternal::s_HasCustomUseAngle)
			{
				const bool physicalLeft = m_VR->ResolvePhysicalHand(!m_VR->m_UseWithLeftHand);
				*result = physicalLeft ? m_VR->GetLeftPointerAbsPos() : m_VR->GetRightPointerAbsPos();
			}
			else
			{
				const bool useLeft = m_VR->ResolvePhysicalHand(!m_VR->m_UseWithLeftHand);
				*result = useLeft ? m_VR->GetLeftControllerAbsPos() : m_VR->GetRightControllerAbsPos();
			}
		}
	}
	return result;
}

Vector* Hooks::dWeapon_ShootPosition(void* ecx, void* /*edx*/, Vector* eyePos)
{
	HooksInternal::ScopedHookCall hookCall;
	const tWeapon_ShootPosition orig = hkWeapon_ShootPosition.fOriginal.Load();
	Vector* result = orig ? orig(ecx, eyePos) : eyePos;
	if (!hookCall.IsActive() || !m_VR || !m_Game || !m_Game->m_EngineClient || !result)
		return result;

	const int localIndex = m_Game->m_EngineClient->GetLocalPlayer();
	const int index = EntityIndex ? EntityIndex(ecx) : -1;

	if (m_VR->m_IsVREnabled && localIndex > 0 && localIndex == index)
	{
		if (m_VR->m_InPickupUpdate)
		{
			*result = VRGrab::GetPickupShootPosition(m_VR);
		}
		else if (HooksInternal::s_HasCustomUseAngle)
		{
			const bool physicalLeft = m_VR->ResolvePhysicalHand(!m_VR->m_UseWithLeftHand);
			*result = physicalLeft ? m_VR->GetLeftPointerAbsPos() : m_VR->GetRightPointerAbsPos();
		}
		else if (m_VR->m_OverrideEyeAngles)
		{
			const bool useLeft = m_VR->ResolvePhysicalHand(!m_VR->m_UseWithLeftHand);
			*result = useLeft ? m_VR->GetLeftControllerAbsPos() : m_VR->GetRightControllerAbsPos();
		}
		else
		{
			*result = m_VR->ResolvePhysicalHand(true) ? m_VR->GetLeftControllerAbsPos() : m_VR->GetRightControllerAbsPos();
		}
	}

	return result;
}

QAngle& Hooks::dEyeAngles(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	static thread_local QAngle tl_FallbackEyeAng{ 0.0f, 0.0f, 0.0f };
	const tEyeAngles orig = hkEyeAngles.fOriginal.Load();
	if (!hookCall.IsActive())
		return orig ? orig(ecx) : tl_FallbackEyeAng;
	if (m_VR && m_Game && m_Game->m_EngineClient && m_VR->m_OverrideEyeAngles)
	{
		const int localIndex = m_Game->m_EngineClient->GetLocalPlayer();
		const int index = EntityIndex ? EntityIndex(ecx) : -1;

		if (m_VR->m_IsVREnabled && localIndex > 0 && localIndex == index)
		{
			if (HooksInternal::s_HasCustomUseAngle && !m_VR->m_InPickupUpdate)
			{
				return HooksInternal::s_CustomUseAngle;
			}
			if (m_VR->m_InPickupUpdate)
			{
				return VRGrab::GetPickupEyeAngles(m_VR);
			}
			const bool useLeft = m_VR->ResolvePhysicalHand(!m_VR->m_UseWithLeftHand);
			const QAngle& ctrlAng = useLeft ? m_VR->GetLeftControllerAbsAngleConst() : m_VR->GetRightControllerAbsAngleConst();
			return const_cast<QAngle&>(ctrlAng);
		}
	}

	return orig ? orig(ecx) : tl_FallbackEyeAng;
}

double __fastcall Hooks::dGetDefaultFOV(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	const tGetDefaultFOV orig = hkGetDefaultFOV.fOriginal.Load();
	if (!hookCall.IsActive() || !m_VR || !m_VR->m_IsVREnabled)
		return orig ? orig(ecx) : 90.0;
	if (m_VR->m_In3DViewControlMenu)
		return m_VR->m_MenuViewFov;
	if (HooksInternal::t_UseComputerFovForVGui && m_VR->m_ComputerViewFov > 1.0f)
		return m_VR->m_ComputerViewFov;
	return m_VR->m_Fov;
}

double __fastcall Hooks::dGetFOV(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	const tGetFOV orig = hkGetFOV.fOriginal.Load();
	if (!hookCall.IsActive() || !m_VR || !m_VR->m_IsVREnabled)
		return orig ? orig(ecx) : 90.0;
	if (m_VR->m_In3DViewControlMenu)
		return m_VR->m_MenuViewFov;
	if (HooksInternal::t_UseComputerFovForVGui && m_VR->m_ComputerViewFov > 1.0f)
		return m_VR->m_ComputerViewFov;
	return m_VR->m_Fov;
}

double __fastcall Hooks::dGetViewModelFOV(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	const tGetViewModelFOV orig = hkGetViewModelFOV.fOriginal.Load();
	if (!hookCall.IsActive() || !m_VR || !m_VR->m_IsVREnabled)
		return orig ? orig(ecx) : 90.0;
	return m_VR->m_Fov;
}

void __fastcall Hooks::dUpdateFlashlight(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	const tUpdateFlashlight orig = hkUpdateFlashlight.fOriginal.Load();
	if (!orig)
		return;
	if (!hookCall.IsActive() || !m_VR || !m_VR->m_IsVREnabled)
	{
		orig(ecx);
		return;
	}
	ScopeRestore<bool> guard(m_VR->m_OverrideFlashlightEyeAngles, true);
	orig(ecx);
}

QAngle& __fastcall Hooks::dClientEyeAngles(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	static thread_local QAngle tl_FallbackClientEyeAng{ 0.0f, 0.0f, 0.0f };
	const tClientEyeAngles orig = hkClientEyeAngles.fOriginal.Load();
	if (!hookCall.IsActive())
		return orig ? orig(ecx) : tl_FallbackClientEyeAng;
	if (m_VR && m_Game && m_Game->m_EngineClient && m_VR->m_IsVREnabled)
	{
		const int playerIndex = m_Game->m_EngineClient->GetLocalPlayer();
		C_BasePlayer* localPlayer = (playerIndex > 0)
			? reinterpret_cast<C_BasePlayer*>(m_Game->GetClientEntity(playerIndex))
			: nullptr;
		if (localPlayer && ecx == localPlayer)
		{
			if (m_VR->m_OverrideFlashlightEyeAngles)
			{
				const VRHands::ViewModelLensInfo lens = VRHands::GetViewModelLensSnapshot();
				if (lens.updated && VectorLength(lens.normal) > 0.01f)
				{
					thread_local QAngle s_FlashlightBeamAng{};
					s_FlashlightBeamAng = HooksInternal::DirToQAngle(lens.normal);
					return s_FlashlightBeamAng;
				}
				return m_VR->ResolvePhysicalHand(false) ? m_VR->GetLeftControllerAbsAngleConst() : m_VR->GetRightControllerAbsAngleConst();
			}
			if (m_VR->m_OverrideClientEyeAngles)
			{
				return m_VR->ResolvePhysicalHand(true) ? m_VR->GetLeftControllerAbsAngleConst() : m_VR->GetRightControllerAbsAngleConst();
			}
			if (m_VR->m_In3DViewControlMenu)
			{
				return m_VR->m_MenuViewAngles;
			}
			if (m_VR->m_InGameComputerActive && m_VR->m_InGameViewEntity)
			{
				return m_VR->m_ComputerViewAngles;
			}
		}
	}
	return orig ? orig(ecx) : tl_FallbackClientEyeAng;
}

Vector* __fastcall Hooks::dClientEyePosition(void* ecx, void* /*edx*/, Vector* eyePos)
{
	HooksInternal::ScopedHookCall hookCall;
	const tClientEyePosition orig = hkClientEyePosition.fOriginal.Load();
	Vector* result = orig ? orig(ecx, eyePos) : eyePos;
	if (hookCall.IsActive() && m_VR && m_Game && m_Game->m_EngineClient && result && m_VR->m_IsVREnabled)
	{
		const int playerIndex = m_Game->m_EngineClient->GetLocalPlayer();
		C_BasePlayer* localPlayer = (playerIndex > 0)
			? reinterpret_cast<C_BasePlayer*>(m_Game->GetClientEntity(playerIndex))
			: nullptr;
		if (localPlayer && ecx == localPlayer)
		{
			if (m_VR->m_OverrideFlashlightEyeAngles)
			{
				const VRHands::ViewModelLensInfo lens = VRHands::GetViewModelLensSnapshot();
				if (lens.updated)
					*result = lens.pos;
				else
					*result = m_VR->ResolvePhysicalHand(false) ? m_VR->GetLeftControllerAbsPos() : m_VR->GetRightControllerAbsPos();
			}
			else if (m_VR->m_OverrideClientEyeAngles)
			{
				*result = m_VR->ResolvePhysicalHand(true) ? m_VR->GetLeftControllerAbsPos() : m_VR->GetRightControllerAbsPos();
			}
			else if (m_VR->m_In3DViewControlMenu)
			{
				*result = m_VR->m_MenuViewOrigin;
			}
			else if (m_VR->m_InGameComputerActive && m_VR->m_InGameViewEntity)
			{
				*result = m_VR->m_ComputerViewOrigin;
			}
		}
	}
	return result;
}

void __fastcall Hooks::dClientCameraThink(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	const tClientCameraThink orig = hkClientCameraThink.fOriginal.Load();
	if (!hookCall.IsActive() || !m_VR || !m_VR->m_IsVREnabled)
	{
		if (orig)
			orig(ecx);
		return;
	}

	if (ecx && !m_VR->m_RightHandEmpty && !m_VR->m_PhoneEquipped)
	{
		// ecx is IClientThinkable* (C_INFRACamera + 0x0C); +0xF02 is m_bScreenOn, +0xF03 is pending photo flash flag.
		static void* s_LastValidatedCam = nullptr;
		void* pCam = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(ecx) - 0x0C);
		const bool camWritable = (pCam == s_LastValidatedCam) ||
			(SigScanner::IsWritableMemoryRange(reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(pCam) + 0xF02u), 2u) &&
			 ((s_LastValidatedCam = pCam) != nullptr));
		if (camWritable)
		{
			*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(pCam) + 0xF02) = 1;

			uint8_t* pPhotoPending = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(pCam) + 0xF03);
			*pPhotoPending = 0;

			const auto now = std::chrono::steady_clock::now();
			const uint32_t curSeq = HooksInternal::s_ServerPhotoTakenSeq.load(std::memory_order_acquire);
			const bool serverJustShot = (curSeq != HooksInternal::s_ConsumedPhotoTakenSeq);
			if (serverJustShot)
			{
				HooksInternal::s_ConsumedPhotoTakenSeq = curSeq;
				HooksInternal::s_LastCameraPhotoTime = now;
				if (const tCameraOnPhotoTaken fnPhoto = hkCameraOnPhotoTaken.fOriginal.Load())
					fnPhoto(pCam);
				VRCameraFlash::OnPhotoTaken(pCam);
			}
		}
	}

	ScopeRestore<bool> guard(m_VR->m_OverrideClientEyeAngles, true);
	if (orig)
		orig(ecx);
}

void __fastcall Hooks::dCameraPrimaryAttack(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	const tCameraPrimaryAttack orig = hkCameraPrimaryAttack.fOriginal.Load();
	if (!hookCall.IsActive())
	{
		if (orig)
			orig(ecx);
		return;
	}
	const bool readableNext = SigScanner::IsPlausibleUserPtr(
		reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(ecx) + 0x4BCu), sizeof(float));
	const float nextBefore = readableNext ? *reinterpret_cast<const float*>(reinterpret_cast<uintptr_t>(ecx) + 0x4BC) : 0.0f;
	InvokeCameraMethodWithVROverride(m_VR, orig, ecx);
	const float nextAfter = readableNext ? *reinterpret_cast<const float*>(reinterpret_cast<uintptr_t>(ecx) + 0x4BC) : 0.0f;
	if (m_VR && m_VR->m_IsVREnabled && readableNext &&
	    std::isfinite(nextBefore) && std::isfinite(nextAfter) && (nextAfter > nextBefore + 0.01f))
	{
		HooksInternal::s_ServerPhotoTakenSeq.fetch_add(1u, std::memory_order_release);
	}
}

void __fastcall Hooks::dCameraSecondaryAttack(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	const tCameraSecondaryAttack orig = hkCameraSecondaryAttack.fOriginal.Load();
	if (!hookCall.IsActive())
	{
		if (orig)
			orig(ecx);
		return;
	}
	InvokeCameraMethodWithVROverride(m_VR, orig, ecx);
}

void __fastcall Hooks::dCameraItemPostFrame(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	const tCameraItemPostFrame orig = hkCameraItemPostFrame.fOriginal.Load();
	if (!hookCall.IsActive())
	{
		if (orig)
			orig(ecx);
		return;
	}
	InvokeCameraMethodWithVROverride(m_VR, orig, ecx);
}

void __fastcall Hooks::dHandsItemPostFrame(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	if (const tHandsItemPostFrame orig = hkHandsItemPostFrame.fOriginal.Load())
		orig(ecx);
	if (!hookCall.IsActive())
		return;
	if (m_VR && m_VR->m_IsVREnabled && ecx && m_Game && m_Game->m_BaseServer &&
	    m_Game->m_EngineClient && !m_VR->m_In3DViewControlMenu && !m_Game->m_EngineClient->IsLevelMainMenuBackground())
	{
		const uintptr_t baseSrv = m_Game->m_BaseServer;
		typedef void* (__thiscall* tGetWeaponOwner)(void* thisptr);
		typedef void* (__thiscall* tGetServerViewModel)(void* thisptr, int vmIndex);

		SigScanner::ServerRanges().Update(baseSrv);
		const auto srvSnap = SigScanner::ServerRanges().ReadSnapshot();
		const uintptr_t getOwnerAddr = (m_Game->m_Offsets) ? m_Game->m_Offsets->GetOwner.address : 0u;
		auto fnGetWeaponOwner     = srvSnap.IsCode(reinterpret_cast<const void*>(getOwnerAddr))
			? reinterpret_cast<tGetWeaponOwner>(getOwnerAddr)
			: nullptr;
		const uintptr_t getVmAddr = baseSrv + Offsets::ServerRva::GetViewModel;
		auto fnGetServerViewModel = srvSnap.IsCode(reinterpret_cast<const void*>(getVmAddr))
			? reinterpret_cast<tGetServerViewModel>(getVmAddr)
			: nullptr;

		void* pOwner = fnGetWeaponOwner ? fnGetWeaponOwner(ecx) : nullptr;
		void* vm0    = (pOwner && fnGetServerViewModel) ? fnGetServerViewModel(pOwner, 0) : nullptr;
		EnsureServerBareHandViewModel(ecx, vm0);
	}
}

bool __fastcall Hooks::dViewModelShouldDraw(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled && m_VR->m_RightHandEmpty && ecx &&
	    m_Game && m_Game->m_BaseClient && m_Game->m_EngineClient &&
	    !m_VR->m_In3DViewControlMenu && !m_Game->m_EngineClient->IsLevelMainMenuBackground())
	{
		typedef void* (__thiscall* tGetViewModel)(void* thisptr, int index);
		SigScanner::ClientRanges().Update(m_Game->m_BaseClient);
		const uintptr_t getVmAddr = m_Game->m_BaseClient + Offsets::ClientRva::GetViewModel;
		auto fnGetViewModel = SigScanner::ClientRanges().IsCode(reinterpret_cast<const void*>(getVmAddr), 1u, true)
			? reinterpret_cast<tGetViewModel>(getVmAddr)
			: nullptr;
		const int playerIndex = m_Game->m_EngineClient->GetLocalPlayer();
		void* localPlayer = (playerIndex > 0) ? m_Game->GetClientEntity(playerIndex) : nullptr;
		if (localPlayer && fnGetViewModel && fnGetViewModel(localPlayer, 0) == ecx &&
		    SigScanner::IsPlausibleUserPtr(reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(ecx) + 0x68u), sizeof(void*)) &&
		    *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(ecx) + 0x68) == nullptr)
			return false;
	}
	const tViewModelShouldDraw orig = hkViewModelShouldDraw.fOriginal.Load();
	return orig ? orig(ecx) : true;
}

void __fastcall Hooks::dFlashlightHideThink(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled)
		return;
	if (const tFlashlightHideThink orig = hkFlashlightHideThink.fOriginal.Load())
		orig(ecx);
}

bool __fastcall Hooks::dReloadFlashlight(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled && !m_VR->m_AllowFlashlightReload)
		return false;
	const tReloadFlashlight orig = hkReloadFlashlight.fOriginal.Load();
	return orig ? orig(ecx) : false;
}

bool __fastcall Hooks::dCameraShouldFlash(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	const tCameraShouldFlash origFn = hkCameraShouldFlash.fOriginal.Load();
	const bool orig = origFn ? origFn(ecx) : false;
	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled)
		return VRCameraFlash::EvaluateShouldFlash(ecx, orig);
	return orig;
}

void __fastcall Hooks::dCameraOnPhotoTaken(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled)
		return;
	if (const tCameraOnPhotoTaken orig = hkCameraOnPhotoTaken.fOriginal.Load())
		orig(ecx);
}

void __fastcall Hooks::dCameraFlashlightUpdateLight(void* ecx, void* /*edx*/, Vector pos, float qx, float qy, float qz, float qw)
{
	HooksInternal::ScopedHookCall hookCall;
	const tCameraFlashlightUpdateLight orig = hkCameraFlashlightUpdateLight.fOriginal.Load();
	if (!orig)
		return;
	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled)
	{
		Vector vrPos = pos;
		Vector vrForward{ 1.0f, 0.0f, 0.0f };
		float intensity = 0.0f;
		if (VRCameraFlash::GetProjectedLightOverride(vrPos, vrForward, intensity))
		{
			float q[4] = { qx, qy, qz, qw };
			const QAngle ang = HooksInternal::DirToQAngle(vrForward);
			VRMath::AngleToQuaternion(ang, q);
			orig(ecx, vrPos, q[0], q[1], q[2], q[3]);
			return;
		}
	}
	orig(ecx, pos, qx, qy, qz, qw);
}

void __fastcall Hooks::dFlashlightUpdateLight(void* ecx, void* /*edx*/, Vector pos, float qx, float qy, float qz, float qw)
{
	HooksInternal::ScopedHookCall hookCall;
	const tFlashlightUpdateLight orig = hkFlashlightUpdateLight.fOriginal.Load();
	if (!orig)
		return;
	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled && m_VR->m_OverrideFlashlightEyeAngles)
	{
		// C_INFRAPlayer::UpdateFlashlight multiplies qEye by the un-mirrored vm1 "light.front"
		// local attachment quaternion and derives worldPos from the un-mirrored vm1 attachment.
		// Supply the exact GPU-rendered lens origin and barrel direction directly so right-handed,
		// left-handed, underhand, and overhand beams all align 1:1 with the visible flashlight.
		const VRHands::ViewModelLensInfo lens = VRHands::GetViewModelLensSnapshot();
		Vector beamPos = pos;
		QAngle beamAng{};
		bool hasOverride = false;
		if (lens.updated && VRMath::IsFiniteVec(lens.pos) && VectorLength(lens.normal) > 0.01f)
		{
			beamPos = lens.pos;
			beamAng = HooksInternal::DirToQAngle(lens.normal);
			hasOverride = true;
		}
		else
		{
			const bool physLeft = m_VR->ResolvePhysicalHand(false);
			const Vector fallbackPos = physLeft ? m_VR->GetLeftControllerAbsPos() : m_VR->GetRightControllerAbsPos();
			const QAngle fallbackAng = physLeft ? m_VR->GetLeftControllerAbsAngleConst() : m_VR->GetRightControllerAbsAngleConst();
			if (VRMath::IsFiniteVec(fallbackPos))
			{
				beamPos = fallbackPos;
				beamAng = fallbackAng;
				hasOverride = true;
			}
		}
		if (hasOverride)
		{
			float q[4] = { qx, qy, qz, qw };
			VRMath::AngleToQuaternion(beamAng, q);
			orig(ecx, beamPos, q[0], q[1], q[2], q[3]);
			return;
		}
	}
	orig(ecx, pos, qx, qy, qz, qw);
}
