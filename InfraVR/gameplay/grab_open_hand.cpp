#include "grab_internal.h"
#include "../core/log.h"
#include "../core/vr_math.h"
#include "../engine/game.h"
#include "../vr/vr_session.h"

#include <vector>

namespace
{
	using namespace VRGrabInternal;

	enum class OpenHandEntClassKind : uint8_t
	{
		Other       = 0,
		TouchButton = 1,
		Door        = 2
	};

	struct OpenHandEntCacheEntry
	{
		void*                ent = nullptr;
		uint32_t             serial = 0u;
		const char*          clsPtr = nullptr;
		uint8_t              readable = 0u;
		uint8_t              isBrushPhysbox = 0u;
		OpenHandEntClassKind clsKind = OpenHandEntClassKind::Other;
	};

	std::vector<OpenHandEntCacheEntry> s_EntClassCache;
	void*    s_EntCachePhysEnv = nullptr;
	void*    s_EntCacheWorldEnt = nullptr;
	uint32_t s_EntCacheWorldSerial = 0u;

	template <typename T>
	inline T OH_FnFast(const void* obj, uintptr_t offset, bool objPreValidated)
	{
		if (!obj)
			return nullptr;
		if (!objPreValidated &&
		    !IsPtrInCachedServerReadable(obj, sizeof(uintptr_t)) &&
		    !SigScanner::IsReadableMemoryRange(obj, sizeof(uintptr_t)))
		{
			return nullptr;
		}
		const uintptr_t vtbl = *reinterpret_cast<const uintptr_t*>(obj);
		if (!vtbl)
			return nullptr;
		const void* slotAddr = reinterpret_cast<const void*>(vtbl + offset);
		if (!IsPtrInCachedServerReadable(slotAddr, sizeof(uintptr_t)) &&
		    !SigScanner::IsReadableMemoryRange(slotAddr, sizeof(uintptr_t)))
		{
			return nullptr;
		}
		T fn = *reinterpret_cast<T const*>(slotAddr);
		if (!fn)
			return nullptr;
		if (!IsPtrInCachedServerCode(reinterpret_cast<const void*>(fn), 1u) &&
		    !SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(fn), 1u))
		{
			return nullptr;
		}
		return fn;
	}

	inline OpenHandEntClassKind ClassifyServerClassname(const char* cls)
	{
		if (!OH_IsValidClassnamePtr(cls) || cls[0] == '\0')
			return OpenHandEntClassKind::Other;
		if ((cls[0] == 'f' || cls[0] == 'i' || cls[0] == 'p') && OH_IsTouchButtonClassName(cls))
			return OpenHandEntClassKind::TouchButton;
		if ((cls[0] == 'f' || cls[0] == 'p') && OH_IsDoorClassName(cls))
			return OpenHandEntClassKind::Door;
		return OpenHandEntClassKind::Other;
	}

	typedef bool  (__thiscall* tOH_Bool)(void*);
	typedef int   (__thiscall* tOH_Int)(void*);
	typedef void  (__thiscall* tOH_Void)(void*);
	typedef void* (__thiscall* tOH_Ptr)(void*);
	typedef float (__thiscall* tOH_Float)(void*);
	typedef void  (__thiscall* tOH_GetVelocity)(void*, Vector*, Vector*);
	typedef void  (__thiscall* tOH_ForceOffset)(void*, const Vector&, const Vector&);
	typedef void  (__thiscall* tOH_Use)(void*, void*, void*, int, float);
	typedef void  (__thiscall* tOH_Ent)(void*);

	constexpr float    kHandEffectiveMassKg        = 2.0f;
	constexpr float    kHandRestitution            = 0.2f;
	constexpr float    kHeavyPropMinSwatSpeed      = 14.0f;   // units/s (~32 cm/s) for heavy props (> 15 kg)
	constexpr float    kLightPropMinSwatSpeed      = 28.0f;   // units/s (~65 cm/s) deliberate swat for light props
	constexpr float    kMaxClosingSpeed            = 450.0f;
	constexpr float    kDoorTouchEngageRadius      = 0.65f;   // ~1.5 cm from door surface for gentle palm/finger touch
	constexpr float    kDoorTouchReleaseRadius     = 2.50f;   // ~6 cm re-arm hysteresis
	constexpr uint64_t kDoorTouchClearMs           = 120ULL;
	constexpr uint64_t kDoorCooldownMs             = 1100ULL;
	constexpr int      kMaxImpulsesPerHand         = 8;

	constexpr float    kButtonTouchEngageRadius    = 0.36f;   // ~8.3 mm fingertip-pad radius (exceeds distal phalanx box corner)
	constexpr float    kButtonTouchReleaseRadius   = 0.42f;   // ~9.7 mm exterior release hysteresis (~1.4 mm outside engage)
	constexpr float    kButtonRetractUnlatchDist   = 0.16f;   // ~3.7 mm real-finger pullback to unlatch even while over-penetrating wall
	constexpr float    kButtonRepressPushDist      = 0.14f;   // ~3.2 mm forward push stroke after retract-unlatch to fire next click
	constexpr float    kMomentaryRetractUnlatchDist = 0.85f;  // ~20 mm deliberate pullback for momentary hold buttons
	constexpr uint64_t kButtonTouchClearMs         = 15ULL;
	constexpr uint64_t kButtonTouchCooldownMs      = 110ULL;
	constexpr uint64_t kButtonHandGlobalCooldownMs = 80ULL;
	constexpr float    kButtonMinApproachSpeed     = 0.45f;   // ~1 cm/s gentle intentional press
}

namespace VRGrab
{
	using namespace VRGrabInternal;

