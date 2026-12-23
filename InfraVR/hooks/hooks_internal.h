#pragma once

#include "hooks_manager.h"
#include "../engine/sigscanner.h"
#include "../engine/source_entities.h"
#include "../engine/source_materials.h"
#include "../gameplay/vr_grab.h"
#include "../gameplay/vr_inventory.h"
#include "../vr/vr_session.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace HooksInternal
{
	enum class HandSelState : int
	{
		None = 0,
		Skipped,
		Valid
	};

	struct HandUseSelection
	{
		std::chrono::steady_clock::time_point time{};
		HandSelState state = HandSelState::None;
		void*        clientEnt = nullptr;
		int          entIndex = -1;
		bool         leftHand = false;
		bool         isButton = false;
		bool         isRayAim = false;
		Vector       rayOrigin{ 0.0f, 0.0f, 0.0f };
		Vector       hitPos{ 0.0f, 0.0f, 0.0f };
	};

	// Shared cross-module state across hooks_{manager,render,input,ui,client}.cpp
	extern uint64_t     s_RenderFrameId;
	extern HandUseSelection s_HandSel;
	extern uint64_t     s_HandSelFrame;

	extern std::atomic<bool> g_HooksReady;
	extern std::atomic<bool> g_HooksShuttingDown;
	extern std::atomic<int>  g_HooksInFlight;
	extern std::atomic<int>  g_ClientShutdownInFlight;
	extern std::atomic<bool> s_SkippedMinHookUninit;
	extern std::mutex        s_TextureDownloadMutex;

	class ScopedHookCall
	{
	public:
		ScopedHookCall() noexcept
		{
			g_HooksInFlight.fetch_add(1, std::memory_order_seq_cst);
			m_Active = (!g_HooksShuttingDown.load(std::memory_order_seq_cst) &&
			            g_HooksReady.load(std::memory_order_seq_cst));
		}
		~ScopedHookCall() noexcept
		{
			g_HooksInFlight.fetch_sub(1, std::memory_order_seq_cst);
		}
		bool IsActive() const noexcept { return m_Active; }
		ScopedHookCall(const ScopedHookCall&) = delete;
		ScopedHookCall& operator=(const ScopedHookCall&) = delete;
	private:
		bool m_Active = false;
	};

	extern bool         s_HasCustomUseAngle;
	extern QAngle       s_CustomUseAngle;
	extern int          s_LastUseServerEntIndex;
	extern void*        s_PrevServerPlayer;
	extern bool         s_WasFlashlightEquipped;
	extern std::chrono::steady_clock::time_point s_LastCameraPhotoTime;
	extern std::atomic<uint32_t> s_ServerPhotoTakenSeq;
	extern uint32_t     s_ConsumedPhotoTakenSeq;
	extern std::atomic<bool> s_CameraScreenResetPending;
	extern bool         s_UpdateCameraScreenOnEye1;
	extern std::atomic<bool> s_ResetRenderStatePending;
	extern std::atomic<bool> s_ResetHandMatPending;

	// Thread-local scoped flags replacing RWX .text patches
	extern thread_local bool t_ForceFullViewmodelDepth;
	extern thread_local bool t_ForceVGuiCursorUnlocked;
	extern thread_local bool t_UseComputerFovForVGui;
	extern thread_local bool t_OverrideBackBufferForVRPost;
	extern thread_local int  t_VRPostWidth;
	extern thread_local int  t_VRPostHeight;

	// SafePatchSite slots for one-time non-RWX binary sites (restored cleanly in ~Hooks)
	extern SafePatchSite s_CameraCopySkipPatch;
	extern SafePatchSite s_ServerGrabMinDistPatch;
	extern SafePatchSite s_ServerGrabPlayerRadPatch;
	extern SafePatchSite s_ServerReloadFlashlightPatch;

	// Helpers shared across split TUs
	bool   ContainsCaseInsensitive(const char* haystack, const char* needle);
	QAngle DirToQAngle(const Vector& dir);
	QAngle ConvertWorldAnglesForPlayerMoveParent(Game* game, C_BasePlayer* localPlayer, const QAngle& worldAngles);
	void*  GetLocalPlayerVehicleEntity(Game* game, C_BasePlayer* localPlayer);
	bool   GetClientEntityWorldYaw(Game* game, void* ent, float& outYawDeg);
	bool   IsLocalPlayerInIntroChair(Game* game, C_BasePlayer* localPlayer);
	const char* GetClientEntityNetworkName(void* ent);
	bool   QueryClientEntityOBB(void* ent, Vector& outMins, Vector& outMaxs, matrix3x4_t& outCollToWorld);
	void   NotifyServerFieldChanged(uintptr_t baseSrv, void* entity, int fieldOffset);
	void*  ServerEntityByIndex(int entIndex);
	void   ResetCameraScreenCache();
	void   ResetLevelTransitionState(bool clearPlayerPtr);
	void   CleanupDepthRangeAndPatches(bool removeDepthHooks);
	void   SyncAndPrePinViewModelMaterialsOnMainThread(IMaterialSystem* matSys, bool phoneEquipped, bool resetHandMatCheck);
	void   ResetPinnedViewModelMaterials();
	void   ResetPhoneScreenPanelCache();
	void   ResetServerTickFlashlightReloadTimer() noexcept;

	using tFlipCullMode = void(__thiscall*)(void* thisptr);

	inline tFlipCullMode ResolveFlipCullMode(void* ctx) noexcept
	{
		static SigScanner::VtableSlotCache<> s_Cache;
		return s_Cache.Resolve<tFlipCullMode>(ctx, 41u);
	}

	struct ClientVm0WeaponInfo
	{
		uintptr_t vtable = 0u;
		bool      isEmptyHands = true;
		bool      isPhone = false;
		bool      isCamera = false;
	};

	inline ClientVm0WeaponInfo ClassifyClientVm0Weapon(uintptr_t baseClient, void* clientWeapon) noexcept
	{
		ClientVm0WeaponInfo info{};
		if (!baseClient)
			return info;
		if (SigScanner::IsPlausibleUserPtr(clientWeapon, sizeof(uintptr_t)))
			info.vtable = *reinterpret_cast<const uintptr_t*>(clientWeapon);
		const uintptr_t handsVt  = baseClient + Offsets::ClientRva::HandsWeaponVtable;
		const uintptr_t phoneVt  = baseClient + Offsets::ClientRva::PhoneWeaponVtable;
		const uintptr_t cameraVt = baseClient + Offsets::ClientRva::CameraWeaponVtable;
		info.isEmptyHands = (clientWeapon == nullptr) || (info.vtable == handsVt);
		info.isPhone      = (clientWeapon != nullptr) && (info.vtable == phoneVt);
		info.isCamera     = (clientWeapon != nullptr) && (info.vtable == cameraVt);
		return info;
	}

	// Patches the bare-hand viewmodel path returned by CBaseCombatWeapon::GetViewModel(0).
	inline void PatchWeaponViewModelString(void* weapon, size_t getVmVtableOffset, const char* targetModel)
	{
		if (!weapon || !targetModel)
			return;
		using tGetViewModelStr = char* (__thiscall*)(void*, int);
		static SigScanner::VtableSlotCache<> s_GetVmCache;
		auto fnGetViewModelStr = s_GetVmCache.ResolveByOffset<tGetViewModelStr>(weapon, getVmVtableOffset);
		if (!fnGetViewModelStr)
			return;
		char* szViewModel = fnGetViewModelStr(weapon, 0);
		if (SigScanner::IsPlausibleUserPtr(szViewModel, 80u) &&
		    _stricmp(szViewModel, targetModel) != 0 &&
		    SigScanner::IsWritableMemoryRange(szViewModel, 80u))
		{
			strcpy_s(szViewModel, 80, targetModel);
		}
	}

	inline bool ShouldResetWeaponViewModelSequence(bool isCamera, bool isPhone, int seq) noexcept
	{
		if (isCamera)
			return (seq == 3 || seq == 4 || seq == 5);
		if (isPhone)
			return (seq == 5 || seq == 6);
		return false;
	}

	template <typename FnSendSeq>
	inline bool ResetWeaponViewModelSequenceIfNeeded(
		void* vm0, uintptr_t seqOffset, bool isCamera, bool isPhone, FnSendSeq&& fnSendSeq)
	{
		if (!vm0 || !fnSendSeq)
			return false;
		const int curSeq = *reinterpret_cast<const int*>(reinterpret_cast<uintptr_t>(vm0) + seqOffset);
		if (!ShouldResetWeaponViewModelSequence(isCamera, isPhone, curSeq))
			return false;
		fnSendSeq(vm0, 0);
		return true;
	}

	inline const char* SelectVm1HandModel(IModelInfo* modelInfo, bool flashlightEquipped, bool hasSuperFlashlight)
	{
		if (!flashlightEquipped && modelInfo &&
		    modelInfo->GetModelIndex("models/weapons/v_phone.mdl") != -1)
		{
			return "models/weapons/v_phone.mdl";
		}
		return hasSuperFlashlight ? "models/weapons/v_superlight.mdl" : "models/weapons/v_light.mdl";
	}

	inline void InjectVGuiScreenMouseButtons(void* screen, bool& pendingPress, bool& pendingRelease)
	{
		if (!SigScanner::IsPlausibleUserPtr(screen, 0xAC1u))
			return;
		*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(screen) + 0xAC0) = 0;
		if (pendingPress)
		{
			*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(screen) + 0xA98) |= 1;
			pendingPress = false;
		}
		if (pendingRelease)
		{
			*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(screen) + 0xA9C) |= 1;
			pendingRelease = false;
		}
	}

	template <typename FnOrig>
	inline bool RunPickupUpdate(
		Game* game,
		VR* vr,
		void* ecx,
		void* pPlayer,
		float flError,
		bool isViewModelUpdate,
		bool bIsTeleport,
		FnOrig&& fnOrig)
	{
		VRGrabUpdateScope scope{};
		float effectiveError = flError;
		if (!VRGrab::BeginPickupUpdate(game, vr, ecx, pPlayer, scope, effectiveError))
			return false;

		struct ScopeExit
		{
			Game* g;
			VR* v;
			VRGrabUpdateScope& s;
			bool vmUpdate;
			bool done = false;
			~ScopeExit()
			{
				if (!done)
					VRGrab::EndPickupUpdate(g, v, false, vmUpdate, s);
			}
		} exitGuard{ game, vr, scope, isViewModelUpdate };

		const bool value = fnOrig(effectiveError);
		if (value && ecx && vr && vr->m_IsVREnabled && !VRGrab::WasSetTargetPositionCalledInScope())
		{
			Hooks::dGrabControllerSetTargetPosition(
				ecx, nullptr, scope.preTargetPos, scope.preTargetAng, isViewModelUpdate ? false : bIsTeleport);
		}

		exitGuard.done = true;
		VRGrab::EndPickupUpdate(game, vr, value, isViewModelUpdate, scope);
		return value;
	}
}
