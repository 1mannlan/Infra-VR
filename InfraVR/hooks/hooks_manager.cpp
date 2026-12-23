#include "hooks_internal.h"

#include "../core/log.h"
#include "../engine/game.h"
#include "../engine/sigscanner.h"
#include "../engine/source_materials.h"
#include "../render/subtitles_overlay.h"
#include "../vr/vr_session.h"
#include "../audio/vr_audio.h"
#include "../gameplay/vr_camera_flash.h"
#include "../gameplay/vr_grab.h"
#include "../hands/vr_hands.h"
#include "../gameplay/vr_inventory.h"

#include <Windows.h>

#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <type_traits>

namespace HooksInternal
{
	uint64_t     s_RenderFrameId = 0;
	HandUseSelection s_HandSel{};
	uint64_t     s_HandSelFrame = 0;

	std::atomic<bool> g_HooksReady{ false };
	std::atomic<bool> g_HooksSetupSucceeded{ false };
	std::atomic<bool> g_HooksShuttingDown{ false };
	std::atomic<int>  g_HooksInFlight{ 0 };
	std::atomic<bool> s_DetoursDrained{ false };
	std::atomic<bool> s_AudioDrained{ false };
	std::atomic<bool> s_ShutdownRan{ false };
	std::atomic<int>  g_ClientShutdownInFlight{ 0 };
	std::atomic<bool> s_SkippedMinHookUninit{ false };
	std::mutex        s_TextureDownloadMutex;

	bool         s_HasCustomUseAngle = false;
	QAngle       s_CustomUseAngle(0.0f, 0.0f, 0.0f);
	int          s_LastUseServerEntIndex = -1;
	void*        s_PrevServerPlayer = nullptr;
	bool         s_WasFlashlightEquipped = false;
	std::chrono::steady_clock::time_point s_LastCameraPhotoTime{};
	std::atomic<uint32_t> s_ServerPhotoTakenSeq{ 0u };
	uint32_t     s_ConsumedPhotoTakenSeq = 0u;
	std::atomic<bool> s_CameraScreenResetPending{ false };
	bool         s_UpdateCameraScreenOnEye1 = false;
	std::atomic<bool> s_ResetRenderStatePending{ false };
	std::atomic<bool> s_ResetHandMatPending{ false };

	thread_local bool t_ForceFullViewmodelDepth = false;
	thread_local bool t_ForceVGuiCursorUnlocked = false;
	thread_local bool t_UseComputerFovForVGui = false;
	thread_local bool t_OverrideBackBufferForVRPost = false;
	thread_local int  t_VRPostWidth = 0;
	thread_local int  t_VRPostHeight = 0;

	// Process-lifetime global patch sites: restored explicitly in CleanupDepthRangeAndPatches()
	// (never in ~SafePatchSite under DLL_PROCESS_DETACH loader lock).
	SafePatchSite s_CameraCopySkipPatch(false);
	SafePatchSite s_ServerGrabMinDistPatch(false);
	SafePatchSite s_ServerGrabPlayerRadPatch(false);
	SafePatchSite s_ServerReloadFlashlightPatch(false);

	namespace
	{
		struct DepthRangeSlot
		{
			Hook<tDepthRange> hook{};
			void* target = nullptr;
		};

		constexpr size_t kMaxDepthRangeSlots = 4;
		std::mutex s_DepthRangeMutex;
		std::array<DepthRangeSlot, kMaxDepthRangeSlots> s_DepthRangeSlots{};
		std::atomic<void*> s_LastHookedDepthVtable{ nullptr };
		std::atomic<unsigned long long> s_LastDepthRangeErrMs{ 0ULL };

		void LogDepthRangeWarnThrottled(const char* msg, const void* ptr)
		{
			const unsigned long long nowMs = GetTickCount64();
			const unsigned long long prevMs = s_LastDepthRangeErrMs.load(std::memory_order_relaxed);
			if (prevMs == 0ULL || (nowMs - prevMs) >= 5000ULL)
			{
				s_LastDepthRangeErrMs.store(nowMs, std::memory_order_relaxed);
				VRLog::Warn("%s (%p).", msg, ptr);
			}
		}

		void ApplyCameraCopySkipPatch(Game* game)
		{
			if (!game || !game->m_BaseClient)
				return;

			const uintptr_t camSkipAddr = game->m_BaseClient + Offsets::ClientRva::DrawViewModelsCamRtSkip;
			const uint8_t* pCamSkip = reinterpret_cast<const uint8_t*>(camSkipAddr);
			if (SigScanner::IsWithinModuleRange(game->m_BaseClient, Offsets::ClientRva::DrawViewModelsCamRtSkip, 16u) &&
			    SigScanner::IsReadableMemoryRange(pCamSkip, 16u) &&
			    pCamSkip[0] == 0x8B && pCamSkip[1] == 0x0D &&
			    pCamSkip[6] == 0xE8 &&
			    pCamSkip[11] == 0x8B && pCamSkip[12] == 0x0E &&
			    pCamSkip[13] == 0x8B && pCamSkip[14] == 0x56 && pCamSkip[15] == 0x04)
			{
				constexpr uint8_t kOrigCamCopy[2]  = { 0x8B, 0x0D };
				constexpr uint8_t kPatchCamCopy[2] = { 0xEB, 0x34 };
				s_CameraCopySkipPatch.Apply(
					reinterpret_cast<void*>(camSkipAddr),
					kPatchCamCopy, sizeof(kPatchCamCopy), kOrigCamCopy, "DrawViewModels_CamRT_Skip");
			}
			else
			{
				VRLog::Warn("DrawViewModels_CamRT_Skip context mismatch — skipping patch.");
			}
		}

		template <size_t Slot>
		void __fastcall DepthRangeDetour(void* ecx, void* /*edx*/, float zNear, float zFar)
		{
			ScopedHookCall hookCall;
			if (!hookCall.IsActive())
			{
				tDepthRange orig = s_DepthRangeSlots[Slot].hook.fOriginal;
				if (orig)
					orig(ecx, zNear, zFar);
				return;
			}
			if (t_ForceFullViewmodelDepth && zNear <= 0.001f && zFar > 0.0f && zFar < 0.25f)
			{
				zFar = 1.0f;
			}
			tDepthRange orig = s_DepthRangeSlots[Slot].hook.fOriginal;
			if (orig)
				orig(ecx, zNear, zFar);
		}

		LPVOID GetDepthRangeDetourFunc(size_t slot)
		{
			switch (slot)
			{
			case 0: return reinterpret_cast<LPVOID>(&DepthRangeDetour<0>);
			case 1: return reinterpret_cast<LPVOID>(&DepthRangeDetour<1>);
			case 2: return reinterpret_cast<LPVOID>(&DepthRangeDetour<2>);
			case 3: return reinterpret_cast<LPVOID>(&DepthRangeDetour<3>);
			default: return nullptr;
			}
		}
	}

	bool ContainsCaseInsensitive(const char* haystack, const char* needle)
	{
		if (!haystack || !needle || !needle[0])
			return false;
		const size_t nlen = std::strlen(needle);
		for (const char* p = haystack; *p != '\0'; ++p)
		{
			size_t i = 0;
			while (i < nlen && p[i] != '\0' &&
			       std::tolower(static_cast<unsigned char>(p[i])) == std::tolower(static_cast<unsigned char>(needle[i])))
			{
				++i;
			}
			if (i == nlen)
				return true;
		}
		return false;
	}