	void UpdateOpenHandPhysics(Game* game, VR* vr, void* pServerPlayer)
	{
		VRPerf::ScopedTimer perfOpenHand(VRPerf::OpenHand);
		if (game && vr && vr->m_IsVREnabled)
		{
			// Keep player_held_object_use_view_model == 0 and m_bUsingVMGrab == 0 on every server tick
			// before the very first pickup so AttachEntity never enters Source Engine's singleplayer VM-grab path.
			NeutralizeVMGrabAndClientClone(game, vr, nullptr, pServerPlayer);
		}

		if (!game || !vr || !vr->m_IsVREnabled || vr->m_In3DViewControlMenu ||
			!game->m_BaseServer || !pServerPlayer)
		{
			ResetOpenHandPhysics();
			return;
		}

		UpdateCachedServerModuleBounds(game->m_BaseServer);

		uintptr_t entArr = 0;
		if (!IsRvaInCachedServerImage(game->m_BaseServer, Offsets::ServerRva::PhysicsEnvironment, sizeof(void*)) ||
			!TryGetServerEntArrayBase(game, entArr))
		{
			ResetOpenHandPhysics();
			return;
		}

		void* physEnv = *reinterpret_cast<void* const*>(game->m_BaseServer + Offsets::ServerRva::PhysicsEnvironment);
		if (!physEnv)
		{
			ResetOpenHandPhysics();
			return;
		}

		// Entity slot 0 is worldspawn; its (pointer, serial) changes on every level load / save-reload.
		std::lock_guard<std::recursive_mutex> ohLock(s_OpenHandMutex);
		const int maxEnts = GetMaxEntitiesLimit(game);
		const bool entArrPreValidated = ValidateServerEntInfoArray(entArr, maxEnts);
		void* worldEnt = nullptr;
		uint32_t worldSerial = 0u;
		if (!TryReadServerEntInfoFromArray(entArr, maxEnts, 0, worldEnt, &worldSerial, entArrPreValidated))
		{
			ResetOpenHandPhysics();
			return;
		}

		if (!s_OpenHand.keyValid || s_OpenHand.physEnv != physEnv || s_OpenHand.worldEnt != worldEnt ||
			s_OpenHand.worldSerial != worldSerial || s_OpenHand.player != pServerPlayer)
		{
			if (s_OpenHand.keyValid)
				ClearDoorAndImpulseCooldowns();
			s_OpenHand = OpenHandState{};
			s_OpenHand.keyValid = true;
			s_OpenHand.physEnv = physEnv;
			s_OpenHand.worldEnt = worldEnt;
			s_OpenHand.worldSerial = worldSerial;
			s_OpenHand.player = pServerPlayer;
			s_EntClassCache.clear();
			s_EntCachePhysEnv = nullptr;
			s_EntCacheWorldEnt = nullptr;
			s_EntCacheWorldSerial = 0u;
		}

		if (s_EntCachePhysEnv != physEnv ||
		    s_EntCacheWorldEnt != worldEnt ||
		    s_EntCacheWorldSerial != worldSerial ||
		    s_EntClassCache.size() != static_cast<size_t>(maxEnts))
		{
			s_EntClassCache.assign(static_cast<size_t>(maxEnts), OpenHandEntCacheEntry{});
			s_EntCachePhysEnv = physEnv;
			s_EntCacheWorldEnt = worldEnt;
			s_EntCacheWorldSerial = worldSerial;
		}

		if (!s_OpenHand.traceQueried)
		{
			s_OpenHand.traceQueried = true;
			s_OpenHand.srvTrace = reinterpret_cast<IEngineTrace*>(
				game->GetInterface("engine.dll", "EngineTraceServer004"));
			if (!s_OpenHand.srvTrace)
			{
				s_OpenHand.srvTrace = reinterpret_cast<IEngineTrace*>(
					game->GetInterface("engine.dll", "EngineTraceServer003"));
			}
			if (!s_OpenHand.srvTrace)
			{
				static bool s_LoggedMissingSrvTrace = false;
				if (!s_LoggedMissingSrvTrace)
				{
					s_LoggedMissingSrvTrace = true;
					VRLog::Warn("OpenHand: EngineTraceServer004/003 unavailable; falling back to OBB checks");
				}
			}
		}

		// Never touch the environment from inside a physics callback / simulation step.
		static SigScanner::VtableSlotCache<> s_InSimCache;
		const auto fnInSim = s_InSimCache.ResolveByOffset<tOH_Bool>(physEnv, kEnvIsInSimulation);
		if (fnInSim && fnInSim(physEnv))
			return;

		const uint64_t nowMs = GetTickCount64();
		int heldIdx = -1;
		if (vr->m_IsHoldingObject)
		{
			std::lock_guard<std::recursive_mutex> grabLock(s_SrvGrabMutex);
			heldIdx = s_SrvGrab.heldEntIndex;
		}
		const uint64_t lastDropMs = s_LastPropDropMs.load(std::memory_order_relaxed);
		const int recentlyDroppedIdx = (lastDropMs != 0ULL && nowMs >= lastDropMs && (nowMs - lastDropMs) < 200ULL)
			? s_LastDroppedEntIdx.load(std::memory_order_relaxed)
			: -1;
		static void* s_LastValidatedOpenHandPlayer = nullptr;
		const bool playerGroundReadable = (pServerPlayer != nullptr) &&
			(pServerPlayer == s_LastValidatedOpenHandPlayer ||
			 (SigScanner::IsReadableMemoryRange(
				 pServerPlayer, SourceEntities::kServerPlayerGroundEntityOffset + sizeof(uint32_t)) &&
			  ((s_LastValidatedOpenHandPlayer = pServerPlayer) != nullptr)));
		const uint32_t groundHandle = playerGroundReadable
			? *reinterpret_cast<const uint32_t*>(
				reinterpret_cast<uintptr_t>(pServerPlayer) + SourceEntities::kServerPlayerGroundEntityOffset)
			: SourceEntities::kInvalidEHandle;
		const int groundIdx = SourceEntities::DecodeEHandleIndex(groundHandle, maxEnts);
		const void* calcAbsPtr = reinterpret_cast<const void*>(game->m_BaseServer + Offsets::ServerRva::CalcAbsolutePosition);
		const bool calcAbsFastOk =
			IsPtrInCachedServerCode(calcAbsPtr, 16u) &&
			(*reinterpret_cast<const uint8_t*>(calcAbsPtr) != 0x00u) &&
			(*reinterpret_cast<const uint8_t*>(calcAbsPtr) != 0xCCu);
		const tOH_Ent fnCalcAbsPosition = (calcAbsFastOk || HasExecutableFn(game->m_BaseServer, Offsets::ServerRva::CalcAbsolutePosition))
			? reinterpret_cast<tOH_Ent>(calcAbsPtr)
			: nullptr;

		struct PendingButtonRelease
		{
			uint32_t idx = 0;
			uint32_t serial = 0;
			void* ent = nullptr;
			tOH_Use fnUse = nullptr;
		};
		struct BestDoorTouch
		{
			bool valid = false;
			uint32_t idx = 0;
			uint32_t serial = 0;
			void* ent = nullptr;
			tOH_Use fnUse = nullptr;
			float dist = 1e30f;
			float impactSpeedUnits = 0.0f;
		};
		struct PendingPropImpulse
		{
			uint32_t idx = 0;
			uint32_t serial = 0;
			void* ent = nullptr;
			void* physObj = nullptr;
			tOH_Void fnWake = nullptr;
			tOH_ForceOffset fnForceOffset = nullptr;
			Vector impulse{};
			Vector closestWorld{};
			float closing = 0.0f;
		};
		struct BestButtonTouch
		{
			bool valid = false;
			uint32_t idx = 0;
			uint32_t serial = 0;
			void* ent = nullptr;
			tOH_Use fnUse = nullptr;
			bool isOnOff = false;
			float dist = 1e30f;
			float centerDist = 1e30f;
			Vector outwardNormal{ 1.0f, 0.0f, 0.0f };
			Vector obbCenterWorld{ 0.0f, 0.0f, 0.0f };
		};
		struct OpenHandScanCtx
		{
			bool physicalLeft = false;
			bool active = false;
			bool canTouchButtons = false;
			bool canPushDoors = false;
			bool canSwatProps = false;
			bool anyLatchedButtonStillClose = false;
			bool hasIndexTip = false;
			bool hasVisPalm = false;
			bool hasSweepStep = false;
			float slabBoundRadius = 0.0f;
			float stepDist = 0.0f;
			float visTipSpeed = 0.0f;
			float rawTipSpeed = 0.0f;
			float tipPressDepth = 0.0f;
			float palmSpeed = 0.0f;
			LocalGripPose gp{};
			Vector slabMins{};
			Vector slabMaxs{};
			Vector palm{};
			Vector visIndexTip{};
			Vector rawIndexTip{};
			Vector rawTipVel{};
			Vector visPalmSkin{};
			Vector palmVel{};
			Vector prevTipForSweep{};
			Vector prevRawTipForSweep{};
			matrix3x4_t sweepPrevWrist{};
			matrix3x4_t midWrist{};
			BestDoorTouch bestDoor{};
			BestButtonTouch bestButton{};
			PendingPropImpulse pendingProps[kMaxImpulsesPerHand]{};
			int numProps = 0;
			PendingButtonRelease pendingReleases[16]{};
			int numBtnReleases = 0;
		};

		OpenHandScanCtx ctx[2]{};

		auto executePendingReleasesFor = [&](int handIdx)
		{
			OpenHandScanCtx& hc = ctx[handIdx];
			for (int i = 0; i < hc.numBtnReleases; ++i)
			{
				const PendingButtonRelease& r = hc.pendingReleases[i];
				void* relEnt = nullptr;
				uint32_t relSer = 0u;
				if (TryReadServerEntInfoFromArray(entArr, maxEnts, static_cast<int>(r.idx), relEnt, &relSer, entArrPreValidated) &&
					relEnt == r.ent &&
					relSer == r.serial &&
					(*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(r.ent) + kSrvEnt_EFlags) & 0x1u) == 0u)
				{
					r.fnUse(r.ent, pServerPlayer, pServerPlayer, kUseOff, 0.0f);
				}
			}
			hc.numBtnReleases = 0;
		};

