#include "hooks_internal.h"

#include "../engine/game.h"
#include "../engine/offsets.h"
#include "../engine/sigscanner.h"
#include "../engine/source_entities.h"
#include "../vr/vr_session.h"
#include "../gameplay/vr_grab.h"
#include "../gameplay/vr_inventory.h"

#include <Windows.h>
#include <algorithm>
#include <chrono>
#include <cstdint>

namespace
{
	using HooksInternal::s_PrevServerPlayer;

	typedef void(__thiscall* tSrvSetContextThink)(void* thisptr, void* pfnThink, float thinkTime, const char* szContext);

	struct ServerTickState
	{
		uintptr_t           cachedBaseSrv = 0;
		tSrvSetContextThink fnSetContextThink = nullptr;
		void*               prevWorldEnt = nullptr;
		uint32_t            prevWorldSerial = 0;
		float               flashlightReloadElapsedSec = 0.0f;
		std::chrono::steady_clock::time_point lastUnpausedTickTime{};
		bool                hasLastUnpausedTick = false;

		void ResetWorld() noexcept
		{
			prevWorldEnt = nullptr;
			prevWorldSerial = 0;
		}

		void ResetFlashlightReloadTimer() noexcept
		{
			flashlightReloadElapsedSec = 0.0f;
			hasLastUnpausedTick = false;
		}
	};

	ServerTickState s_ServerTickState;

	tSrvSetContextThink ResolveSetContextThink(uintptr_t baseSrv)
	{
		if (!baseSrv)
			return nullptr;
		if (s_ServerTickState.cachedBaseSrv == baseSrv && s_ServerTickState.fnSetContextThink)
			return s_ServerTickState.fnSetContextThink;

		const uint8_t* pSetCtx = reinterpret_cast<const uint8_t*>(baseSrv + Offsets::ServerRva::SetContextThink);
		if (SigScanner::IsReadableMemoryRange(pSetCtx, 5u) &&
		    pSetCtx[0] == 0x55 && pSetCtx[1] == 0x8B && pSetCtx[2] == 0xEC &&
		    pSetCtx[3] == 0x56 && pSetCtx[4] == 0x57)
		{
			s_ServerTickState.cachedBaseSrv = baseSrv;
			s_ServerTickState.fnSetContextThink = reinterpret_cast<tSrvSetContextThink>(baseSrv + Offsets::ServerRva::SetContextThink);
			return s_ServerTickState.fnSetContextThink;
		}
		return nullptr;
	}

	bool QueryServerWorldKey(uintptr_t baseSrv, void*& outWorldEnt, uint32_t& outWorldSerial) noexcept
	{
		outWorldEnt = nullptr;
		outWorldSerial = 0;
		if (!baseSrv)
			return false;
		SigScanner::ServerRanges().Update(baseSrv);
		const uintptr_t entListPtrAddr = baseSrv + Offsets::ServerRva::GlobalEntityList;
		if (!SigScanner::ServerRanges().IsReadable(reinterpret_cast<const void*>(entListPtrAddr), sizeof(uintptr_t), true))
			return false;
		const uintptr_t entArr = *reinterpret_cast<const uintptr_t*>(entListPtrAddr);
		if (!entArr || !SigScanner::IsPlausibleUserPtr(reinterpret_cast<const void*>(entArr + 4u), 8u))
			return false;
		outWorldEnt = *reinterpret_cast<void* const*>(entArr + 4u);
		outWorldSerial = *reinterpret_cast<const uint32_t*>(entArr + 8u);
		return outWorldEnt != nullptr;
	}

	void PrecacheServerVrModels(Game* game)
	{
		if (!game || !game->m_BaseServer)
			return;
		typedef int(__cdecl* tPrecacheModel)(const char* modelName);
		auto fnPrecacheModel = reinterpret_cast<tPrecacheModel>(game->m_BaseServer + Offsets::ServerRva::PrecacheModel);
		fnPrecacheModel("models/items/batterypack_001.mdl");
		fnPrecacheModel("models/items/batterypack_002.mdl");
		fnPrecacheModel("models/weapons/w_camera.mdl");
		fnPrecacheModel("models/weapons/w_light.mdl");
		fnPrecacheModel("models/weapons/w_superlight.mdl");
		fnPrecacheModel("models/weapons/v_phone.mdl");
		fnPrecacheModel("models/props_office/mobile_phone_001.mdl");
	}