	QAngle DirToQAngle(const Vector& dir)
	{
		if (!VRMath::IsFiniteVec(dir))
			return QAngle(0.0f, 0.0f, 0.0f);
		const float horiz = std::sqrt(dir.x * dir.x + dir.y * dir.y);
		if (!std::isfinite(horiz))
			return QAngle(0.0f, 0.0f, 0.0f);
		constexpr float kRadToDeg = 180.0f / 3.14159265358979323846f;
		const float pitch = -std::atan2(dir.z, horiz) * kRadToDeg;
		const float yaw = (horiz > 1e-5f) ? (std::atan2(dir.y, dir.x) * kRadToDeg) : 0.0f;
		return QAngle(std::isfinite(pitch) ? pitch : 0.0f, std::isfinite(yaw) ? yaw : 0.0f, 0.0f);
	}

	void* GetLocalPlayerVehicleEntity(Game* game, C_BasePlayer* localPlayer)
	{
		if (!game || !game->m_ClientEntityList ||
		    !SigScanner::IsPlausibleUserPtr(reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(localPlayer) + 0x1708), sizeof(uint32_t)))
		{
			return nullptr;
		}
		const uint32_t hVehicle = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(localPlayer) + 0x1708);
		if (hVehicle == SourceEntities::kInvalidEHandle)
			return nullptr;
		return game->m_ClientEntityList->GetClientEntityFromHandle(static_cast<int>(hVehicle));
	}

	bool GetClientEntityWorldYaw(Game* game, void* ent, float& outYawDeg)
	{
		if (!game || !game->m_BaseClient || !ent ||
		    !SigScanner::IsPlausibleUserPtr(reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(ent) + 0x538), sizeof(matrix3x4_t)))
		{
			return false;
		}
		typedef void(__thiscall* tCalcAbsolutePosition)(void* ecx);
		SigScanner::ClientRanges().Update(game->m_BaseClient);
		if (!SigScanner::ClientRanges().IsRvaInCode(game->m_BaseClient, Offsets::ClientRva::CalcAbsolutePosition, 8u))
		{
			return false;
		}
		auto fnCalcAbsPos = reinterpret_cast<tCalcAbsolutePosition>(game->m_BaseClient + Offsets::ClientRva::CalcAbsolutePosition);
		fnCalcAbsPos(ent);
		const matrix3x4_t& m = *reinterpret_cast<const matrix3x4_t*>(reinterpret_cast<uintptr_t>(ent) + 0x538);
		if (!std::isfinite(m[0][0]) || !std::isfinite(m[1][0]))
			return false;
		outYawDeg = std::atan2(m[1][0], m[0][0]) * VRMath::kRadToDeg;
		return std::isfinite(outYawDeg);
	}

	bool IsLocalPlayerInIntroChair(Game* game, C_BasePlayer* localPlayer)
	{
		if (!game || !game->m_ClientEntityList || !game->m_ModelInfo || !localPlayer)
			return false;
		void* vehEnt = GetLocalPlayerVehicleEntity(game, localPlayer);
		if (!vehEnt)
			return false;
		const uintptr_t renderable = reinterpret_cast<uintptr_t>(vehEnt) + 0x4;
		if (!SigScanner::IsPlausibleUserPtr(reinterpret_cast<const void*>(renderable), sizeof(uintptr_t)))
			return false;
		SigScanner::ClientRanges().Update(game->m_BaseClient);
		const auto cliSnap = SigScanner::ClientRanges().ReadSnapshot();
		const uintptr_t renderVtable = *reinterpret_cast<const uintptr_t*>(renderable);
		if (!renderVtable || !cliSnap.IsReadable(reinterpret_cast<const void*>(renderVtable + 0x20), sizeof(void*)))
			return false;
		auto fnGetModel = *reinterpret_cast<model_t*(__thiscall**)(void*)>(renderVtable + 0x20);
		if (!fnGetModel || !cliSnap.IsCode(reinterpret_cast<const void*>(fnGetModel)))
			return false;
		model_t* mdl = fnGetModel(reinterpret_cast<void*>(renderable));
		const char* mdlName = mdl ? game->m_ModelInfo->GetModelName(mdl) : nullptr;
		return ContainsCaseInsensitive(mdlName, "office_chair_001");
	}

	const char* GetClientEntityNetworkName(void* ent)
	{
		if (!SigScanner::IsPlausibleUserPtr(ent, sizeof(void*)))
			return nullptr;
		const auto cliSnap = SigScanner::ClientRanges().ReadSnapshot();
		auto* pUnk = reinterpret_cast<IClientUnknown*>(ent);
		void* pNet = pUnk->GetClientNetworkable();
		if (!SigScanner::IsPlausibleUserPtr(pNet, sizeof(void*)))
			return nullptr;
		void* const* netVt = *reinterpret_cast<void* const* const*>(pNet);
		if (!netVt || !cliSnap.IsReadable(netVt, sizeof(void*) * 3u) ||
		    !netVt[2] || !cliSnap.IsCode(netVt[2], 4u))
		{
			return nullptr;
		}
		typedef void* (__thiscall* tGetClientClass)(void*);
		auto fnGetClientClass = reinterpret_cast<tGetClientClass>(netVt[2]);
		void* pClientClass = fnGetClientClass(pNet);
		if (!pClientClass || !cliSnap.IsReadable(pClientClass, 0x0Cu))
			return nullptr;
		const char* netName = *reinterpret_cast<const char* const*>(reinterpret_cast<uintptr_t>(pClientClass) + 0x08);
		return (netName && cliSnap.IsReadable(netName, 1u)) ? netName : nullptr;
	}

	bool QueryClientEntityOBB(void* ent, Vector& outMins, Vector& outMaxs, matrix3x4_t& outCollToWorld)
	{
		if (!SigScanner::IsPlausibleUserPtr(ent, sizeof(uintptr_t)))
			return false;
		const auto cliSnap = SigScanner::ClientRanges().ReadSnapshot();
		const uintptr_t entVtbl = *reinterpret_cast<const uintptr_t*>(ent);
		if (!entVtbl || !cliSnap.IsReadable(reinterpret_cast<const void*>(entVtbl + 0x0Cu), sizeof(void*)))
			return false;
		typedef void* (__thiscall* tGetCollideable)(void*);
		auto fnGetCollideable = *reinterpret_cast<tGetCollideable const*>(entVtbl + 0x0Cu);
		if (!fnGetCollideable || !cliSnap.IsCode(reinterpret_cast<const void*>(fnGetCollideable)))
			return false;
		void* coll = fnGetCollideable(ent);
		if (!SigScanner::IsPlausibleUserPtr(coll, sizeof(uintptr_t)))
			return false;
		const uintptr_t collVtbl = *reinterpret_cast<const uintptr_t*>(coll);
		if (!collVtbl || !cliSnap.IsReadable(reinterpret_cast<const void*>(collVtbl), 0x2Cu))
			return false;
		typedef const Vector& (__thiscall* tOBBVec)(const void*);
		typedef const matrix3x4_t& (__thiscall* tCollToWorld)(const void*);
		auto fnMins = *reinterpret_cast<tOBBVec const*>(collVtbl + 0x04u);
		auto fnMaxs = *reinterpret_cast<tOBBVec const*>(collVtbl + 0x08u);
		auto fnXform = *reinterpret_cast<tCollToWorld const*>(collVtbl + 0x28u);
		if (!fnMins || !fnMaxs || !fnXform ||
		    !cliSnap.IsCode(reinterpret_cast<const void*>(fnMins)) ||
		    !cliSnap.IsCode(reinterpret_cast<const void*>(fnMaxs)) ||
		    !cliSnap.IsCode(reinterpret_cast<const void*>(fnXform)))
		{
			return false;
		}
		outMins = fnMins(coll);
		outMaxs = fnMaxs(coll);
		outCollToWorld = fnXform(coll);
		return VRMath::IsFiniteVec(outMins) && VRMath::IsFiniteVec(outMaxs) && VRMath::IsFiniteMatrix3x4(outCollToWorld);
	}

	QAngle ConvertWorldAnglesForPlayerMoveParent(Game* game, C_BasePlayer* localPlayer, const QAngle& worldAngles)
	{
		if (!game || !game->m_BaseClient || !game->m_ClientEntityList || !localPlayer ||
		    !SigScanner::IsPlausibleUserPtr(reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(localPlayer) + 0x3F8), sizeof(uint32_t)))
		{
			return worldAngles;
		}
		const uint32_t hMoveParent = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(localPlayer) + 0x3F8);
		if (hMoveParent == SourceEntities::kInvalidEHandle)
			return worldAngles;
		void* moveParent = game->m_ClientEntityList->GetClientEntityFromHandle(static_cast<int>(hMoveParent));
		if (!moveParent || !SigScanner::IsPlausibleUserPtr(reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(moveParent) + 0x538), sizeof(matrix3x4_t)))
			return worldAngles;

		typedef void(__thiscall* tCalcAbsolutePosition)(void* ecx);
		SigScanner::ClientRanges().Update(game->m_BaseClient);
		if (!SigScanner::ClientRanges().IsRvaInCode(game->m_BaseClient, Offsets::ClientRva::CalcAbsolutePosition, 8u))
		{
			return worldAngles;
		}
		auto fnCalcAbsPos = reinterpret_cast<tCalcAbsolutePosition>(game->m_BaseClient + Offsets::ClientRva::CalcAbsolutePosition);
		fnCalcAbsPos(moveParent);
		const matrix3x4_t& parentToWorld = *reinterpret_cast<const matrix3x4_t*>(reinterpret_cast<uintptr_t>(moveParent) + 0x538);
		if (!VRMath::IsFiniteMatrix3x4(parentToWorld))
			return worldAngles;
		const QAngle localAng = VRMath::TransformAnglesToLocalSpace(worldAngles, parentToWorld);
		return (std::isfinite(localAng.x) && std::isfinite(localAng.y) && std::isfinite(localAng.z))
			? localAng
			: worldAngles;
	}

	void NotifyServerFieldChanged(uintptr_t baseSrv, void* entity, int fieldOffset)
	{
		if (!baseSrv || !SigScanner::IsPlausibleUserPtr(entity, 0x60u))
			return;
		if (*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(entity) + 0x58) != 0)
		{
			*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(entity) + 0x5C) |= 1u;
			return;
		}
		void* pEdict = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(entity) + 0x1C);
		if (pEdict)
		{
			SigScanner::ServerRanges().Update(baseSrv);
			if (!SigScanner::ServerRanges().IsRvaInCode(baseSrv, Offsets::ServerRva::NetworkStateChanged, 5u))
			{
				return;
			}
			typedef void(__thiscall* tNetworkStateChanged)(void* edictPtr, int offset);
			auto fnNetChanged = reinterpret_cast<tNetworkStateChanged>(baseSrv + Offsets::ServerRva::NetworkStateChanged);
			fnNetChanged(pEdict, fieldOffset);
		}
	}

	void* ServerEntityByIndex(int entIndex)
	{
		Game* game = Hooks::m_Game;
		if (!game || !game->m_BaseServer)
			return nullptr;

		// Clamp entity index strictly to the active server maxEntities (capped by kMaxReasonableEntities).
		const int rawMax = game->GetMaxEntities();
		const int maxEnts = (rawMax > 0)
			? std::min(rawMax, SourceEntities::kMaxReasonableEntities)
			: SourceEntities::kMaxReasonableEntities;
		if (entIndex <= 0 || entIndex >= maxEnts)
			return nullptr;

		SigScanner::ServerRanges().Update(game->m_BaseServer);
		const uintptr_t entListPtrAddr = game->m_BaseServer + Offsets::ServerRva::GlobalEntityList;
		if (!SigScanner::ServerRanges().IsReadable(reinterpret_cast<const void*>(entListPtrAddr), sizeof(uintptr_t), true))
			return nullptr;
		const uintptr_t entList = *reinterpret_cast<const uintptr_t*>(entListPtrAddr);
		const uintptr_t slotAddr = entList ? (entList + static_cast<uintptr_t>(entIndex) * 24u + 4u) : 0u;
		if (!SigScanner::IsPlausibleUserPtr(reinterpret_cast<const void*>(slotAddr), sizeof(void*)))
			return nullptr;
		void* ent = *reinterpret_cast<void* const*>(slotAddr);
		if (!SigScanner::IsPlausibleUserPtr(ent, 0x20u) ||
		    !Hooks::EntityIndex || Hooks::EntityIndex(ent) != entIndex)
		{
			return nullptr;
		}
		return ent;
	}

	void ResetCameraScreenCache()
	{
		s_CameraScreenResetPending.store(true, std::memory_order_release);
		s_ConsumedPhotoTakenSeq = s_ServerPhotoTakenSeq.load(std::memory_order_acquire);
	}

	void ResetLevelTransitionState(bool clearPlayerPtr)
	{
		if (clearPlayerPtr)
			s_PrevServerPlayer = nullptr;
		s_LastUseServerEntIndex = -1;
		s_HasCustomUseAngle = false;
		s_HandSel = HandUseSelection{};
		s_HandSelFrame = 0;
		s_WasFlashlightEquipped = false;
		s_LastCameraPhotoTime = {};
		s_ResetRenderStatePending.store(true, std::memory_order_release);
		s_ResetHandMatPending.store(true, std::memory_order_release);

		ResetServerTickFlashlightReloadTimer();
		ResetPinnedViewModelMaterials();
		ResetPhoneScreenPanelCache();
		VRGrab::OnObjectDropped(Hooks::m_VR);
		VRGrab::OnUseInputSuspended(true, false);
		VRGrab::NotifyServerUseControllerActive(false);
		VRGrab::ResetOpenHandPhysics();
		VRInventory::Reset();
		VRCameraFlash::Reset();
		ResetCameraScreenCache();
		VRHands::ResetVisualHandPhysics();
		(void)VRHands::ResetPhoneScreenTouch();
		VRHands::ResetFlashlightGripAnim();
		VRHands::ResetFingerInputState();
		InfraRender::SubtitlesOverlay::ResetMapState();
		VRAudio::OnLevelTransition();

		if (Hooks::m_VR)
		{
			Hooks::m_VR->ResetCalibrationOnLevelTransition();
			Hooks::m_VR->m_IsHoldingObject = false;
			Hooks::m_VR->m_FlashlightEquipped = false;
			Hooks::m_VR->m_FlashlightBeamOn = false;
			Hooks::m_VR->m_HasSuperFlashlight = false;
			Hooks::m_VR->m_RightHandEmpty = true;
			Hooks::m_VR->m_PhoneEquipped = false;
			Hooks::m_VR->m_StickCrouchActive = false;
			Hooks::m_VR->m_StickJumpActive = false;
			Hooks::m_VR->m_SprintActive = false;
			Hooks::m_VR->m_CameraZoomFactor = 1.0f;
			Hooks::m_VR->m_CameraZoomTarget = 1.0f;
			Hooks::m_VR->m_RoomscaleCmdActive = false;
			Hooks::m_VR->m_RoomscaleSyncAllowed = false;
			Hooks::m_VR->m_RoomscalePullVelXY = { 0.0f, 0.0f, 0.0f };
			Hooks::m_VR->m_RoomscaleStickVelXY = { 0.0f, 0.0f, 0.0f };
			Hooks::m_VR->ResetRealCrouchBaseline();
			Hooks::m_VR->m_PendingFlashlightBoost = false;
			Hooks::m_VR->m_PendingCameraReload = false;
			Hooks::m_VR->m_PendingFlashlightReload = false;
			Hooks::m_VR->m_PendingInstantCameraReload = false;
			Hooks::m_VR->m_PendingInstantFlashlightReload = false;
			Hooks::m_VR->m_AllowFlashlightReload = false;
			Hooks::m_VR->m_CameraReloadTicks = 0;
			Hooks::m_VR->m_ActiveVGuiScreen = nullptr;
			Hooks::m_VR->m_PendingVGuiMousePress = false;
			Hooks::m_VR->m_PendingVGuiMouseRelease = false;
		}
	}

	constexpr size_t kExpectedMainHookCount = 54u;

	template <typename Fn>
	void ForEachMainHook(Fn&& fn)
	{
		fn(Hooks::hkRenderView, "RenderView");
		fn(Hooks::hkDrawViewModels, "DrawViewModels");
		fn(Hooks::hkCreateMove, "CreateMove");
		fn(Hooks::hkCalcViewModelView, "CalcViewModelView");
		fn(Hooks::hkProcessUsercmds, "ProcessUsercmds");
		fn(Hooks::hkGetFOV, "GetFOV");
		fn(Hooks::hkGetDefaultFOV, "GetDefaultFOV");
		fn(Hooks::hkGetViewModelFOV, "GetViewModelFOV");
		fn(Hooks::hkEyeAngles, "EyeAngles");
		fn(Hooks::hkEyePosition, "EyePosition");
		fn(Hooks::hkUpdateFlashlight, "UpdateFlashlight");
		fn(Hooks::hkDrawModelExecute, "DrawModelExecute");
		fn(Hooks::hkUpdateObject, "UpdateObject");
		fn(Hooks::hkUpdateObjectVM, "UpdateObjectVM");
		fn(Hooks::hkFindUseEntity, "FindUseEntity");
		fn(Hooks::hkClientFindUseEntity, "ClientFindUseEntity");
		fn(Hooks::hkWeapon_ShootPosition, "Weapon_ShootPosition");
		fn(Hooks::hkCHudCrosshair_ShouldDraw, "CHudCrosshair_ShouldDraw");
		fn(Hooks::hkCameraPrimaryAttack, "CameraPrimaryAttack");
		fn(Hooks::hkCameraSecondaryAttack, "CameraSecondaryAttack");
		fn(Hooks::hkCameraItemPostFrame, "CameraItemPostFrame");
		fn(Hooks::hkHandsItemPostFrame, "HandsItemPostFrame");
		fn(Hooks::hkGetCarryDistance, "GetCarryDistance");
		fn(Hooks::hkGrabControllerSetTargetPosition, "GrabControllerSetTargetPosition");
		fn(Hooks::hkGetCarryVerticalOffset, "GetCarryVerticalOffset");
		fn(Hooks::hkViewModelShouldDraw, "ViewModelShouldDraw");
		fn(Hooks::hkFlashlightHideThink, "FlashlightHideThink");
		fn(Hooks::hkReloadFlashlight, "ReloadFlashlight");
		fn(Hooks::hkClientEyeAngles, "ClientEyeAngles");
		fn(Hooks::hkClientEyePosition, "ClientEyePosition");
		fn(Hooks::hkClientCameraThink, "ClientCameraThink");
		fn(Hooks::hkGetCursorPosition, "GetCursorPosition");
		fn(Hooks::hkVGuiScreenGetCursorPos, "VGuiScreenGetCursorPos");
		fn(Hooks::hkFindVGuiScreenUnderCursor, "FindVGuiScreenUnderCursor");
		fn(Hooks::hkCameraShouldFlash, "CameraShouldFlash");
		fn(Hooks::hkCameraOnPhotoTaken, "CameraOnPhotoTaken");
		fn(Hooks::hkCameraFlashlightUpdateLight, "CameraFlashlightUpdateLight");
		fn(Hooks::hkCameraScreenOnTick, "CameraScreenOnTick");
		fn(Hooks::hkCloseCaptionProcess, "CloseCaptionProcess");
		fn(Hooks::hkClientShutdown, "ClientShutdown");
		fn(Hooks::hkLevelInitPreEntity, "LevelInitPreEntity");
		fn(Hooks::hkLevelShutdown, "LevelShutdown");
		fn(Hooks::hkSurfaceIsCursorLocked, "SurfaceIsCursorLocked");
		fn(Hooks::hkPanelIsMouseInputEnabled, "PanelIsMouseInputEnabled");
		fn(Hooks::hkPanelPaintTraverse, "PanelPaintTraverse");
		fn(Hooks::hkGetBackBufferDimensions, "GetBackBufferDimensions");
		fn(Hooks::hkRenderGlowEffects, "RenderGlowEffects");
		fn(Hooks::hkComputeShadowDepthTextures, "ComputeShadowDepthTextures");
		fn(Hooks::hkUnlockAllShadowDepthTextures, "UnlockAllShadowDepthTextures");
		fn(Hooks::hkDetermineWaterRenderInfo, "DetermineWaterRenderInfo");
		fn(Hooks::hkWaterReflectionViewDrawInternal, "WaterReflectionViewDrawInternal");
		fn(Hooks::hkWaterRefractionViewDrawInternal, "WaterRefractionViewDrawInternal");
		fn(Hooks::hkBaseAnimatingGetAttachmentAngles, "BaseAnimatingGetAttachmentAngles");
		fn(Hooks::hkBaseAnimatingGetAttachmentMatrix, "BaseAnimatingGetAttachmentMatrix");
		fn(Hooks::hkFormatViewModelAttachment, "FormatViewModelAttachment");
		fn(Hooks::hkFlashlightUpdateLight, "FlashlightUpdateLight");
	}

	// Disables ONLY Hooks-owned targets (main hooks, DepthRange slots, TextureDownload) without
	// touching unrelated subsystems' MinHook hooks (VRAudio / display settings / background focus) (CR-16).
	bool DisableAllMainHooksWithFallback()
	{
		struct TargetEntry
		{
			LPVOID      target = nullptr;
			bool*       enabledFlag = nullptr;
			const char* name = nullptr;
			MH_STATUS   status = MH_OK;
			bool        failed = false;
		};
		std::array<TargetEntry, 72> entries{};
		size_t entryCount = 0;

		auto collectHook = [&](auto& hk, const char* name) {
			if (hk.pTarget && entryCount < entries.size())
			{
				entries[entryCount++] = { hk.pTarget, &hk.isEnabled, name, MH_OK, false };
			}
		};

		ForEachMainHook(collectHook);
		{
			std::lock_guard<std::mutex> lock(s_DepthRangeMutex);
			for (auto& slot : s_DepthRangeSlots)
				collectHook(slot.hook, "DepthRange");
		}
		{
			std::lock_guard<std::mutex> texLock(s_TextureDownloadMutex);
			collectHook(Hooks::hkTextureDownload, "TextureDownload");
		}

		if (entryCount == 0)
			return true;

		MH_STATUS batchStatus = MH_OK;
		bool allDisabled = true;
		{
			MinHookSync::ScopedBatchLock batchLock;
			bool anyQueued = false;
			for (size_t i = 0; i < entryCount; ++i)
			{
				const MH_STATUS qSt = MH_QueueDisableHook(entries[i].target);
				if (qSt == MH_OK)
					anyQueued = true;
				else if (qSt != MH_ERROR_DISABLED)
				{
					entries[i].status = qSt;
					entries[i].failed = true;
				}
			}
			if (anyQueued)
				batchStatus = MH_ApplyQueued();

			const bool needPerSlotFallback = (batchStatus != MH_OK);
			for (size_t i = 0; i < entryCount; ++i)
			{
				if (needPerSlotFallback || entries[i].failed)
				{
					MH_QueueDisableHook(entries[i].target);
					const MH_STATUS st = MH_DisableHook(entries[i].target);
					if (st == MH_OK || st == MH_ERROR_DISABLED)
					{
						entries[i].failed = false;
						entries[i].status = st;
					}
					else
					{
						entries[i].failed = true;
						entries[i].status = st;
						allDisabled = false;
					}
				}
			}
		}

		for (size_t i = 0; i < entryCount; ++i)
		{
			if (!entries[i].failed && entries[i].enabledFlag)
				*entries[i].enabledFlag = false;
		}

		// Perform all logging strictly outside mutexes.
		if (batchStatus != MH_OK)
		{
			VRLog::Warn("Hooks: MH_ApplyQueued(disable) returned %d; per-slot fallback %s.",
				static_cast<int>(batchStatus), allDisabled ? "succeeded" : "had failures");
		}
		for (size_t i = 0; i < entryCount; ++i)
		{
			if (entries[i].failed)
			{
				VRLog::Warn("Hooks: MH_DisableHook failed for %s (status=%d).",
					entries[i].name ? entries[i].name : "<unknown>",
					static_cast<int>(entries[i].status));
			}
		}
		return allDisabled;
	}

	void ApplyServerHooksPatches(Game* game)
	{
		if (!game || !game->m_BaseServer)
			return;
		const uintptr_t baseSrv = game->m_BaseServer;

		if (Hooks::hkUpdateObject.isEnabled)
		{
			constexpr uint8_t kOrigMinDist[6]  = { 0xD9, 0x80, 0x0C, 0x01, 0x00, 0x00 };
			constexpr uint8_t kPatchMinDist[6] = { 0xD9, 0xEE, 0x90, 0x90, 0x90, 0x90 };
			if (SigScanner::IsWithinModuleRange(baseSrv, Offsets::ServerRva::GrabUpdateObjectMinDistPatch, sizeof(kPatchMinDist)))
			{
				s_ServerGrabMinDistPatch.Apply(
					reinterpret_cast<void*>(baseSrv + Offsets::ServerRva::GrabUpdateObjectMinDistPatch), kPatchMinDist, sizeof(kPatchMinDist), kOrigMinDist, "CGrabController::UpdateObject_MinDist");
			}

			constexpr uint8_t kOrigPlayerRad[3]  = { 0xD8, 0x45, 0xA0 };
			constexpr uint8_t kPatchPlayerRad[3] = { 0x90, 0x90, 0x90 };
			if (SigScanner::IsWithinModuleRange(baseSrv, Offsets::ServerRva::GrabUpdateObjectPlayerRadPatch, sizeof(kPatchPlayerRad)))
			{
				s_ServerGrabPlayerRadPatch.Apply(
					reinterpret_cast<void*>(baseSrv + Offsets::ServerRva::GrabUpdateObjectPlayerRadPatch), kPatchPlayerRad, sizeof(kPatchPlayerRad), kOrigPlayerRad, "CGrabController::UpdateObject_PlayerRad");
			}
		}

		if (Hooks::hkReloadFlashlight.isEnabled)
		{
			constexpr uint8_t kOrigReloadGate[9]  = { 0xF6, 0x87, 0xA8, 0x00, 0x00, 0x00, 0x04, 0x0F, 0x84 };
			constexpr uint8_t kPatchReloadGate[9] = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xE9 };
			if (SigScanner::IsWithinModuleRange(baseSrv, Offsets::ServerRva::ReloadFlashlightGatePatch, sizeof(kPatchReloadGate)))
			{
				s_ServerReloadFlashlightPatch.Apply(
					reinterpret_cast<void*>(baseSrv + Offsets::ServerRva::ReloadFlashlightGatePatch), kPatchReloadGate, sizeof(kPatchReloadGate), kOrigReloadGate, "CBaseInfraWeapon::Reload_FlashlightGate");
			}
		}

		if (Hooks::hkUpdateObject.isEnabled || Hooks::hkUpdateObjectVM.isEnabled)
		{
			// Set server pickup ConVars cleanly through VEngineCvar007.
			VRCvar::WriteRawFloatByName("player_held_object_look_down_adjustment", 0.0f);
			VRCvar::WriteRawFloatByName("player_held_object_min_distance", 2.0f);
			VRCvar::WriteRawIntByName("player_hold_object_in_column", 0);
		}
	}

	void CleanupDepthRangeAndPatches(bool removeDepthHooks)
	{
		if (removeDepthHooks)
		{
			s_LastHookedDepthVtable.store(nullptr, std::memory_order_release);
			{
				std::lock_guard<std::mutex> lock(s_DepthRangeMutex);
				for (auto& slot : s_DepthRangeSlots)
				{
					if (slot.hook.pTarget)
					{
						slot.hook.removeHook();
						slot.target = nullptr;
					}
				}
			}
			{
				std::lock_guard<std::mutex> texLock(s_TextureDownloadMutex);
				if (Hooks::hkTextureDownload.pTarget)
					Hooks::hkTextureDownload.removeHook();
			}
		}

		s_CameraCopySkipPatch.Restore();
		s_ServerGrabMinDistPatch.Restore();
		s_ServerGrabPlayerRadPatch.Restore();
		s_ServerReloadFlashlightPatch.Restore();
	}
}