		// Phase 1: Per-hand pose evaluation, unlatch hysteresis, and momentary button releases.
		for (int handIdx = 0; handIdx < 2; ++handIdx)
		{
			OpenHandScanCtx& hc = ctx[handIdx];
			hc.physicalLeft = (handIdx == 1);
			OpenHandSide& side = s_OpenHand.sides[handIdx];

			auto collectImmediateButtonUnlatch = [&]()
			{
				for (ButtonTouchSlot& bs : s_ButtonTouchSlots)
				{
					if (!bs.latchedByHand[handIdx])
						continue;
					const bool wasMomentary = bs.momentaryOn[handIdx];
					bs.latchedByHand[handIdx] = false;
					bs.clearStartMs[handIdx] = 0ULL;
					bs.momentaryOn[handIdx] = false;
					bs.hasPressAxis[handIdx] = false;
					if (wasMomentary && !bs.latchedByHand[1 - handIdx] &&
						bs.entIdx > 0u && bs.entIdx < static_cast<uint32_t>(maxEnts) && hc.numBtnReleases < 16)
					{
						void* bEnt = nullptr;
						uint32_t bSer = 0u;
						if (TryReadServerEntInfoFromArray(entArr, maxEnts, static_cast<int>(bs.entIdx), bEnt, &bSer, entArrPreValidated) &&
							bSer == bs.serial &&
							(*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(bEnt) + kSrvEnt_EFlags) & 0x1u) == 0u)
						{
							if (const auto fnUse = OH_FnFast<tOH_Use>(bEnt, kEntUseVtblOffset, true))
								hc.pendingReleases[hc.numBtnReleases++] = PendingButtonRelease{ bs.entIdx, bSer, bEnt, fnUse };
						}
					}
				}
			};

			const bool stickChordHeld = vr->PressedDigitalAction(vr->m_ActionLeftStickClick) &&
			                            vr->PressedDigitalAction(vr->m_ActionRightStickClick);
			const bool calibrating = vr->IsCalibrationUiActive() ||
			                         vr->m_HoldingCalChordLeft ||
			                         vr->m_HoldingCalChordRight ||
			                         stickChordHeld;
			const bool holdsProp = vr->m_IsHoldingObject && (vr->m_HoldingWithLeftHand == hc.physicalLeft);
			const bool busyWithInventory = IsHandBusyWithInventory(hc.physicalLeft);
			const bool rawDigitalGrip = vr->PressedDigitalAction(
				hc.physicalLeft ? vr->m_ActionLeftGrip : vr->m_ActionRightGrip);
			const bool gripping = rawDigitalGrip || EvaluateHandGripInput(vr, hc.physicalLeft, holdsProp);
			const bool useCtrlHoldingThisHand =
				s_ServerUseCtrlActive.load(std::memory_order_relaxed) &&
				(gripping || s_ActiveUseHoldHand[handIdx].load(std::memory_order_relaxed));
			const float* curls = hc.physicalLeft ? vr->m_LeftFingerCurl : vr->m_RightFingerCurl;
			const float meanMRP = (curls[2] + curls[3] + curls[4]) * (1.0f / 3.0f);
			const bool preGrabCurling = (meanMRP >= 0.48f) || (curls[1] >= 0.55f);
			const bool isBareHand = vr->IsPhysicalHandBare(hc.physicalLeft);
			const bool canTouchButtonsBase = VRMath::CanOpenHandTouchButtons(
				calibrating, holdsProp, useCtrlHoldingThisHand, busyWithInventory, isBareHand, curls[1]);
			hc.canPushDoors = vr->m_TouchToOpenDoors && !calibrating && !gripping && !holdsProp && !busyWithInventory;
			const bool canSwatBase = !calibrating && !gripping && !holdsProp && !busyWithInventory && !preGrabCurling;

			const bool gpValid = !calibrating && EvaluateHandGripPose(vr, hc.physicalLeft, hc.gp);
			if (calibrating || holdsProp || busyWithInventory || !gpValid ||
				(!canTouchButtonsBase && !hc.canPushDoors && !canSwatBase))
			{
				side.valid = false;
				side.tipValid = false;
				side.repressArmed = false;
				for (DoorCooldownSlot& ds : s_DoorCooldowns)
				{
					ds.latchedByHand[handIdx] = false;
					ds.clearStartMs[handIdx] = 0ULL;
				}
				collectImmediateButtonUnlatch();
				executePendingReleasesFor(handIdx);
				continue;
			}

			hc.slabMins = hc.gp.isLeftHandMesh
				? Vector(1.35f, -1.20f, -1.75f)
				: Vector(1.35f, -1.05f, -1.55f);
			hc.slabMaxs = hc.gp.isLeftHandMesh
				? Vector(4.25f, hc.gp.usePhoneOpenTable ? 0.78f : 0.52f, 1.55f)
				: Vector(4.25f, hc.gp.usePhoneOpenTable ? 0.78f : 0.50f, 1.75f);
			const Vector slabCenterLocal = (hc.slabMins + hc.slabMaxs) * 0.5f;
			hc.palm = TransformPoint3x4(hc.gp.wristToWorld, slabCenterLocal);
			hc.slabBoundRadius = Len3((hc.slabMaxs - hc.slabMins) * 0.5f);

			Vector rawIndexTip(0.0f, 0.0f, 0.0f);
			hc.visPalmSkin = hc.gp.palmSkinWorldPos;
			{
				Vector qVisTip(0.0f, 0.0f, 0.0f), qRawTip(0.0f, 0.0f, 0.0f), qVisPalm(0.0f, 0.0f, 0.0f);
				if (VRHands::GetVisualIndexTip(vr, hc.physicalLeft, vr->m_SetupOrigin, qVisTip, &qRawTip, &qVisPalm))
				{
					hc.visIndexTip = qVisTip;
					hc.rawIndexTip = qRawTip;
					rawIndexTip = qRawTip;
					hc.visPalmSkin = qVisPalm;
					hc.hasVisPalm = true;
					hc.hasIndexTip = isBareHand;
				}
			}

			hc.sweepPrevWrist = hc.gp.wristToWorld;
			hc.prevTipForSweep = hc.hasIndexTip ? hc.visIndexTip : hc.palm;
			hc.prevRawTipForSweep = hc.hasIndexTip ? hc.rawIndexTip : hc.palm;
			if (side.valid)
			{
				if (nowMs <= side.prevTickMs || (nowMs - side.prevTickMs) < 5ULL)
					continue;
				const uint64_t dtMs = nowMs - side.prevTickMs;
				const Vector step = hc.palm - side.prevPalm;
				hc.stepDist = Len3(step);
				if (dtMs <= 150ULL && hc.stepDist <= 48.0f)
				{
					hc.palmVel = step * (1000.0f / static_cast<float>(dtMs));
					const float speed = Len3(hc.palmVel);
					if (speed > 600.0f)
						hc.palmVel = hc.palmVel * (600.0f / speed);
					hc.sweepPrevWrist = side.prevWrist;
					hc.hasSweepStep = true;
				}
				if (hc.hasIndexTip && side.tipValid && dtMs <= 150ULL)
				{
					const float visTipDist = Len3(hc.visIndexTip - side.prevIndexTip);
					if (visTipDist <= 48.0f)
					{
						hc.visTipSpeed = visTipDist * (1000.0f / static_cast<float>(dtMs));
						hc.prevTipForSweep = side.prevIndexTip;
					}
					const Vector rawStep = rawIndexTip - side.prevRawIndexTip;
					const float rawTipDist = Len3(rawStep);
					if (rawTipDist <= 48.0f)
					{
						const float invDtSec = 1000.0f / static_cast<float>(dtMs);
						hc.rawTipVel = rawStep * invDtSec;
						hc.rawTipSpeed = rawTipDist * invDtSec;
						hc.prevRawTipForSweep = side.prevRawIndexTip;
					}
				}
			}
			side.valid = true;
			side.prevPalm = hc.palm;
			side.prevWrist = hc.gp.wristToWorld;
			side.prevTickMs = nowMs;
			if (hc.hasIndexTip)
			{
				side.tipValid = true;
				side.prevIndexTip = hc.visIndexTip;
				side.prevRawIndexTip = rawIndexTip;
			}
			else
			{
				side.tipValid = false;
			}

			hc.tipPressDepth = hc.hasIndexTip ? Len3(rawIndexTip - hc.visIndexTip) : 0.0f;
			hc.canTouchButtons = canTouchButtonsBase && hc.hasIndexTip;