	void EnsureServerVm1Model(Game* game, VR* vr, void* pPlayer, void* vm1, bool sendIdleAnim)
	{
		if (!game || !vr || !pPlayer || !vm1)
			return;

		const uintptr_t baseSrv = game->m_BaseServer;
		typedef void(__thiscall* tResetSequenceInfo)(void* thisptr);
		typedef void(__thiscall* tRemoveEffects)(void* thisptr, int effects);
		typedef bool(__thiscall* tHasSuperFlashlight)(void* thisptr);
		typedef void(__thiscall* tSendFlashlightAnim)(void* thisptr, int activity);

		auto fnResetSequenceInfo  = reinterpret_cast<tResetSequenceInfo>(baseSrv + Offsets::ServerRva::ResetSequenceInfo);
		auto fnRemoveEffects      = reinterpret_cast<tRemoveEffects>(baseSrv + Offsets::ServerRva::RemoveEffects);
		auto fnHasSuperFlashlight = reinterpret_cast<tHasSuperFlashlight>(baseSrv + Offsets::ServerRva::HasSuperFlashlight);
		auto fnSendFlashlightAnim = reinterpret_cast<tSendFlashlightAnim>(baseSrv + Offsets::ServerRva::SendFlashlightAnim);

		if ((*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(vm1) + 0xA8) & 0x20u) != 0u)
			fnRemoveEffects(vm1, 0x20);

		const bool hasSuper = fnHasSuperFlashlight(pPlayer);
		const char* targetVm1Mdl = HooksInternal::SelectVm1HandModel(game->m_ModelInfo, vr->m_FlashlightEquipped, hasSuper);