void Hooks::EnsureDepthRangeHooked(IMatRenderContext* ctx)
{
	if (!ctx || HooksInternal::g_HooksShuttingDown.load(std::memory_order_acquire))
		return;
	if (!SigScanner::IsPlausibleUserPtr(ctx, sizeof(void*)))
		return;
	void** vtable = *reinterpret_cast<void***>(ctx);
	if (!vtable)
		return;
	if (vtable == HooksInternal::s_LastHookedDepthVtable.load(std::memory_order_acquire))
		return;
	if (!SigScanner::IsReadableMemoryRange(ctx, sizeof(void*)) ||
	    !SigScanner::IsReadableMemoryRange(vtable, sizeof(void*) * 12u) ||
	    !SigScanner::IsExecutableCodePtr(vtable[11]))
	{
		HooksInternal::LogDepthRangeWarnThrottled("EnsureDepthRangeHooked: invalid/non-executable DepthRange slot", vtable);
		return;
	}

	void* target = vtable[11];
	std::lock_guard<std::mutex> lock(HooksInternal::s_DepthRangeMutex);
	if (HooksInternal::g_HooksShuttingDown.load(std::memory_order_acquire))
		return;
	for (size_t i = 0; i < HooksInternal::kMaxDepthRangeSlots; ++i)
	{
		if (HooksInternal::s_DepthRangeSlots[i].target == target)
		{
			HooksInternal::s_LastHookedDepthVtable.store(vtable, std::memory_order_release);
			return;
		}
	}
	for (size_t i = 0; i < HooksInternal::kMaxDepthRangeSlots; ++i)
	{
		if (!HooksInternal::s_DepthRangeSlots[i].target)
		{
			LPVOID detour = HooksInternal::GetDepthRangeDetourFunc(i);
			if (detour && HooksInternal::s_DepthRangeSlots[i].hook.createHook(target, detour))
			{
				if (HooksInternal::s_DepthRangeSlots[i].hook.enableHook())
				{
					HooksInternal::s_DepthRangeSlots[i].target = target;
					HooksInternal::s_LastHookedDepthVtable.store(vtable, std::memory_order_release);
					VRLog::Info("Hooked IMatRenderContext::DepthRange (slot %zu) cleanly.", i);
				}
				else
				{
					HooksInternal::s_DepthRangeSlots[i].hook.removeHook();
					HooksInternal::LogDepthRangeWarnThrottled("EnsureDepthRangeHooked: enableHook failed", target);
				}
			}
			else
			{
				HooksInternal::LogDepthRangeWarnThrottled("EnsureDepthRangeHooked: createHook failed", target);
			}
			return;
		}
	}
	HooksInternal::LogDepthRangeWarnThrottled("EnsureDepthRangeHooked: all DepthRange hook slots exhausted", target);
}