			// Update post-unlatch re-press stroke tracker (tracks highest outward retraction peak so
			// continued pull-back or lateral sliding across a keypad never false-triggers).
			if (side.repressArmed)
			{
				if (!hc.canTouchButtons)
				{
					side.repressArmed = false;
				}
				else
				{
					if (side.repressEntIdx > 0u && side.repressEntIdx < static_cast<uint32_t>(maxEnts))
					{
						void* rEnt = nullptr;
						uint32_t rSer = 0u;
						if (TryReadServerEntInfoFromArray(entArr, maxEnts, static_cast<int>(side.repressEntIdx), rEnt, &rSer, entArrPreValidated, kSrvEnt_CoordFrame + sizeof(matrix3x4_t)) &&
							rSer == side.repressEntSerial &&
							(*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(rEnt) + kSrvEnt_EFlags) & 0x1u) == 0u)
						{
							const uintptr_t rAddr = reinterpret_cast<uintptr_t>(rEnt);
							if ((*reinterpret_cast<const uint32_t*>(rAddr + kSrvEnt_EFlags) & 0x800u) != 0u && fnCalcAbsPosition)
								fnCalcAbsPosition(rEnt);
							const matrix3x4_t& rCoord = *reinterpret_cast<const matrix3x4_t*>(rAddr + kSrvEnt_CoordFrame);
							Vector rMins(0.0f, 0.0f, 0.0f), rMaxs(0.0f, 0.0f, 0.0f);
							if (QueryServerCollideableBounds(rEnt, rMins, rMaxs))
								side.repressAnchor = TransformPoint3x4(rCoord, (rMins + rMaxs) * 0.5f);
						}
					}
					const float sNow = Dot3(hc.rawIndexTip - side.repressAnchor, side.repressOutwardNormal);
					if (std::isfinite(sNow) && sNow > side.repressPeakProj)
						side.repressPeakProj = sNow;
					if (!std::isfinite(sNow) ||
						(hc.tipPressDepth < 0.05f && (sNow - side.repressSurfaceProj) > 0.45f) ||
						Len3(hc.visIndexTip - side.repressAnchor) > 12.0f)
					{
						side.repressArmed = false;
					}
				}
			}

			for (ButtonTouchSlot& bs : s_ButtonTouchSlots)
			{
				if (!bs.latchedByHand[handIdx])
					continue;

				void* bEnt = nullptr;
				uint32_t bSer = 0u;
				if (!TryReadServerEntInfoFromArray(entArr, maxEnts, static_cast<int>(bs.entIdx), bEnt, &bSer, entArrPreValidated, kSrvEnt_CoordFrame + sizeof(matrix3x4_t)) ||
					bs.entIdx == 0u || bSer != bs.serial ||
					(*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(bEnt) + kSrvEnt_EFlags) & 0x1u) != 0u)
				{
					bs.latchedByHand[handIdx] = false;
					bs.clearStartMs[handIdx] = 0ULL;
					bs.momentaryOn[handIdx] = false;
					bs.hasPressAxis[handIdx] = false;
					continue;
				}

				bool shouldUnlatchNow = !hc.canTouchButtons;
				bool unlatchedByRetract = false;
				float d = 1e30f;
				Vector bObbCenterWorld(0.0f, 0.0f, 0.0f);
				bool hasBounds = false;
				if (hc.canTouchButtons)
				{
					const uintptr_t bAddr = reinterpret_cast<uintptr_t>(bEnt);
					const uint32_t bEFlags = *reinterpret_cast<const uint32_t*>(bAddr + kSrvEnt_EFlags);
					if ((bEFlags & 0x800u) != 0u && fnCalcAbsPosition)
						fnCalcAbsPosition(bEnt);
					const matrix3x4_t& bCoord = *reinterpret_cast<const matrix3x4_t*>(bAddr + kSrvEnt_CoordFrame);
					Vector bMins(0.0f, 0.0f, 0.0f), bMaxs(0.0f, 0.0f, 0.0f);
					if (QueryServerCollideableBounds(bEnt, bMins, bMaxs))
					{
						hasBounds = true;
						bObbCenterWorld = TransformPoint3x4(bCoord, (bMins + bMaxs) * 0.5f);
						const float dVis = ComputePointToEntityOBBDist(hc.visIndexTip, bCoord, bMins, bMaxs);
						const float dRaw = ComputePointToEntityOBBDist(hc.rawIndexTip, bCoord, bMins, bMaxs);
						d = std::min(dVis, dRaw);

						if (bs.hasPressAxis[handIdx])
						{
							const float sRaw = Dot3(hc.rawIndexTip - bObbCenterWorld, bs.pressOutwardNormal[handIdx]);
							const VRMath::ButtonPressRetractEval retractEval = VRMath::EvaluateButtonRetraction(
								sRaw,
								bs.minRawProj[handIdx],
								bs.momentaryOn[handIdx],
								kButtonRetractUnlatchDist,
								kMomentaryRetractUnlatchDist);
							bs.minRawProj[handIdx] = retractEval.updatedMinRawProj;
							if (retractEval.retracted)
							{
								shouldUnlatchNow = true;
								unlatchedByRetract = true;
							}
						}
					}

					if (!shouldUnlatchNow)
					{
						if (d > kButtonTouchReleaseRadius)
						{
							if (bs.clearStartMs[handIdx] == 0ULL)
								bs.clearStartMs[handIdx] = nowMs;
							if (nowMs >= bs.clearStartMs[handIdx] && (nowMs - bs.clearStartMs[handIdx]) >= kButtonTouchClearMs)
								shouldUnlatchNow = true;
						}
						else
						{
							bs.clearStartMs[handIdx] = 0ULL;
						}
					}

					if (!shouldUnlatchNow && d <= (kButtonTouchEngageRadius + 0.02f))
						hc.anyLatchedButtonStillClose = true;
				}

				if (shouldUnlatchNow)
				{
					if (hc.canTouchButtons && hasBounds && bs.hasPressAxis[handIdx] &&
						(unlatchedByRetract || d <= (kButtonTouchReleaseRadius + 0.15f) || hc.tipPressDepth >= 0.08f))
					{
						side.repressArmed = true;
						side.repressEntIdx = bs.entIdx;
						side.repressEntSerial = bs.serial;
						side.repressOutwardNormal = bs.pressOutwardNormal[handIdx];
						side.repressAnchor = bObbCenterWorld;
						side.repressPeakProj = Dot3(hc.rawIndexTip - bObbCenterWorld, side.repressOutwardNormal);
						side.repressSurfaceProj = Dot3(hc.visIndexTip - bObbCenterWorld, side.repressOutwardNormal);
					}
					const bool wasMomentary = bs.momentaryOn[handIdx];
					bs.latchedByHand[handIdx] = false;
					bs.clearStartMs[handIdx] = 0ULL;
					bs.momentaryOn[handIdx] = false;
					bs.hasPressAxis[handIdx] = false;
					if (wasMomentary && !bs.latchedByHand[1 - handIdx] && hc.numBtnReleases < 16)
					{
						if (const auto fnUse = OH_FnFast<tOH_Use>(bEnt, kEntUseVtblOffset, true))
							hc.pendingReleases[hc.numBtnReleases++] = PendingButtonRelease{ bs.entIdx, bSer, bEnt, fnUse };
					}
				}
			}

			for (DoorCooldownSlot& ds : s_DoorCooldowns)
			{
				if (!ds.latchedByHand[handIdx])
					continue;

				void* dEnt = nullptr;
				uint32_t dSer = 0u;
				if (!TryReadServerEntInfoFromArray(entArr, maxEnts, static_cast<int>(ds.entIdx), dEnt, &dSer, entArrPreValidated, kSrvEnt_CoordFrame + sizeof(matrix3x4_t)) ||
					ds.entIdx == 0u || dSer != ds.serial ||
					(*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(dEnt) + kSrvEnt_EFlags) & 0x1u) != 0u)
				{
					ds.latchedByHand[handIdx] = false;
					ds.clearStartMs[handIdx] = 0ULL;
					continue;
				}

				bool shouldUnlatchDoor = !hc.canPushDoors;
				if (hc.canPushDoors)
				{
					const uintptr_t dAddr = reinterpret_cast<uintptr_t>(dEnt);
					const uint32_t dEFlags = *reinterpret_cast<const uint32_t*>(dAddr + kSrvEnt_EFlags);
					if ((dEFlags & 0x800u) != 0u && fnCalcAbsPosition)
						fnCalcAbsPosition(dEnt);
					const matrix3x4_t& dCoord = *reinterpret_cast<const matrix3x4_t*>(dAddr + kSrvEnt_CoordFrame);
					Vector dMins(0.0f, 0.0f, 0.0f), dMaxs(0.0f, 0.0f, 0.0f);
					float dDoor = 1e30f;
					if (QueryServerCollideableBounds(dEnt, dMins, dMaxs))
					{
						const float dPalm = ComputePointToEntityOBBDist(hc.visPalmSkin, dCoord, dMins, dMaxs);
						const float dTip = hc.hasIndexTip ? ComputePointToEntityOBBDist(hc.visIndexTip, dCoord, dMins, dMaxs) : 1e30f;
						dDoor = std::min(dPalm, dTip);
					}

					if (dDoor > kDoorTouchReleaseRadius)
					{
						if (ds.clearStartMs[handIdx] == 0ULL)
							ds.clearStartMs[handIdx] = nowMs;
						if (nowMs >= ds.clearStartMs[handIdx] && (nowMs - ds.clearStartMs[handIdx]) >= kDoorTouchClearMs)
							shouldUnlatchDoor = true;
					}
					else
					{
						ds.clearStartMs[handIdx] = 0ULL;
					}
				}

				if (shouldUnlatchDoor)
				{
					ds.latchedByHand[handIdx] = false;
					ds.clearStartMs[handIdx] = 0ULL;
				}
			}

			hc.palmSpeed = Len3(hc.palmVel);
			hc.canSwatProps = !gripping && !holdsProp && !preGrabCurling && (hc.palmSpeed >= kHeavyPropMinSwatSpeed);
			if (!hc.canSwatProps && !hc.canPushDoors && !hc.canTouchButtons)
			{
				executePendingReleasesFor(handIdx);
				continue;
			}

			hc.midWrist = hc.gp.wristToWorld;
			if (hc.hasSweepStep && hc.stepDist > 1.2f)
			{
				hc.midWrist[0][3] = 0.5f * (hc.sweepPrevWrist[0][3] + hc.gp.wristToWorld[0][3]);
				hc.midWrist[1][3] = 0.5f * (hc.sweepPrevWrist[1][3] + hc.gp.wristToWorld[1][3]);
				hc.midWrist[2][3] = 0.5f * (hc.sweepPrevWrist[2][3] + hc.gp.wristToWorld[2][3]);
			}
			hc.active = true;
		}

		// Phase 2: Unified entity scan across both active hands with distance early-out.
		const bool anyNeedsScan =
			(ctx[0].active && (ctx[0].canTouchButtons || ctx[0].canPushDoors || ctx[0].canSwatProps)) ||
			(ctx[1].active && (ctx[1].canTouchButtons || ctx[1].canPushDoors || ctx[1].canSwatProps));

		if (anyNeedsScan)
		{
			struct OpenHandBroadphaseCache
			{
				uint64_t lastFullScanMs = 0ULL;
				void* lastPhysEnv = nullptr;
				void* lastWorldEnt = nullptr;
				uint32_t lastWorldSerial = 0u;
				Vector lastHandPos[2]{};
				bool lastHandActive[2]{ false, false };
				std::vector<int> candidates;
			};
			static OpenHandBroadphaseCache s_Broadphase{};

			float maxReachPad = 0.0f;
			for (int h = 0; h < 2; ++h)
			{
				if (ctx[h].active)
					maxReachPad = std::max(maxReachPad, ctx[h].slabBoundRadius + ctx[h].stepDist + 16.0f);
			}

			bool needFullScan =
				(s_Broadphase.lastFullScanMs == 0ULL) ||
				(nowMs < s_Broadphase.lastFullScanMs) ||
				((nowMs - s_Broadphase.lastFullScanMs) >= 45ULL) ||
				(s_Broadphase.lastPhysEnv != physEnv) ||
				(s_Broadphase.lastWorldEnt != worldEnt) ||
				(s_Broadphase.lastWorldSerial != worldSerial);
			if (!needFullScan)
			{
				constexpr float kHandRefreshDistSq = 20.0f * 20.0f;
				for (int h = 0; h < 2; ++h)
				{
					if (ctx[h].active &&
						(!s_Broadphase.lastHandActive[h] || LenSq3(ctx[h].palm - s_Broadphase.lastHandPos[h]) > kHandRefreshDistSq))
					{
						needFullScan = true;
						break;
					}
				}
			}

			if (needFullScan)
			{
				s_Broadphase.candidates.clear();
				s_Broadphase.lastFullScanMs = nowMs;
				s_Broadphase.lastPhysEnv = physEnv;
				s_Broadphase.lastWorldEnt = worldEnt;
				s_Broadphase.lastWorldSerial = worldSerial;
				for (int h = 0; h < 2; ++h)
				{
					s_Broadphase.lastHandActive[h] = ctx[h].active;
					s_Broadphase.lastHandPos[h] = ctx[h].palm;
				}
			}

			const int scanCount = needFullScan
				? std::max(0, maxEnts - 1)
				: static_cast<int>(s_Broadphase.candidates.size());

			for (int si = 0; si < scanCount; ++si)
			{
				const int idx = needFullScan ? (si + 1) : s_Broadphase.candidates[static_cast<size_t>(si)];
				if (idx <= 0 || idx >= maxEnts)
					continue;

				bool anyBtn = false;
				bool anyDoor = false;
				bool anySwat = false;
				for (int h = 0; h < 2; ++h)
				{
					if (!ctx[h].active)
						continue;
					anyBtn  = anyBtn  || ctx[h].canTouchButtons;
					anyDoor = anyDoor || ctx[h].canPushDoors;
					anySwat = anySwat || (ctx[h].canSwatProps && ctx[h].numProps < kMaxImpulsesPerHand);
				}
				if (!anyBtn && !anyDoor && !anySwat && !needFullScan)
					break;

				void* ent = nullptr;
				uint32_t serial = 0u;
				if (!TryReadServerEntInfoFromArray(entArr, maxEnts, idx, ent, &serial, entArrPreValidated, 0u))
				{
					if (s_EntClassCache[static_cast<size_t>(idx)].ent != nullptr)
						s_EntClassCache[static_cast<size_t>(idx)] = OpenHandEntCacheEntry{};
					continue;
				}
				if (ent == pServerPlayer || ent == worldEnt || idx == heldIdx ||
					idx == recentlyDroppedIdx || idx == groundIdx)
				{
					continue;
				}

				constexpr size_t kMinOpenHandEntBytes = kSrvEnt_CoordFrame + sizeof(matrix3x4_t);
				const uintptr_t entAddr = reinterpret_cast<uintptr_t>(ent);
				OpenHandEntCacheEntry& ce = s_EntClassCache[static_cast<size_t>(idx)];
				if (ce.ent != ent || ce.serial != serial)
				{
					ce = OpenHandEntCacheEntry{};
					ce.ent = ent;
					ce.serial = serial;
					if (SigScanner::IsReadableMemoryRange(ent, kMinOpenHandEntBytes))
					{
						ce.readable = 1u;
						const char* cls = *reinterpret_cast<const char* const*>(entAddr + kSrvEnt_Classname);
						ce.clsPtr = cls;
						ce.clsKind = ClassifyServerClassname(cls);
						ce.isBrushPhysbox = (OH_IsValidClassnamePtr(cls) && std::strncmp(cls, "func_physbox", 12) == 0) ? 1u : 0u;
					}
				}
				if (ce.readable == 0u)
					continue;

				const uint32_t eFlags = *reinterpret_cast<const uint32_t*>(entAddr + kSrvEnt_EFlags);
				if ((eFlags & 0x1u) != 0u)
					continue;

				const uint8_t solidType = *reinterpret_cast<const uint8_t*>(entAddr + kSrvEnt_SolidType);
				const uint32_t entEffects = *reinterpret_cast<const uint32_t*>(entAddr + kSrvEnt_Effects);
				const uint16_t solidFlags = *reinterpret_cast<const uint16_t*>(entAddr + kSrvEnt_SolidFlags);
				const float entRadius = *reinterpret_cast<const float*>(entAddr + kSrvEnt_CollisionRad);
				const bool couldBeSolidCandidate =
					(std::isfinite(entRadius) && entRadius > 0.01f && entRadius <= 4096.0f && solidType != 0u &&
					 (entEffects & 0x20u) == 0u && (solidFlags & 0x0Cu) == 0u);

				// Classify exact button/door classnames (cached per (ent, serial, clsPtr)) & VPhysics movetype BEFORE bounds queries.
				const uint8_t moveType = *reinterpret_cast<const uint8_t*>(entAddr + kSrvEnt_MoveType);
				const bool isVPhysSolid = couldBeSolidCandidate && (moveType == kMoveTypeVPhysics);
				const bool couldBeSwatProp = anySwat && isVPhysSolid;
				bool isTouchButton = false;
				bool isDoor = false;
				bool isBroadphaseButton = false;
				bool isBroadphaseDoor = false;
				if (anyBtn || (anyDoor && couldBeSolidCandidate) || needFullScan)
				{
					const char* clsNow = *reinterpret_cast<const char* const*>(entAddr + kSrvEnt_Classname);
					if (clsNow != ce.clsPtr)
					{
						ce.clsPtr = clsNow;
						ce.clsKind = ClassifyServerClassname(clsNow);
						ce.isBrushPhysbox = (OH_IsValidClassnamePtr(clsNow) && std::strncmp(clsNow, "func_physbox", 12) == 0) ? 1u : 0u;
					}
					isBroadphaseButton = (ce.clsKind == OpenHandEntClassKind::TouchButton);
					isBroadphaseDoor   = (vr->m_TouchToOpenDoors && couldBeSolidCandidate && ce.clsKind == OpenHandEntClassKind::Door);
					if (anyBtn && isBroadphaseButton)
						isTouchButton = true;
					else if (anyDoor && isBroadphaseDoor)
						isDoor = true;
				}
				const bool keepForBroadphase = needFullScan && (isBroadphaseButton || isBroadphaseDoor || isVPhysSolid);
				if (!isTouchButton && !isDoor && !couldBeSwatProp && !keepForBroadphase)
					continue;

				// Fast origin-radius reject for distant VPhysics props before calling virtual GetCollideable().
				// Skip for func_physbox brushes whose entity origin can sit at (0,0,0) far from their OBB geometry.
				if (isVPhysSolid && !isBroadphaseButton && !isBroadphaseDoor && ce.isBrushPhysbox == 0u && (eFlags & 0x800u) == 0u)
				{
					const auto& rawCoord = *reinterpret_cast<const matrix3x4_t*>(entAddr + kSrvEnt_CoordFrame);
					const Vector rawOrig(rawCoord[0][3], rawCoord[1][3], rawCoord[2][3]);
					const float preCutoff = entRadius + maxReachPad + 96.0f;
					const float preCutoffSq = preCutoff * preCutoff;
					bool nearRaw = false;
					for (int h = 0; h < 2; ++h)
					{
						if (ctx[h].active && LenSq3(rawOrig - ctx[h].palm) <= preCutoffSq)
						{
							nearRaw = true;
							break;
						}
					}
					if (!nearRaw)
						continue;
				}

				Vector mins(0.0f, 0.0f, 0.0f), maxs(0.0f, 0.0f, 0.0f);
				ICollideable* entColl = nullptr;
				if (!QueryPrevalidatedServerCollideableBounds(ent, kMinOpenHandEntBytes, mins, maxs, &entColl))
					continue;

				const float obbDiag = Len3(maxs - mins);
				const float obbHalfDiag = obbDiag * 0.5f;
				if (!std::isfinite(obbHalfDiag) || obbHalfDiag < 0.025f || obbHalfDiag > 4096.0f)
					continue;

				if ((eFlags & 0x800u) == 0u)
				{
					const auto& rawCoord = *reinterpret_cast<const matrix3x4_t*>(entAddr + kSrvEnt_CoordFrame);
					const Vector preObbCenter = TransformPoint3x4(rawCoord, (mins + maxs) * 0.5f);
					const float broadCutoff = obbHalfDiag + maxReachPad + 2.5f;
					const float broadCutoffSq = broadCutoff * broadCutoff;
					const float cacheCutoff = obbHalfDiag + maxReachPad + 72.0f;
					const float cacheCutoffSq = cacheCutoff * cacheCutoff;
					bool withinBroadReach = false;
					bool withinCacheReach = false;
					for (int h = 0; h < 2; ++h)
					{
						if (!ctx[h].active)
							continue;
						const float dPalmSq = LenSq3(preObbCenter - ctx[h].palm);
						const float dTipSq  = ctx[h].hasIndexTip ? LenSq3(preObbCenter - ctx[h].visIndexTip) : 1e30f;
						const float dMinSq  = std::min(dPalmSq, dTipSq);
						if (dMinSq <= broadCutoffSq)
							withinBroadReach = true;
						if (dMinSq <= cacheCutoffSq)
							withinCacheReach = true;
					}
					if (keepForBroadphase && withinCacheReach)
						s_Broadphase.candidates.push_back(idx);
					if (!withinBroadReach || (!isTouchButton && !isDoor && !couldBeSwatProp))
						continue;
				}
				else
				{
					if (keepForBroadphase)
						s_Broadphase.candidates.push_back(idx);
					if (!isTouchButton && !isDoor && !couldBeSwatProp)
						continue;
				}

				if ((eFlags & 0x800u) != 0u && fnCalcAbsPosition)
					fnCalcAbsPosition(ent);

				const matrix3x4_t& coord = *reinterpret_cast<const matrix3x4_t*>(entAddr + kSrvEnt_CoordFrame);
				const Vector obbCenterWorld = TransformPoint3x4(coord, (mins + maxs) * 0.5f);

				if (isTouchButton)
				{
					const auto fnCaps = OH_FnFast<tOH_Int>(ent, kEntObjectCapsVtblOffset, true);
					if (!fnCaps)
						continue;
					const int caps = fnCaps(ent);
					if ((caps & (kFcapImpulseUse | kFcapOnOffUse)) == 0)
						continue;
					const auto fnUse = OH_FnFast<tOH_Use>(ent, kEntUseVtblOffset, true);
					if (!fnUse)
						continue;

					for (int h = 0; h < 2; ++h)
					{
						OpenHandScanCtx& hc = ctx[h];
						const OpenHandSide& side = s_OpenHand.sides[h];
						if (!hc.active || !hc.canTouchButtons)
							continue;
						if (nowMs < s_ButtonTouchSuppressUntilMs || hc.anyLatchedButtonStillClose ||
						    (side.lastButtonClickMs != 0ULL && nowMs >= side.lastButtonClickMs &&
						     (nowMs - side.lastButtonClickMs) < kButtonHandGlobalCooldownMs))
							continue;

						if (Len3(obbCenterWorld - hc.visIndexTip) > obbHalfDiag + kButtonTouchEngageRadius + 2.5f)
							continue;

						const float dVis = ComputePointToEntityOBBDist(hc.visIndexTip, coord, mins, maxs);
						const float dRaw = ComputePointToEntityOBBDist(hc.rawIndexTip, coord, mins, maxs);
						const bool allowRaw = std::isfinite(dVis) && (dVis <= kButtonTouchEngageRadius + 0.55f);
						const bool useRawContact = allowRaw && std::isfinite(dRaw) && (dRaw < dVis);
						const float dTip = useRawContact ? dRaw : dVis;
						if (!std::isfinite(dTip) || dTip > kButtonTouchEngageRadius)
							continue;

						if (solidType == 6u && (solidFlags & 0x04u) == 0u && s_OpenHand.srvTrace && entColl)
						{
							float trFrac = 1.0f;
							bool startSolid = false;
							const Vector& sweepStart = useRawContact ? hc.prevRawTipForSweep : hc.prevTipForSweep;
							const Vector& sweepEnd   = useRawContact ? hc.rawIndexTip : hc.visIndexTip;
							if (!ClipSweptSphereToCollideable(s_OpenHand.srvTrace, entColl, sweepStart, sweepEnd, 0.34f, trFrac, startSolid))
								continue;
						}

						if (ButtonTouchSlot* bs = FindButtonTouchSlot(static_cast<uint32_t>(idx), serial))
						{
							if (bs->latchedByHand[h] || nowMs < bs->cooldownUntilMs)
								continue;
						}
						const Vector outwardNormal = OH_ComputeButtonOutwardNormal(
							hc.visIndexTip, hc.rawIndexTip, hc.gp.wristWorldPos, coord, mins, maxs);
						if (side.repressArmed && Dot3(outwardNormal, side.repressOutwardNormal) > 0.5f)
						{
							const float sNow = Dot3(hc.rawIndexTip - side.repressAnchor, side.repressOutwardNormal);
							const float rawInwardSpeed = -Dot3(hc.rawTipVel, side.repressOutwardNormal);
							if (!VRMath::CanRepressAfterButtonUnlatch(
								sNow, side.repressPeakProj, rawInwardSpeed, kButtonRepressPushDist, kButtonMinApproachSpeed))
							{
								continue;
							}
						}
						else if (std::max(hc.rawTipSpeed, hc.visTipSpeed) < kButtonMinApproachSpeed && hc.tipPressDepth < 0.08f)
						{
							continue;
						}

						const Vector& contactTip = useRawContact ? hc.rawIndexTip : hc.visIndexTip;
						const float cDist = Len3(obbCenterWorld - contactTip);
						if (!hc.bestButton.valid || dTip + 0.04f < hc.bestButton.dist ||
						    (std::fabs(dTip - hc.bestButton.dist) <= 0.04f && cDist < hc.bestButton.centerDist))
						{
							hc.bestButton.valid = true;
							hc.bestButton.idx = static_cast<uint32_t>(idx);
							hc.bestButton.serial = serial;
							hc.bestButton.ent = ent;
							hc.bestButton.fnUse = fnUse;
							hc.bestButton.isOnOff = ((caps & kFcapOnOffUse) != 0);
							hc.bestButton.dist = dTip;
							hc.bestButton.centerDist = cDist;
							hc.bestButton.outwardNormal = outwardNormal;
							hc.bestButton.obbCenterWorld = obbCenterWorld;
						}
					}
					continue;
				}

				if (isDoor)
				{
					const auto fnCaps = OH_FnFast<tOH_Int>(ent, kEntObjectCapsVtblOffset, true);
					if (fnCaps && (fnCaps(ent) & (kFcapImpulseUse | kFcapOnOffUse)) == 0)
						continue;
					const auto fnUse = OH_FnFast<tOH_Use>(ent, kEntUseVtblOffset, true);
					if (!fnUse)
						continue;

					for (int h = 0; h < 2; ++h)
					{
						OpenHandScanCtx& hc = ctx[h];
						if (!hc.active || !hc.canPushDoors)
							continue;

						if (Len3(obbCenterWorld - hc.palm) > obbHalfDiag + 8.5f + hc.stepDist)
							continue;

						if (DoorCooldownSlot* ds = FindDoorCooldownSlot(static_cast<uint32_t>(idx), serial))
						{
							if (ds->latchedByHand[h] || nowMs < ds->nextMs)
								continue;
						}

						const float dVisPalm = ComputePointToEntityOBBDist(hc.visPalmSkin, coord, mins, maxs);
						const float dVisTip  = hc.hasIndexTip ? ComputePointToEntityOBBDist(hc.visIndexTip, coord, mins, maxs) : 1e30f;
						const float dRawPalm = ComputePointToEntityOBBDist(hc.gp.palmSkinWorldPos, coord, mins, maxs);
						const float dMinVis  = std::min(dVisPalm, dVisTip);
						const Vector doorHandMins(1.20f, -1.35f, -1.85f);
						const Vector doorHandMaxs(7.20f,  1.20f,  1.85f);
						const bool doorHit =
							(dMinVis <= kDoorTouchEngageRadius) ||
							(dRawPalm <= 0.45f) ||
							OH_IntersectOrientedBoxes(hc.gp.wristToWorld, doorHandMins, doorHandMaxs, coord, mins, maxs) ||
							(hc.hasSweepStep && hc.stepDist > 0.8f &&
								OH_IntersectOrientedBoxes(hc.midWrist, doorHandMins, doorHandMaxs, coord, mins, maxs));
						if (!doorHit)
							continue;

						const Vector n = OH_ComputeDoorInwardNormal(hc.gp.wristToWorld, coord, mins, maxs, hc.palmVel);
						const float push = Dot3(hc.palmVel, n);
						const float pressDepth = hc.hasVisPalm ? std::max(0.0f, Dot3(hc.gp.palmSkinWorldPos - hc.visPalmSkin, n)) : 0.0f;
						const bool movingIntoDoor   = (push >= 1.5f);
						const bool pressingIntoDoor = (pressDepth >= 0.12f) || (hc.tipPressDepth >= 0.10f);
						const bool pokingWithTip    = hc.hasIndexTip && (dVisTip <= 0.45f) && (std::max(hc.rawTipSpeed, hc.visTipSpeed) >= 1.5f) && (push >= -1.0f);
						if (!movingIntoDoor && !pressingIntoDoor && !pokingWithTip)
							continue;

						if (!hc.bestDoor.valid || dMinVis < hc.bestDoor.dist)
						{
							hc.bestDoor.valid = true;
							hc.bestDoor.idx = static_cast<uint32_t>(idx);
							hc.bestDoor.serial = serial;
							hc.bestDoor.ent = ent;
							hc.bestDoor.fnUse = fnUse;
							hc.bestDoor.dist = dMinVis;
							hc.bestDoor.impactSpeedUnits = std::max({ hc.palmSpeed, std::max(hc.rawTipSpeed, hc.visTipSpeed), std::max(0.0f, push) });
						}
					}
					continue;
				}

				// Physics prop swatting evaluation
				if (moveType != kMoveTypeVPhysics)
					continue;
				void* physObj = *reinterpret_cast<void* const*>(entAddr + kSrvEnt_PhysicsObject);
				if (!physObj)
					continue;

				bool propMetaReady = false;
				tOH_Void fnWake = nullptr;
				tOH_ForceOffset fnForceOffset = nullptr;
				float mass = 0.0f;
				Vector objVel(0.0f, 0.0f, 0.0f);

				for (int h = 0; h < 2; ++h)
				{
					OpenHandScanCtx& hc = ctx[h];
					if (!hc.active || !hc.canSwatProps || hc.numProps >= kMaxImpulsesPerHand)
						continue;
					if (Len3(obbCenterWorld - hc.palm) > obbHalfDiag + hc.slabBoundRadius + hc.stepDist + 2.0f)
						continue;

					const bool slabHit =
						OH_IntersectOrientedBoxes(hc.gp.wristToWorld, hc.slabMins, hc.slabMaxs, coord, mins, maxs) ||
						(hc.hasSweepStep && hc.stepDist > 1.2f &&
							OH_IntersectOrientedBoxes(hc.midWrist, hc.slabMins, hc.slabMaxs, coord, mins, maxs));
					if (!slabHit)
						continue;

					Vector closestWorld(0.0f, 0.0f, 0.0f);
					const Vector n = OH_ComputeContactAndInwardNormal(
						hc.gp.wristToWorld, hc.slabMins, hc.slabMaxs, coord, mins, maxs, hc.palmVel, closestWorld);

					if (Dot3(hc.palmVel, n) < 0.35f * hc.palmSpeed)
						continue;

					if (s_OpenHand.srvTrace && entColl)
					{
						constexpr float kPadRad = 0.36f;
						const bool dorsalStrike = (Dot3(hc.palmVel, hc.gp.palmOutwardNormal) < -0.20f * hc.palmSpeed);
						const float faceY = dorsalStrike ? (hc.slabMins.y + kPadRad) : (hc.slabMaxs.y - kPadRad);
						const float xs[3] = { 1.85f, 2.85f, 3.85f };
						const float zLo = hc.slabMins.z + 0.42f;
						const float zHi = hc.slabMaxs.z - 0.42f;
						const float zs[3] = { 0.5f * (zLo + zHi), zHi, zLo };

						bool hitVPhys = false;
						for (int xi = 0; xi < 3 && !hitVPhys; ++xi)
						{
							for (int zi = 0; zi < 3; ++zi)
							{
								const Vector sLocal(xs[xi], faceY, zs[zi]);
								const Vector pStart = TransformPoint3x4(hc.sweepPrevWrist, sLocal);
								const Vector pEnd = TransformPoint3x4(hc.gp.wristToWorld, sLocal);
								float trFrac = 1.0f;
								bool startSolid = false;
								if (ClipSweptSphereToCollideable(s_OpenHand.srvTrace, entColl, pStart, pEnd, kPadRad, trFrac, startSolid))
								{
									hitVPhys = true;
									break;
								}
							}
						}
						if (!hitVPhys)
							continue;
					}

					if (!propMetaReady)
					{
						const auto fnIsStatic = OH_Fn<tOH_Bool>(physObj, SourceEntities::kIPhysicsObjectIsStaticVtblOff);
						const auto fnIsMoveable = OH_Fn<tOH_Bool>(physObj, SourceEntities::kIPhysicsObjectIsMoveableVtblOff);
						const auto fnGetGameData = OH_Fn<tOH_Ptr>(physObj, SourceEntities::kIPhysicsObjectGetGameDataVtblOff);
						fnWake = OH_Fn<tOH_Void>(physObj, SourceEntities::kIPhysicsObjectWakeVtblOff);
						const auto fnGetMass = OH_Fn<tOH_Float>(physObj, SourceEntities::kIPhysicsObjectGetMassVtblOff);
						const auto fnGetVelocity = OH_Fn<tOH_GetVelocity>(physObj, SourceEntities::kIPhysicsObjectGetVelVtblOff);
						fnForceOffset = OH_Fn<tOH_ForceOffset>(physObj, SourceEntities::kIPhysicsObjectApplyForceOffVtblOff);
						if (!fnIsStatic || !fnIsMoveable || !fnGetGameData || !fnWake || !fnGetMass || !fnGetVelocity || !fnForceOffset)
							break;
						if (fnGetGameData(physObj) != ent || fnIsStatic(physObj) || !fnIsMoveable(physObj))
							break;
						mass = fnGetMass(physObj);
						if (!(mass > 0.01f) || mass > 1.0e6f)
							break;
						Vector objAngVel(0.0f, 0.0f, 0.0f);
						fnGetVelocity(physObj, &objVel, &objAngVel);
						propMetaReady = true;
					}

					const float minRequiredSpeed = (mass <= 15.0f) ? kLightPropMinSwatSpeed : kHeavyPropMinSwatSpeed;
					if (hc.palmSpeed < minRequiredSpeed)
						continue;

					const float closing = ClampF(Dot3(hc.palmVel - objVel, n), 0.0f, kMaxClosingSpeed);
					if (closing < minRequiredSpeed)
						continue;

					const float reduced = (kHandEffectiveMassKg * mass) / (kHandEffectiveMassKg + mass);
					const float J = (1.0f + kHandRestitution) * reduced * closing;
					const Vector impulse = n * J;

					hc.pendingProps[hc.numProps++] = PendingPropImpulse{
						static_cast<uint32_t>(idx), serial, ent, physObj, fnWake, fnForceOffset, impulse, closestWorld, closing
					};
				}
			}
		}

		// Phase 3: Execute deferred side effects safely per hand with entity re-validation before firing.
		for (int handIdx = 0; handIdx < 2; ++handIdx)
		{
			OpenHandScanCtx& hc = ctx[handIdx];
			OpenHandSide& side = s_OpenHand.sides[handIdx];
			executePendingReleasesFor(handIdx);
			if (!hc.active)
				continue;

			if (hc.bestButton.valid)
			{
				ButtonTouchSlot* existingBs = FindButtonTouchSlot(hc.bestButton.idx, hc.bestButton.serial);
				const bool btnReady = !existingBs || (!existingBs->latchedByHand[handIdx] && nowMs >= existingBs->cooldownUntilMs);
				void* bEnt = nullptr;
				uint32_t bSer = 0u;
				if (btnReady &&
					TryReadServerEntInfoFromArray(entArr, maxEnts, static_cast<int>(hc.bestButton.idx), bEnt, &bSer, entArrPreValidated) &&
					bEnt == hc.bestButton.ent &&
					bSer == hc.bestButton.serial &&
					(*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(hc.bestButton.ent) + kSrvEnt_EFlags) & 0x1u) == 0u)
				{
					hc.bestButton.fnUse(hc.bestButton.ent, pServerPlayer, pServerPlayer, hc.bestButton.isOnOff ? kUseOn : kUseToggle, 0.0f);
					ButtonTouchSlot* bs = FindOrAllocateButtonTouchSlot(hc.bestButton.idx, hc.bestButton.serial);
					bs->latchedByHand[handIdx] = true;
					bs->clearStartMs[handIdx] = 0ULL;
					bs->momentaryOn[handIdx] = hc.bestButton.isOnOff;
					bs->pressOutwardNormal[handIdx] = hc.bestButton.outwardNormal;
					bs->minRawProj[handIdx] = Dot3(hc.rawIndexTip - hc.bestButton.obbCenterWorld, hc.bestButton.outwardNormal);
					bs->hasPressAxis[handIdx] = true;
					bs->cooldownUntilMs = nowMs + kButtonTouchCooldownMs;
					bs->lastTouchClickMs = nowMs;
					side.lastButtonClickMs = nowMs;
					side.repressArmed = false;
					WriteLastServerImpulseUse(hc.bestButton.idx, hc.bestButton.serial, nowMs);
					const float btnSpeedMps = std::max(
						UnitsPerSecToMps(vr, std::max(hc.rawTipSpeed, hc.visTipSpeed)),
						GetControllerSpeedMps(vr, hc.physicalLeft));
					const float btnAmp = VR::ComputeImpactHapticAmplitude(btnSpeedMps, 0.08f, 2.3f);
					vr->TriggerHapticPulseOnHand(hc.physicalLeft, 800, btnAmp);
				}
			}

			if (hc.bestDoor.valid)
			{
				DoorCooldownSlot* existingDs = FindDoorCooldownSlot(hc.bestDoor.idx, hc.bestDoor.serial);
				const bool doorReady = !existingDs || (!existingDs->latchedByHand[handIdx] && nowMs >= existingDs->nextMs);
				void* dEnt = nullptr;
				uint32_t dSer = 0u;
				if (doorReady &&
					TryReadServerEntInfoFromArray(entArr, maxEnts, static_cast<int>(hc.bestDoor.idx), dEnt, &dSer, entArrPreValidated) &&
					dEnt == hc.bestDoor.ent &&
					dSer == hc.bestDoor.serial &&
					(*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(hc.bestDoor.ent) + kSrvEnt_EFlags) & 0x1u) == 0u)
				{
					hc.bestDoor.fnUse(hc.bestDoor.ent, pServerPlayer, pServerPlayer, kUseToggle, 0.0f);
					DoorCooldownSlot* ds = FindOrAllocateDoorCooldownSlot(hc.bestDoor.idx, hc.bestDoor.serial);
					ds->nextMs = nowMs + kDoorCooldownMs;
					ds->lastOpenHandPushMs = nowMs;
					ds->latchedByHand[handIdx] = true;
					ds->clearStartMs[handIdx] = 0ULL;
					WriteLastServerImpulseUse(hc.bestDoor.idx, hc.bestDoor.serial, nowMs);
					const float doorSpeedMps = std::max(
						UnitsPerSecToMps(vr, hc.bestDoor.impactSpeedUnits),
						GetControllerSpeedMps(vr, hc.physicalLeft));
					const float doorAmp = VR::ComputeImpactHapticAmplitude(doorSpeedMps, 0.10f, 2.3f);
					TriggerControllerHaptic(vr, hc.physicalLeft, 850, doorAmp, 80ULL, side.lastHapticMs);
				}
			}

			if (hc.numProps > 0 && *reinterpret_cast<void* const*>(game->m_BaseServer + Offsets::ServerRva::PhysicsEnvironment) == physEnv)
			{
				for (int i = 0; i < hc.numProps; ++i)
				{
					const PendingPropImpulse& p = hc.pendingProps[i];
					void* pEnt = nullptr;
					uint32_t pSer = 0u;
					if (TryReadServerEntInfoFromArray(entArr, maxEnts, static_cast<int>(p.idx), pEnt, &pSer, entArrPreValidated) &&
						pEnt == p.ent &&
						pSer == p.serial &&
						SigScanner::IsReadableMemoryRange(p.ent, kSrvEnt_PhysicsObject + sizeof(void*)) &&
						(*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(p.ent) + kSrvEnt_EFlags) & 0x1u) == 0u &&
						*reinterpret_cast<void* const*>(reinterpret_cast<uintptr_t>(p.ent) + kSrvEnt_PhysicsObject) == p.physObj)
					{
						p.fnWake(p.physObj);
						p.fnForceOffset(p.physObj, p.impulse, p.closestWorld);
						const float propSpeedMps = std::max(
							UnitsPerSecToMps(vr, p.closing),
							GetControllerSpeedMps(vr, hc.physicalLeft));
						const float propAmp = VR::ComputeImpactHapticAmplitude(propSpeedMps, 0.10f, 2.3f);
						TriggerControllerHaptic(vr, hc.physicalLeft, 900, propAmp, 70ULL, side.lastHapticMs);
					}
				}
			}
		}
	}
}