		const char* vm1Mdl = *reinterpret_cast<const char**>(reinterpret_cast<uintptr_t>(vm1) + 0xAC);
		if (!vm1Mdl || _stricmp(vm1Mdl, targetVm1Mdl) != 0 || *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(vm1) + 0x4A0) == nullptr)
		{
			auto fnSetWeaponModel = *reinterpret_cast<void(__thiscall**)(void*, const char*, void*)>(*reinterpret_cast<uintptr_t*>(vm1) + 0x3A8);
			if (fnSetWeaponModel)
			{
				fnSetWeaponModel(vm1, targetVm1Mdl, nullptr);
				fnResetSequenceInfo(vm1);
				if (sendIdleAnim && _stricmp(targetVm1Mdl, "models/weapons/v_phone.mdl") != 0)
					fnSendFlashlightAnim(pPlayer, 0xB7);
			}
		}
	}

	void SyncServerViewModel0(
		Game* game, void* pPlayer, void* vm0, void* activeWeapon, bool isEmptyHands)
	{
		if (!vm0)
			return;
		if (isEmptyHands)
		{
			Hooks::EnsureServerBareHandViewModel(activeWeapon, vm0);
			return;
		}
		if (!activeWeapon)
			return;

		const uintptr_t baseSrv = game->m_BaseServer;
		typedef void(__thiscall* tResetSequenceInfo)(void* thisptr);
		auto fnResetSequenceInfo = reinterpret_cast<tResetSequenceInfo>(baseSrv + Offsets::ServerRva::ResetSequenceInfo);

		auto fnServerWeaponGetViewModel = *reinterpret_cast<char*(__thiscall**)(void*, int)>(*reinterpret_cast<uintptr_t*>(activeWeapon) + 0x4F4);
		const char* weaponVmMdl = fnServerWeaponGetViewModel ? fnServerWeaponGetViewModel(activeWeapon, 0) : nullptr;
		const char* vm0Mdl = *reinterpret_cast<const char**>(reinterpret_cast<uintptr_t>(vm0) + 0xAC);
		if (weaponVmMdl && weaponVmMdl[0] != '\0' && (!vm0Mdl || _stricmp(vm0Mdl, weaponVmMdl) != 0))
		{
			auto fnSetWeaponModel = *reinterpret_cast<void(__thiscall**)(void*, const char*, void*)>(*reinterpret_cast<uintptr_t*>(vm0) + 0x3A8);
			if (fnSetWeaponModel)
			{
				fnSetWeaponModel(vm0, weaponVmMdl, activeWeapon);
				fnResetSequenceInfo(vm0);
			}
		}

		const char* curVm0Mdl = *reinterpret_cast<const char**>(reinterpret_cast<uintptr_t>(vm0) + 0xAC);
		const bool isCamMdl   = curVm0Mdl && HooksInternal::ContainsCaseInsensitive(curVm0Mdl, "v_camera.mdl");
		const bool isPhoneMdl = curVm0Mdl && HooksInternal::ContainsCaseInsensitive(curVm0Mdl, "v_phone.mdl");
		auto fnSendVmMatchingSeq = *reinterpret_cast<void(__thiscall**)(void*, int)>(*reinterpret_cast<uintptr_t*>(vm0) + 0x3A4);
		if (HooksInternal::ResetWeaponViewModelSequenceIfNeeded(vm0, 0x3C0u, isCamMdl, isPhoneMdl, fnSendVmMatchingSeq) &&
		    isPhoneMdl)
		{
			if (*reinterpret_cast<uintptr_t*>(activeWeapon) == (baseSrv + Offsets::ServerRva::PhoneWeaponVtable))
				*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(activeWeapon) + 0x4FC) = 0xB7;
			*reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x6DC) = 0.0f;
			HooksInternal::NotifyServerFieldChanged(baseSrv, pPlayer, 0x6DC);
		}
	}

	void SyncServerGrabAndUseState(Game* game, VR* vr, void* pPlayer)
	{
		const uintptr_t baseSrv = game->m_BaseServer;
		const bool docCtrlActive = (*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(pPlayer) + SourceEntities::kServerPlayerUseControllerOffset) != SourceEntities::kInvalidEHandle);
		const bool pflagUsing    = !vr->m_IsHoldingObject &&
		                           (*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(pPlayer) + SourceEntities::kServerPlayerHeldObjectOffset) == SourceEntities::kInvalidEHandle) &&
		                           ((*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x0BC4) & 0x04u) != 0u);
		VRGrab::NotifyServerUseControllerActive(docCtrlActive || pflagUsing);
		const bool leftGripDown  = VRGrab::EvaluateHandGripInput(vr, true,  vr->m_IsHoldingObject &&  vr->m_HoldingWithLeftHand);
		const bool rightGripDown = VRGrab::EvaluateHandGripInput(vr, false, vr->m_IsHoldingObject && !vr->m_HoldingWithLeftHand);
		const bool carryGripHeld = VRGrab::EvaluateCarryGripHeld(game, vr, pPlayer);
		if (!leftGripDown && !rightGripDown && docCtrlActive)
		{
			typedef void*(__thiscall* tGetInfraUseCtrl)(void* thisptr);
			typedef void(__thiscall* tStopInfraUseCtrl)(void* thisptr, void* pPlayerArg);
			auto fnGetInfraUseCtrl  = reinterpret_cast<tGetInfraUseCtrl>(baseSrv + Offsets::ServerRva::GetInfraUseController);
			auto fnStopInfraUseCtrl = reinterpret_cast<tStopInfraUseCtrl>(baseSrv + Offsets::ServerRva::StopInfraUseController);
			if (void* useCtrl = fnGetInfraUseCtrl(pPlayer))
				fnStopInfraUseCtrl(useCtrl, pPlayer);
			VRGrab::NotifyServerUseControllerActive(pflagUsing);
		}
		const bool playerHolding =
			(*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(pPlayer) + SourceEntities::kServerPlayerHeldObjectOffset) != SourceEntities::kInvalidEHandle) ||
			(*reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(pPlayer) + SourceEntities::kServerPlayerHoldingFlagOffset) != 0);
		if (!carryGripHeld)
		{
			if (vr->m_IsHoldingObject || playerHolding || VRGrab::HasActiveServerGrabState())
				VRGrab::ReleaseCarriedObject(game, vr, nullptr, pPlayer);
		}
		else if (playerHolding || vr->m_IsHoldingObject)
		{
			VRGrab::MaintainServerGrabState(game, vr, nullptr, pPlayer);
		}
	}

	void SyncServerToolsAndInventory(
		Game* game, VR* vr, void* pPlayer, void* activeWeapon, void* vm0, void* vm1,
		bool isEmptyHands, uintptr_t handsVtable, tSrvSetContextThink fnSetContextThink, bool paused)
	{
		const uintptr_t baseSrv = game->m_BaseServer;
		typedef void(__thiscall* tAddEffects)(void* thisptr, int effects);
		typedef void(__thiscall* tRemoveEffects)(void* thisptr, int effects);
		typedef bool(__thiscall* tHasSuperFlashlight)(void* thisptr);
		typedef bool(__thiscall* tIsFlashlightBoosted)(void* thisptr);
		typedef int(__thiscall* tGetFlashlightBattery)(void* thisptr);
		typedef void(__thiscall* tSendFlashlightAnim)(void* thisptr, int activity);
		typedef void(__thiscall* tOnFlashlightTurnedOff)(void* thisptr);
		typedef void(__thiscall* tUpdateFlashlightSkin)(void* thisptr);
		typedef void(__thiscall* tActivateFlashlightBoost)(void* thisptr, bool bPlayAnim);
		typedef void*(__thiscall* tGetWeapon)(void* thisptr, int index);
		typedef bool(__thiscall* tWeaponReload)(void* thisptr);
		typedef void(__thiscall* tWeaponFinishReload)(void* thisptr);
		typedef int(__thiscall* tGetAmmoCountByName)(void* thisptr, const char* szName);
		typedef void(__thiscall* tRemoveAmmoByName)(void* thisptr, int iCount, const char* szName);

		auto fnAddEffects              = reinterpret_cast<tAddEffects>(baseSrv + Offsets::ServerRva::AddEffects);
		auto fnRemoveEffects           = reinterpret_cast<tRemoveEffects>(baseSrv + Offsets::ServerRva::RemoveEffects);
		auto fnHasSuperFlashlight      = reinterpret_cast<tHasSuperFlashlight>(baseSrv + Offsets::ServerRva::HasSuperFlashlight);
		auto fnIsFlashlightBoosted     = reinterpret_cast<tIsFlashlightBoosted>(baseSrv + Offsets::ServerRva::IsFlashlightBoosted);
		auto fnGetFlashlightBattery    = reinterpret_cast<tGetFlashlightBattery>(baseSrv + Offsets::ServerRva::GetFlashlightBattery);
		auto fnSendFlashlightAnim      = reinterpret_cast<tSendFlashlightAnim>(baseSrv + Offsets::ServerRva::SendFlashlightAnim);
		auto fnOnFlashlightTurnedOff   = reinterpret_cast<tOnFlashlightTurnedOff>(baseSrv + Offsets::ServerRva::OnFlashlightTurnedOff);
		auto fnUpdateFlashlightSkin    = reinterpret_cast<tUpdateFlashlightSkin>(baseSrv + Offsets::ServerRva::UpdateFlashlightSkin);
		auto fnActivateFlashlightBoost = reinterpret_cast<tActivateFlashlightBoost>(baseSrv + Offsets::ServerRva::ActivateFlashlightBoost);
		auto fnGetWeapon               = reinterpret_cast<tGetWeapon>(baseSrv + Offsets::ServerRva::GetWeapon);
		auto fnCameraReload            = reinterpret_cast<tWeaponReload>(baseSrv + Offsets::ServerRva::CameraReload);
		auto fnCameraFinishReload      = reinterpret_cast<tWeaponFinishReload>(baseSrv + Offsets::ServerRva::CameraFinishReload);
		auto fnGetAmmoCount            = reinterpret_cast<tGetAmmoCountByName>(baseSrv + Offsets::ServerRva::GetAmmoCountByName);
		auto fnRemoveAmmo              = reinterpret_cast<tRemoveAmmoByName>(baseSrv + Offsets::ServerRva::RemoveAmmoByName);

		const bool hasFlashlightItem = (*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x1848) != 0);
		const bool hasSuperLight     = fnHasSuperFlashlight(pPlayer);
		vr->m_HasSuperFlashlight     = hasSuperLight;
		if (!hasFlashlightItem)
		{
			vr->m_FlashlightEquipped = false;
			vr->m_FlashlightBeamOn = false;
			vr->m_PendingFlashlightBoost = false;
		}

		const uintptr_t cameraVtable = baseSrv + Offsets::ServerRva::CameraWeaponVtable;
		void* pCamera = (activeWeapon && *reinterpret_cast<uintptr_t*>(activeWeapon) == cameraVtable) ? activeWeapon : nullptr;
		void* pHands  = (activeWeapon && *reinterpret_cast<uintptr_t*>(activeWeapon) == handsVtable)  ? activeWeapon : nullptr;
		if (!pCamera || !pHands)
		{
			for (int w = 0; w < 48; ++w)
			{
				void* cand = fnGetWeapon(pPlayer, w);
				if (!cand)
					continue;
				const uintptr_t vt = *reinterpret_cast<uintptr_t*>(cand);
				if (!pCamera && vt == cameraVtable)
					pCamera = cand;
				else if (!pHands && vt == handsVtable)
					pHands = cand;
				if (pCamera && pHands)
					break;
			}
		}

		auto readPlayerAlive = [&](void* playerPtr) noexcept -> bool
		{
			if (!SigScanner::IsPlausibleUserPtr(playerPtr, SourceEntities::kServerEntityLifeStateOffset + sizeof(uint8_t)))
				return true;
			const int health = *reinterpret_cast<const int*>(
				reinterpret_cast<uintptr_t>(playerPtr) + SourceEntities::kServerEntityHealthOffset);
			const uint8_t lifeState = *reinterpret_cast<const uint8_t*>(
				reinterpret_cast<uintptr_t>(playerPtr) + SourceEntities::kServerEntityLifeStateOffset);
			return (lifeState == 0u && health > 0);
		};

		// While paused, never mutate server tool/weapon/reload state or consume pending inventory actions (CR-22);
		// only publish the read-only inventory snapshot so HUD readouts stay fresh.
		if (paused)
		{
			s_ServerTickState.hasLastUnpausedTick = false;
			VRInventory::ServerSnapshot snap{};
			snap.valid              = true;
			snap.playerAlive        = readPlayerAlive(pPlayer);
			snap.hasFlashlight      = hasFlashlightItem;
			snap.hasSuperFlashlight = hasSuperLight;
			snap.hasCamera          = (pCamera != nullptr);
			snap.flashlightBroken   = (*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x18A5) != 0);
			snap.flashlightBattery  = fnGetFlashlightBattery(pPlayer);
			snap.cameraBattery      = pCamera ? *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pCamera) + 0x4D8) : 0;
			snap.dBatteryReserve    = std::max(0, fnGetAmmoCount(pPlayer, "DBattery") / 100);
			snap.aaBatteryReserve   = std::max(0, fnGetAmmoCount(pPlayer, "AABattery") / 100);
			VRInventory::PublishServerSnapshot(snap);
			return;
		}

		const auto nowUnpaused = std::chrono::steady_clock::now();
		float unpausedDtSec = 0.0f;
		if (s_ServerTickState.hasLastUnpausedTick)
		{
			unpausedDtSec = std::clamp(
				std::chrono::duration<float>(nowUnpaused - s_ServerTickState.lastUnpausedTickTime).count(),
				0.0f, 0.1f);
		}
		s_ServerTickState.lastUnpausedTickTime = nowUnpaused;
		s_ServerTickState.hasLastUnpausedTick = true;

		const VRInventory::PendingActions invAct = VRInventory::ConsumePendingActions();
		if (invAct.equipFlashlight && hasFlashlightItem)
			vr->m_FlashlightEquipped = true;
		if (invAct.holsterFlashlight)
		{
			vr->m_FlashlightEquipped = false;
			vr->m_FlashlightBeamOn = false;
			vr->m_PendingFlashlightBoost = false;
		}

		auto fnWeaponSwitch = *reinterpret_cast<bool(__thiscall**)(void*, void*, int)>(*reinterpret_cast<uintptr_t*>(pPlayer) + 0x484);
		if (invAct.equipCamera && pCamera && isEmptyHands)
		{
			if (fnWeaponSwitch && fnWeaponSwitch(pPlayer, pCamera, 0))
			{
				*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(pPlayer) + SourceEntities::kServerPlayerPendingSwitchWeaponOffset) = SourceEntities::kInvalidEHandle;
				*reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(pPlayer) + SourceEntities::kServerPlayerSwitchWeaponTimeOffset) = 0.0f;
				if (fnSetContextThink)
				{
					fnSetContextThink(pCamera, nullptr, 0.0f, "BaseCombatWeapon_HideThink");
					if (pHands)
						fnSetContextThink(pHands, nullptr, 0.0f, "BaseCombatWeapon_HideThink");
				}
				*reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x6DC) = 0.0f;
				HooksInternal::NotifyServerFieldChanged(baseSrv, pPlayer, 0x6DC);
				activeWeapon = pCamera;
				isEmptyHands = false;
				vr->m_RightHandEmpty = false;
				SyncServerViewModel0(game, pPlayer, vm0, pCamera, false);
			}
			else
			{
				game->ClientCmd_Unrestricted("use infra_camera");
			}
		}
		if (invAct.holsterCamera && pCamera && activeWeapon == pCamera)
		{
			if (pHands && fnWeaponSwitch && fnWeaponSwitch(pPlayer, pHands, 0))
			{
				*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(pPlayer) + SourceEntities::kServerPlayerPendingSwitchWeaponOffset) = SourceEntities::kInvalidEHandle;
				*reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(pPlayer) + SourceEntities::kServerPlayerSwitchWeaponTimeOffset) = 0.0f;
				if (fnSetContextThink)
					fnSetContextThink(pCamera, nullptr, 0.0f, "BaseCombatWeapon_HideThink");
				fnAddEffects(pCamera, 0x20);
				*reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x6DC) = 0.0f;
				HooksInternal::NotifyServerFieldChanged(baseSrv, pPlayer, 0x6DC);
				activeWeapon = pHands;
				isEmptyHands = true;
				vr->m_RightHandEmpty = true;
				if (vm0)
					Hooks::EnsureServerBareHandViewModel(pHands, vm0);
			}
			else
			{
				game->ClientCmd_Unrestricted("use infra_hands");
			}
		}

		const bool doInstantFlashlightReload = invAct.instantReloadFlashlight || vr->m_PendingInstantFlashlightReload;
		vr->m_PendingInstantFlashlightReload = false;
		if (doInstantFlashlightReload && hasFlashlightItem && !hasSuperLight &&
		    fnGetFlashlightBattery(pPlayer) < 100 && fnGetAmmoCount(pPlayer, "DBattery") >= 100)
		{
			fnRemoveAmmo(pPlayer, 100, "DBattery");
			*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x184C) = 100;
			*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x18A5) = 0;
			HooksInternal::NotifyServerFieldChanged(baseSrv, pPlayer, 0x184C);
			fnUpdateFlashlightSkin(pPlayer);
		}

		const bool doInstantCameraReload = invAct.instantReloadCamera || vr->m_PendingInstantCameraReload;
		vr->m_PendingInstantCameraReload = false;
		if (doInstantCameraReload && pCamera && *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pCamera) + 0x4D8) < 100 &&
		    fnGetAmmoCount(pPlayer, "AABattery") >= 100)
		{
			fnRemoveAmmo(pPlayer, 100, "AABattery");
			*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pCamera) + 0x4D8) = 100;
			*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(pCamera) + 0x4D1) = 0;
			HooksInternal::NotifyServerFieldChanged(baseSrv, pCamera, 0x4D8);
		}

		if (invAct.holsterFlashlight || !hasFlashlightItem)
			EnsureServerVm1Model(game, vr, pPlayer, vm1, true);

		if (vr->m_FlashlightEquipped && !HooksInternal::s_WasFlashlightEquipped)
		{
			EnsureServerVm1Model(game, vr, pPlayer, vm1, false);
			*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x1868) = 0xB7;
			*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x186C) = 0xB7;
			fnSendFlashlightAnim(pPlayer, 0xB7);
			fnUpdateFlashlightSkin(pPlayer);
		}
		HooksInternal::s_WasFlashlightEquipped = vr->m_FlashlightEquipped;

		if (vr->m_PendingCameraReload)
		{
			vr->m_PendingCameraReload = false;
			if (pCamera)
			{
				const uint32_t origEffects = *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(pPlayer) + 0xA8);
				*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(pPlayer) + 0xA8) = origEffects & ~4u;
				const bool startedCamReload = fnCameraReload(pCamera);
				if (pCamera != activeWeapon || (!startedCamReload && *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pCamera) + 0x4D8) < 100))
				{
					fnCameraFinishReload(pCamera);
					*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(pCamera) + 0x4D1) = 0;
				}
				*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(pPlayer) + 0xA8) = origEffects;
			}
		}

		const tReloadFlashlight origReloadFlashlight = Hooks::hkReloadFlashlight.fOriginal.Load();

		if (vr->m_PendingFlashlightReload)
		{
			vr->m_PendingFlashlightReload = false;
			if (hasFlashlightItem && origReloadFlashlight && !fnHasSuperFlashlight(pPlayer) && fnGetFlashlightBattery(pPlayer) < 100)
			{
				if (!vr->m_FlashlightEquipped)
				{
					vr->m_FlashlightEquipped = true;
					HooksInternal::s_WasFlashlightEquipped = true;
				}
				EnsureServerVm1Model(game, vr, pPlayer, vm1, false);
				*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x18A5) = 0;
				{
					ScopeRestore<bool> allowReloadGuard(vr->m_AllowFlashlightReload, true);
					origReloadFlashlight(pPlayer);
				}
				s_ServerTickState.flashlightReloadElapsedSec = 0.0f;

				if (*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x186C) == 0xC0)
				{
					*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x1868) = 0xC0;
					const int reloadSeq = *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x1870);
					if (vm1 && reloadSeq >= 0)
					{
						auto fnSendVmMatchingSeq = *reinterpret_cast<void(__thiscall**)(void*, int)>(*reinterpret_cast<uintptr_t*>(vm1) + 0x3A4);
						if (fnSendVmMatchingSeq)
							fnSendVmMatchingSeq(vm1, reloadSeq);
					}
				}
			}
		}

		const int currentFlActivity = *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x1868);
		const int targetFlActivity  = *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x186C);
		if ((currentFlActivity == 0xC0 || targetFlActivity == 0xC0) && origReloadFlashlight)
		{
			*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x1868) = 0xC0;
			s_ServerTickState.flashlightReloadElapsedSec += unpausedDtSec;
			const float reloadElapsedSec = s_ServerTickState.flashlightReloadElapsedSec;
			if (vm1 && reloadElapsedSec > 2.2f)
				*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(vm1) + 0x3B4) = 1;
			bool finishedReload = false;
			{
				ScopeRestore<bool> allowReloadGuard(vr->m_AllowFlashlightReload, true);
				finishedReload = origReloadFlashlight(pPlayer);
			}
			if (finishedReload || reloadElapsedSec > 3.0f)
			{
				s_ServerTickState.flashlightReloadElapsedSec = 0.0f;
				*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x1868) = 0xB7;
				*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x186C) = 0xB7;
				fnSendFlashlightAnim(pPlayer, 0xB7);
				fnUpdateFlashlightSkin(pPlayer);
			}
		}
		else
		{
			if (vm1 && vr->m_FlashlightEquipped)
			{
				const char* curVm1Mdl = *reinterpret_cast<const char**>(reinterpret_cast<uintptr_t>(vm1) + 0xAC);
				const int vm1Seq = *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(vm1) + 0x3C0);
				if (curVm1Mdl &&
				    (HooksInternal::ContainsCaseInsensitive(curVm1Mdl, "v_light.mdl") ||
				     HooksInternal::ContainsCaseInsensitive(curVm1Mdl, "v_superlight.mdl")) &&
				    (vm1Seq == 1 || vm1Seq == 2 || vm1Seq == 3 ||
				     currentFlActivity == 0xB6 || targetFlActivity == 0xB6))
				{
					*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x1868) = 0xB7;
					*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x186C) = 0xB7;
					auto fnSendVmMatchingSeq = *reinterpret_cast<void(__thiscall**)(void*, int)>(*reinterpret_cast<uintptr_t*>(vm1) + 0x3A4);
					if (fnSendVmMatchingSeq)
						fnSendVmMatchingSeq(vm1, 0);
				}
			}

			const int battery = fnGetFlashlightBattery(pPlayer);
			if (battery <= 0)
				vr->m_FlashlightBeamOn = false;

			const bool isDimLightOn = (*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(pPlayer) + 0xA8) & 4u) != 0u;
			const bool wantBeamOn = hasFlashlightItem && vr->m_FlashlightEquipped && vr->m_FlashlightBeamOn && (battery > 0);
			if (wantBeamOn && !isDimLightOn)
			{
				*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x18A5) = 0;
				fnAddEffects(pPlayer, 4);
				fnUpdateFlashlightSkin(pPlayer);
			}
			else if (!wantBeamOn && isDimLightOn)
			{
				fnRemoveEffects(pPlayer, 4);
				fnOnFlashlightTurnedOff(pPlayer);
				fnUpdateFlashlightSkin(pPlayer);
			}

			if (vr->m_PendingFlashlightBoost)
			{
				vr->m_PendingFlashlightBoost = false;
				if (hasFlashlightItem && hasSuperLight && vr->m_FlashlightEquipped && vr->m_FlashlightBeamOn)
				{
					const uint8_t* pAct = reinterpret_cast<const uint8_t*>(baseSrv + Offsets::ServerRva::ActivateFlashlightBoost);
					const uint8_t* pIsB = reinterpret_cast<const uint8_t*>(baseSrv + Offsets::ServerRva::IsFlashlightBoosted);
					if (SigScanner::IsReadableMemoryRange(pAct, 3u) &&
					    SigScanner::IsReadableMemoryRange(pIsB, 3u) &&
					    pAct[0] == 0x55 && pAct[1] == 0x8B && pAct[2] == 0xEC &&
					    pIsB[0] == 0x55 && pIsB[1] == 0x8B && pIsB[2] == 0xEC)
					{
						const bool wasBoosted = fnIsFlashlightBoosted(pPlayer);
						fnActivateFlashlightBoost(pPlayer, false);
						const bool nowBoosted = fnIsFlashlightBoosted(pPlayer);
						const bool flPhysLeft = vr->ResolvePhysicalHand(false);
						if (!wasBoosted && nowBoosted)
							vr->TriggerHapticPulseOnHand(flPhysLeft, 2800, 0.90f);
						else
							vr->TriggerHapticPulseOnHand(flPhysLeft, 500, 0.20f);
					}
				}
			}
		}

		VRInventory::ServerSnapshot snap{};
		snap.valid              = true;
		snap.playerAlive        = readPlayerAlive(pPlayer);
		snap.hasFlashlight      = hasFlashlightItem;
		snap.hasSuperFlashlight = hasSuperLight;
		snap.hasCamera          = (pCamera != nullptr);
		snap.flashlightBroken   = (*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(pPlayer) + 0x18A5) != 0);
		snap.flashlightBattery  = fnGetFlashlightBattery(pPlayer);
		snap.cameraBattery      = pCamera ? *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pCamera) + 0x4D8) : 0;
		snap.dBatteryReserve    = std::max(0, fnGetAmmoCount(pPlayer, "DBattery") / 100);
		snap.aaBatteryReserve   = std::max(0, fnGetAmmoCount(pPlayer, "AABattery") / 100);
		VRInventory::PublishServerSnapshot(snap);
	}
}