Hooks::Hooks(Game* game)
{
	m_Game = game;
	m_VR   = game ? game->m_VR : nullptr;
	HooksInternal::g_HooksShuttingDown.store(false, std::memory_order_seq_cst);
	HooksInternal::g_HooksReady.store(false, std::memory_order_seq_cst);
	HooksInternal::g_HooksSetupSucceeded.store(false, std::memory_order_seq_cst);
	HooksInternal::s_DetoursDrained.store(false, std::memory_order_release);
	HooksInternal::s_AudioDrained.store(false, std::memory_order_release);
	HooksInternal::s_ShutdownRan.store(false, std::memory_order_release);
	HooksInternal::s_SkippedMinHookUninit.store(false, std::memory_order_release);
	HooksInternal::s_LastHookedDepthVtable.store(nullptr, std::memory_order_release);

	// MH_Initialize may already have been called during early startup; tolerate ALREADY_INITIALIZED.
	const MH_STATUS mhStatus = MH_Initialize();
	if (mhStatus != MH_OK && mhStatus != MH_ERROR_ALREADY_INITIALIZED)
	{
		VRLog::Error("Hooks: MH_Initialize failed (%d); aborting hook setup.", static_cast<int>(mhStatus));
		return;
	}

	initSourceHooks();

	// Queue all resolved hooks and commit atomically under PatchSuspendMutex().
	size_t visitedMainHooks = 0;
	MH_STATUS applyStatus = MH_OK;
	{
		MinHookSync::ScopedBatchLock batchLock;
		HooksInternal::ForEachMainHook([&](auto& hk, const char*) {
			++visitedMainHooks;
			if (!hk.pTarget)
				return;
			const MH_STATUS qSt = hk.queueEnableHookLocked();
			if (qSt == MH_OK || qSt == MH_ERROR_ENABLED)
				hk.markEnabled();
		});
		applyStatus = MH_ApplyQueued();
	}

	if (visitedMainHooks != HooksInternal::kExpectedMainHookCount)
	{
		VRLog::Error("Hooks: ForEachMainHook visited %zu hooks (expected %zu); update ForEachMainHook!",
			visitedMainHooks, HooksInternal::kExpectedMainHookCount);
	}

	auto abortAndRollback = [&](const char* reason) {
		VRLog::Warn("Hooks: %s; rolling back hooks and patches.", reason);
		bool detoursDrained = false;
		bool audioDrained = false;
		ShutdownAndDrain(detoursDrained, audioDrained);
	};

	if (applyStatus != MH_OK)
	{
		char reasonBuf[96]{};
		std::snprintf(reasonBuf, sizeof(reasonBuf), "MH_ApplyQueued returned %d", static_cast<int>(applyStatus));
		abortAndRollback(reasonBuf);
		return;
	}

	// Fail closed to 2D flatscreen if essential stereo/input hooks could not be enabled.
	if (!hkRenderView.isEnabled || !hkCreateMove.isEnabled)
	{
		VRLog::Error("Hooks: required core hook(s) failed to enable (RenderView=%d, CreateMove=%d).",
			hkRenderView.isEnabled ? 1 : 0, hkCreateMove.isEnabled ? 1 : 0);
		abortAndRollback("required core VR hooks unavailable");
		return;
	}

	if (InfraVRStartup::IsShutdownRequested())
	{
		abortAndRollback("shutdown requested before patches/audio init");
		return;
	}

	if (hkDrawViewModels.isEnabled)
	{
		HooksInternal::ApplyCameraCopySkipPatch(m_Game);
	}
	HooksInternal::ApplyServerHooksPatches(m_Game);

	if (InfraVRStartup::IsShutdownRequested())
	{
		abortAndRollback("shutdown requested before audio init");
		return;
	}

	if (m_VR && m_Game)
	{
		VRAudio::Init(m_Game);
	}

	// Hooks are created and enabled in pass-through mode; Game::Game() calls Activate() strictly
	// AFTER publishing m_Initialized and g_GameAtomic (CR-18).
	HooksInternal::g_HooksSetupSucceeded.store(true, std::memory_order_seq_cst);
}

bool Hooks::IsReady() const noexcept
{
	return HooksInternal::g_HooksSetupSucceeded.load(std::memory_order_seq_cst) &&
	       !HooksInternal::g_HooksShuttingDown.load(std::memory_order_seq_cst);
}

void Hooks::Activate() noexcept
{
	if (HooksInternal::g_HooksSetupSucceeded.load(std::memory_order_seq_cst) &&
	    !HooksInternal::g_HooksShuttingDown.load(std::memory_order_seq_cst))
	{
		HooksInternal::g_HooksReady.store(true, std::memory_order_seq_cst);
	}
}

bool Hooks::ShouldUninitializeMinHookOnShutdown() noexcept
{
	return !HooksInternal::s_SkippedMinHookUninit.load(std::memory_order_acquire);
}

void Hooks::ShutdownAndDrain(bool& outDetoursDrained, bool& outAudioDrained)
{
	if (HooksInternal::s_ShutdownRan.exchange(true, std::memory_order_acq_rel))
	{
		outDetoursDrained = HooksInternal::s_DetoursDrained.load(std::memory_order_acquire);
		outAudioDrained   = HooksInternal::s_AudioDrained.load(std::memory_order_acquire);
		return;
	}

	// Disable hooks first, synchronize against lazy hook installers, wait for all in-flight detours
	// (including fOriginal pass-throughs) to drain, then drain audio and restore code patches.
	HooksInternal::g_HooksShuttingDown.store(true, std::memory_order_seq_cst);
	HooksInternal::g_HooksReady.store(false, std::memory_order_seq_cst);
	HooksInternal::g_HooksSetupSucceeded.store(false, std::memory_order_seq_cst);
	{
		std::lock_guard<std::mutex> depthLock(HooksInternal::s_DepthRangeMutex);
	}
	{
		std::lock_guard<std::mutex> texLock(HooksInternal::s_TextureDownloadMutex);
	}
	const bool allDisabled = HooksInternal::DisableAllMainHooksWithFallback();

	const ULONGLONG drainDeadline = GetTickCount64() + 2000ULL;
	while (HooksInternal::g_HooksInFlight.load(std::memory_order_seq_cst) > 0 &&
	       GetTickCount64() < drainDeadline)
	{
		Sleep(1);
	}
	// Short post-disable settle period to let any thread that crossed a detour jmp prior to
	// DisableHook increment g_HooksInFlight and finish its pass-through (CR-19).
	if (allDisabled && HooksInternal::g_HooksInFlight.load(std::memory_order_seq_cst) <= 0)
		Sleep(10);
	while (HooksInternal::g_HooksInFlight.load(std::memory_order_seq_cst) > 0 &&
	       GetTickCount64() < drainDeadline)
	{
		Sleep(1);
	}
	const int remaining = HooksInternal::g_HooksInFlight.load(std::memory_order_seq_cst);
	const bool drained = allDisabled && (remaining <= 0);
	if (!drained)
	{
		VRLog::Warn("Hooks::ShutdownAndDrain: failed to disable/drain detours (allDisabled=%d, remaining=%d); skipping trampoline removal and MH_Uninitialize.",
		            allDisabled ? 1 : 0, remaining);
	}

	outDetoursDrained = drained;
	HooksInternal::s_DetoursDrained.store(drained, std::memory_order_release);

	const bool audioDrained = VRAudio::Shutdown(drained);
	outAudioDrained = audioDrained;
	HooksInternal::s_AudioDrained.store(audioDrained, std::memory_order_release);
	const bool clientShutdownInFlight = (HooksInternal::g_ClientShutdownInFlight.load(std::memory_order_seq_cst) > 0);
	if (!drained || !audioDrained || clientShutdownInFlight)
		HooksInternal::s_SkippedMinHookUninit.store(true, std::memory_order_release);

	if (drained)
	{
		// Remove all drained main hooks so static Hook<T> slots are cleanly reset (CR-17).
		HooksInternal::ForEachMainHook([&](auto& hk, const char*) {
			if (!hk.pTarget)
				return;
			if (clientShutdownInFlight &&
			    static_cast<const void*>(&hk) == static_cast<const void*>(&Hooks::hkClientShutdown))
			{
				return;
			}
			hk.removeHook();
		});
		HooksInternal::CleanupDepthRangeAndPatches(true);
		HooksInternal::ResetPinnedViewModelMaterials();
		HooksInternal::ResetPhoneScreenPanelCache();
		InfraRender::SubtitlesOverlay::Shutdown();
		VRInventory::Reset();
		VRCameraFlash::Reset();
		HooksInternal::ResetCameraScreenCache();
		VRGrab::OnObjectDropped(m_VR);
		VRGrab::ResetOpenHandPhysics();
		VRHands::ResetVisualHandPhysics();
		(void)VRHands::ResetPhoneScreenTouch();
		VRHands::ResetFlashlightGripAnim();
		PinnedMaterialSlot::Shutdown();
		m_VR   = nullptr;
		m_Game = nullptr;
	}
	else
	{
		PinnedMaterialSlot::DisarmForShutdown();
		HooksInternal::s_CameraCopySkipPatch.Disarm();
		HooksInternal::s_ServerGrabMinDistPatch.Disarm();
		HooksInternal::s_ServerGrabPlayerRadPatch.Disarm();
		HooksInternal::s_ServerReloadFlashlightPatch.Disarm();
		VRLog::Warn("Hooks::ShutdownAndDrain: skipping destructive teardown because detours did not drain.");
	}
}