namespace HooksInternal
{
	void ResetServerTickFlashlightReloadTimer() noexcept
	{
		s_ServerTickState.ResetFlashlightReloadTimer();
	}
}

float __fastcall Hooks::dProcessUsercmds(void* ecx, void* /*edx*/, edict_t* player, void* buf, int numcmds, int totalcmds, int dropped_packets, bool ignore, bool paused)
{
	HooksInternal::ScopedHookCall hookCall;
	const tProcessUsercmds orig = hkProcessUsercmds.fOriginal.Load();
	if (!hookCall.IsActive())
		return orig ? orig(ecx, player, buf, numcmds, totalcmds, dropped_packets, ignore, paused) : 0.0f;

	void* pPlayer = (player && player->m_pUnk) ? player->m_pUnk->GetBaseEntity() : nullptr;
	const int index = (pPlayer && EntityIndex) ? EntityIndex(pPlayer) : -1;

	const bool isLocalVrGameplay = (m_VR && m_VR->m_IsVREnabled && pPlayer && m_Game && m_Game->m_BaseServer &&
	    m_Game->m_EngineClient && index > 0 && index == m_Game->m_EngineClient->GetLocalPlayer() &&
	    !m_VR->m_In3DViewControlMenu && !m_Game->m_EngineClient->IsLevelMainMenuBackground());

	tSrvSetContextThink fnSetContextThink = isLocalVrGameplay ? ResolveSetContextThink(m_Game->m_BaseServer) : nullptr;
	if (isLocalVrGameplay && !paused)
	{
		const uintptr_t baseSrvPre = m_Game->m_BaseServer;
		if (*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(pPlayer) + SourceEntities::kServerPlayerPendingSwitchWeaponOffset) != SourceEntities::kInvalidEHandle &&
		    *reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(pPlayer) + SourceEntities::kServerPlayerSwitchWeaponTimeOffset) > 0.0f)
		{
			typedef void*(__thiscall* tGetActiveWeaponPre)(void* thisptr);
			auto fnGetActiveWeaponPre = reinterpret_cast<tGetActiveWeaponPre>(baseSrvPre + Offsets::ServerRva::GetActiveWeapon);
			void* preAct = fnGetActiveWeaponPre(pPlayer);
			if (preAct && fnSetContextThink)
				fnSetContextThink(preAct, nullptr, 0.0f, "BaseCombatWeapon_HideThink");
			*reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(pPlayer) + SourceEntities::kServerPlayerSwitchWeaponTimeOffset) = 0.0f;
		}
	}

	const float ret = orig ? orig(ecx, player, buf, numcmds, totalcmds, dropped_packets, ignore, paused) : 0.0f;

	if (isLocalVrGameplay)
	{
		if (!paused &&
		    *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(pPlayer) + SourceEntities::kServerPlayerPendingSwitchWeaponOffset) != SourceEntities::kInvalidEHandle &&
		    *reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(pPlayer) + SourceEntities::kServerPlayerSwitchWeaponTimeOffset) > 0.0f)
		{
			*reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(pPlayer) + SourceEntities::kServerPlayerSwitchWeaponTimeOffset) = 0.0f;
		}
		void* curWorldEnt = nullptr;
		uint32_t curWorldSerial = 0;
		const bool hasWorldKey = QueryServerWorldKey(m_Game->m_BaseServer, curWorldEnt, curWorldSerial);
		const bool worldChanged = hasWorldKey &&
			(curWorldEnt != s_ServerTickState.prevWorldEnt || curWorldSerial != s_ServerTickState.prevWorldSerial);
		if (pPlayer != s_PrevServerPlayer || worldChanged)
		{
			s_PrevServerPlayer = pPlayer;
			if (hasWorldKey)
			{
				s_ServerTickState.prevWorldEnt = curWorldEnt;
				s_ServerTickState.prevWorldSerial = curWorldSerial;
			}
			HooksInternal::ResetLevelTransitionState(false);
			PrecacheServerVrModels(m_Game);
		}

		const uintptr_t baseSrv = m_Game->m_BaseServer;
		typedef void*(__thiscall* tGetActiveWeapon)(void* thisptr);
		typedef void*(__thiscall* tGetServerViewModel)(void* thisptr, int vmIndex);
		auto fnGetActiveWeapon    = reinterpret_cast<tGetActiveWeapon>(baseSrv + Offsets::ServerRva::GetActiveWeapon);
		auto fnGetServerViewModel = reinterpret_cast<tGetServerViewModel>(baseSrv + Offsets::ServerRva::GetViewModel);

		void* activeWeapon = fnGetActiveWeapon(pPlayer);
		const uintptr_t handsVtable = baseSrv + Offsets::ServerRva::HandsWeaponVtable;
		const bool isEmptyHands = (activeWeapon == nullptr) || (*reinterpret_cast<uintptr_t*>(activeWeapon) == handsVtable);
		m_VR->m_RightHandEmpty = isEmptyHands;

		void* vm0 = fnGetServerViewModel(pPlayer, 0);
		void* vm1 = fnGetServerViewModel(pPlayer, 1);
		if (!paused)
		{
			SyncServerViewModel0(m_Game, pPlayer, vm0, activeWeapon, isEmptyHands);
			EnsureServerVm1Model(m_Game, m_VR, pPlayer, vm1, true);
			SyncServerGrabAndUseState(m_Game, m_VR, pPlayer);
		}
		SyncServerToolsAndInventory(m_Game, m_VR, pPlayer, activeWeapon, vm0, vm1, isEmptyHands, handsVtable, fnSetContextThink, paused);

		if (!paused)
			VRGrab::UpdateOpenHandPhysics(m_Game, m_VR, pPlayer);
	}
	else if (!m_VR || !m_VR->m_IsVREnabled || !pPlayer || !m_Game || !m_Game->m_BaseServer ||
	         !m_Game->m_EngineClient || m_VR->m_In3DViewControlMenu ||
	         m_Game->m_EngineClient->IsLevelMainMenuBackground() || m_Game->m_EngineClient->GetLocalPlayer() <= 0)
	{
		if (s_PrevServerPlayer != nullptr || s_ServerTickState.prevWorldEnt != nullptr)
		{
			s_ServerTickState.ResetWorld();
			HooksInternal::ResetLevelTransitionState(true);
		}
	}

	return ret;
}