Hooks::~Hooks()
{
	bool detoursDrained = false;
	bool audioDrained = false;
	ShutdownAndDrain(detoursDrained, audioDrained);
}

int Hooks::initSourceHooks()
{
	Offsets* off = (m_Game && m_Game->m_Offsets) ? m_Game->m_Offsets : nullptr;
	if (!off)
		return 0;

	auto createVerified = [](auto& hk, const Offset& offset, void* detour, const char* label) {
		if (offset.address)
		{
			if (!hk.createHook(reinterpret_cast<LPVOID>(offset.address), detour))
				VRLog::Warn("Failed to create hook '%s' at 0x%p.", label, reinterpret_cast<void*>(offset.address));
		}
		else
		{
			VRLog::Warn("Hook '%s' target offset is 0 (signature miss).", label);
		}
	};

	createVerified(hkUpdateObject, off->UpdateObject, &dUpdateObject, "UpdateObject");
	createVerified(hkUpdateObjectVM, off->UpdateObjectVM, &dUpdateObjectVM, "UpdateObjectVM");
	createVerified(hkCHudCrosshair_ShouldDraw, off->CHudCrosshair_ShouldDraw, &dCHudCrosshair_ShouldDraw, "CHudCrosshair_ShouldDraw");
	createVerified(hkEyePosition, off->EyePosition, &dEyePosition, "EyePosition");
	createVerified(hkEyeAngles, off->EyeAngles, &dEyeAngles, "EyeAngles");
	createVerified(hkGetFOV, off->GetFOV, &dGetFOV, "GetFOV");
	createVerified(hkGetDefaultFOV, off->GetDefaultFOV, &dGetDefaultFOV, "GetDefaultFOV");
	createVerified(hkGetViewModelFOV, off->GetViewModelFOV, &dGetViewModelFOV, "GetViewModelFOV");
	createVerified(hkCreateMove, off->CreateMove, &dCreateMove, "CreateMove");
	createVerified(hkCalcViewModelView, off->CalcViewModelView, &dCalcViewModelView, "CalcViewModelView");
	createVerified(hkProcessUsercmds, off->ProcessUsercmds, &dProcessUsercmds, "ProcessUsercmds");
	createVerified(hkFindUseEntity, off->FindUseEntity, &dFindUseEntity, "FindUseEntity");
	createVerified(hkClientFindUseEntity, off->ClientFindUseEntity, &dClientFindUseEntity, "ClientFindUseEntity");
	createVerified(hkWeapon_ShootPosition, off->Weapon_ShootPosition, &dWeapon_ShootPosition, "Weapon_ShootPosition");
	createVerified(hkUpdateFlashlight, off->UpdateFlashlight, &dUpdateFlashlight, "UpdateFlashlight");
	createVerified(hkCameraPrimaryAttack, off->CameraPrimaryAttack, &dCameraPrimaryAttack, "CameraPrimaryAttack");
	createVerified(hkCameraSecondaryAttack, off->CameraSecondaryAttack, &dCameraSecondaryAttack, "CameraSecondaryAttack");
	createVerified(hkCameraItemPostFrame, off->CameraItemPostFrame, &dCameraItemPostFrame, "CameraItemPostFrame");
	createVerified(hkFlashlightHideThink, off->FlashlightHideThink, &dFlashlightHideThink, "FlashlightHideThink");
	createVerified(hkReloadFlashlight, off->ReloadFlashlight, &dReloadFlashlight, "ReloadFlashlight");
	createVerified(hkClientEyeAngles, off->ClientEyeAngles, &dClientEyeAngles, "ClientEyeAngles");
	createVerified(hkClientEyePosition, off->ClientEyePosition, &dClientEyePosition, "ClientEyePosition");
	createVerified(hkClientCameraThink, off->ClientCameraThink, &dClientCameraThink, "ClientCameraThink");
	createVerified(hkVGuiScreenGetCursorPos, off->VGuiScreenGetCursorPos, &dVGuiScreenGetCursorPos, "VGuiScreenGetCursorPos");
	createVerified(hkFindVGuiScreenUnderCursor, off->FindVGuiScreenUnderCursor, &dFindVGuiScreenUnderCursor, "FindVGuiScreenUnderCursor");
	createVerified(hkCameraShouldFlash, off->CameraShouldFlash, &dCameraShouldFlash, "CameraShouldFlash");
	createVerified(hkCameraOnPhotoTaken, off->CameraOnPhotoTaken, &dCameraOnPhotoTaken, "CameraOnPhotoTaken");
	createVerified(hkCameraFlashlightUpdateLight, off->CameraFlashlightUpdateLight, &dCameraFlashlightUpdateLight, "CameraFlashlightUpdateLight");
	createVerified(hkRenderView, off->RenderView, &dRenderView, "RenderView");
	createVerified(hkDrawViewModels, off->DrawViewModels, &dDrawViewModels, "DrawViewModels");
	createVerified(hkCameraScreenOnTick, off->CameraScreenOnTick, &dCameraScreenOnTick, "CameraScreenOnTick");
	createVerified(hkCloseCaptionProcess, off->CloseCaptionProcess, &dCloseCaptionProcess, "CloseCaptionProcess");

	auto hookVtableSlot = [](void* iface, size_t slot, auto& hk, void* detour) {
		if (void* fn = SigScanner::ResolveVtableFn<void*>(iface, slot))
			hk.createHook(fn, detour);
	};

	hookVtableSlot(m_Game->m_BaseClientDll,  4,   hkClientShutdown,           &dClientShutdown);
	hookVtableSlot(m_Game->m_BaseClientDll,  5,   hkLevelInitPreEntity,       &dLevelInitPreEntity);
	hookVtableSlot(m_Game->m_BaseClientDll,  8,   hkLevelShutdown,            &dLevelShutdown);
	hookVtableSlot(m_Game->m_VguiSurface,    107, hkSurfaceIsCursorLocked,    &dSurfaceIsCursorLocked);
	hookVtableSlot(m_Game->m_VguiPanel,      34,  hkPanelIsMouseInputEnabled, &dPanelIsMouseInputEnabled);
	hookVtableSlot(m_Game->m_VguiPanel,      41,  hkPanelPaintTraverse,       &dPanelPaintTraverse);
	hookVtableSlot(m_Game->m_MaterialSystem, 33,  hkGetBackBufferDimensions,  &dGetBackBufferDimensions);

	if (m_Game->m_BaseServer)
	{
		createVerified(hkHandsItemPostFrame, off->HandsItemPostFrame, &dHandsItemPostFrame, "HandsItemPostFrame");
		createVerified(hkGetCarryDistance, off->GetCarryDistance, &dGetCarryDistance, "GetCarryDistance");
		createVerified(hkGetCarryVerticalOffset, off->GetCarryVerticalOffset, &dGetCarryVerticalOffset, "GetCarryVerticalOffset");
		createVerified(hkGrabControllerSetTargetPosition, off->GrabControllerSetTargetPos, &dGrabControllerSetTargetPosition, "GrabControllerSetTargetPosition");
	}

	if (m_Game->m_BaseClient)
	{
		createVerified(hkViewModelShouldDraw, off->ViewModelShouldDraw, &dViewModelShouldDraw, "ViewModelShouldDraw");
		createVerified(hkRenderGlowEffects, off->RenderGlowEffects, &dRenderGlowEffects, "RenderGlowEffects");
		createVerified(hkDetermineWaterRenderInfo, off->DetermineWaterRenderInfo, &dDetermineWaterRenderInfo, "DetermineWaterRenderInfo");
		createVerified(hkWaterReflectionViewDrawInternal, off->WaterReflectionViewDrawInternal, &dWaterReflectionViewDrawInternal, "WaterReflectionViewDrawInternal");
		createVerified(hkWaterRefractionViewDrawInternal, off->WaterRefractionViewDrawInternal, &dWaterRefractionViewDrawInternal, "WaterRefractionViewDrawInternal");
		createVerified(hkBaseAnimatingGetAttachmentAngles, off->BaseAnimatingGetAttachmentAngles, &dBaseAnimatingGetAttachmentAngles, "BaseAnimatingGetAttachmentAngles");
		createVerified(hkBaseAnimatingGetAttachmentMatrix, off->BaseAnimatingGetAttachmentMatrix, &dBaseAnimatingGetAttachmentMatrix, "BaseAnimatingGetAttachmentMatrix");
		createVerified(hkFormatViewModelAttachment, off->FormatViewModelAttachment, &dFormatViewModelAttachment, "FormatViewModelAttachment");
		createVerified(hkFlashlightUpdateLight, off->FlashlightUpdateLight, &dFlashlightUpdateLight, "FlashlightUpdateLight");

		// Pair ComputeShadowDepthTextures + UnlockAllShadowDepthTextures only when CClientShadowMgr::PreRender
		// (+0x38) is verified as a pure ret (0xC3) so deferring unlock from Eye 1 -> Eye 2 is provably safe.
		if (off->ComputeShadowDepthTextures.address)
		{
			void* const* pShadowMgrSlot = reinterpret_cast<void* const*>(m_Game->m_BaseClient + Offsets::ClientRva::ClientShadowMgrGlobal);
			void* shadowMgr = SigScanner::IsReadableMemoryRange(pShadowMgrSlot, sizeof(void*)) ? *pShadowMgrSlot : nullptr;
			void* preRenderFn = shadowMgr ? SigScanner::ResolveVtableFn<void*>(shadowMgr, 14u) : nullptr; // +0x38
			void* unlockFn    = shadowMgr ? SigScanner::ResolveVtableFn<void*>(shadowMgr, 31u) : nullptr; // +0x7C
			if (preRenderFn && unlockFn &&
			    SigScanner::IsReadableMemoryRange(preRenderFn, 1u) &&
			    *reinterpret_cast<const uint8_t*>(preRenderFn) == 0xC3u)
			{
				if (hkUnlockAllShadowDepthTextures.createHook(unlockFn, &dUnlockAllShadowDepthTextures))
				{
					createVerified(hkComputeShadowDepthTextures, off->ComputeShadowDepthTextures, &dComputeShadowDepthTextures, "ComputeShadowDepthTextures");
					if (!hkComputeShadowDepthTextures.pTarget)
						hkUnlockAllShadowDepthTextures.removeHook();
				}
			}
			else
			{
				VRLog::Warn("Skipping stereo shadow-depth reuse hook: CClientShadowMgr PreRender/Unlock validation failed.");
			}
		}
	}

	hookVtableSlot(m_Game->GetInterface("engine.dll", "VEngineModel016"), 19, hkDrawModelExecute, &dDrawModelExecute);
	hookVtableSlot(m_Game->GetInterface("inputsystem.dll", "InputSystemVersion001"), 45, hkGetCursorPosition, &dGetCursorPosition);

	EntityIndex = reinterpret_cast<tEntindex>(off->CBaseEntity_entindex.address);
	return 1;
}
