#include "grab_internal.h"
#include "../engine/game.h"
#include "../vr/vr_session.h"

#include <cmath>

namespace
{
	using namespace VRGrabInternal;

	template <typename SlotT, size_t N>
	SlotT* FindLruSlot(SlotT (&slots)[N], uint32_t entIdx, uint32_t serial)
	{
		for (SlotT& s : slots)
		{
			if (s.entIdx == entIdx && s.serial == serial)
				return &s;
		}
		return nullptr;
	}

	template <typename SlotT, size_t N, typename TimestampFn>
	SlotT* FindOrAllocateLruSlot(SlotT (&slots)[N], uint32_t entIdx, uint32_t serial, TimestampFn&& getTs)
	{
		SlotT* freeSlot = nullptr;
		SlotT* oldestUnlatched = nullptr;
		SlotT* oldestAny = &slots[0];
		for (SlotT& s : slots)
		{
			if (s.entIdx == entIdx && s.serial == serial)
				return &s;
			if (s.entIdx == 0 && !freeSlot)
				freeSlot = &s;
			if (!s.latchedByHand[0] && !s.latchedByHand[1] &&
			    (!oldestUnlatched || getTs(s) < getTs(*oldestUnlatched)))
			{
				oldestUnlatched = &s;
			}
			if (getTs(s) < getTs(*oldestAny))
				oldestAny = &s;
		}
		SlotT* use = freeSlot ? freeSlot : (oldestUnlatched ? oldestUnlatched : oldestAny);
		*use = SlotT{};
		use->entIdx = entIdx;
		use->serial = serial;
		return use;
	}
}

namespace VRGrabInternal
{
	DoorCooldownSlot     s_DoorCooldowns[16]{};
	ButtonTouchSlot      s_ButtonTouchSlots[16]{};
	uint64_t             s_ButtonTouchSuppressUntilMs = 0ULL;
	OpenHandState        s_OpenHand;
	std::recursive_mutex s_OpenHandMutex;

	void UpdateCachedServerModuleBounds(uintptr_t serverBase)
	{
		SigScanner::ServerRanges().Update(serverBase);
	}

	bool IsRvaInCachedServerImage(uintptr_t serverBase, uintptr_t rva, size_t len) noexcept
	{
		return SigScanner::ServerRanges().IsRvaInImage(serverBase, rva, len);
	}

	bool IsPtrInCachedServerReadable(const void* ptr, size_t len) noexcept
	{
		return SigScanner::ServerRanges().IsReadable(ptr, len, false);
	}

	bool IsPtrInCachedServerCode(const void* ptr, size_t len) noexcept
	{
		return SigScanner::ServerRanges().IsCode(ptr, len, false);
	}

	void ClearDoorAndImpulseCooldowns()
	{
		std::lock_guard<std::recursive_mutex> ohLock(s_OpenHandMutex);
		std::memset(s_DoorCooldowns, 0, sizeof(s_DoorCooldowns));
		std::memset(s_ButtonTouchSlots, 0, sizeof(s_ButtonTouchSlots));
		ResetLastServerImpulseUse();
		s_ButtonTouchSuppressUntilMs = GetTickCount64() + 500ULL;
	}

	// Exact 15-axis Separating Axis Theorem (SAT) overlap test between two oriented bounding boxes.
	bool OH_IntersectOrientedBoxes(
		const matrix3x4_t& xformA,
		const Vector& minsA,
		const Vector& maxsA,
		const matrix3x4_t& xformB,
		const Vector& minsB,
		const Vector& maxsB)
	{
		if (!VRMath::IsFiniteVec(minsA) || !VRMath::IsFiniteVec(maxsA) ||
		    !VRMath::IsFiniteVec(minsB) || !VRMath::IsFiniteVec(maxsB) ||
		    !VRMath::IsFiniteMatrix3x4(xformA) || !VRMath::IsFiniteMatrix3x4(xformB))
		{
			return false;
		}
		const Vector cALocal = (minsA + maxsA) * 0.5f;
		const Vector cBLocal = (minsB + maxsB) * 0.5f;
		const float eA[3] = {
			std::max(0.01f, (maxsA.x - minsA.x) * 0.5f),
			std::max(0.01f, (maxsA.y - minsA.y) * 0.5f),
			std::max(0.01f, (maxsA.z - minsA.z) * 0.5f)
		};
		const float eB[3] = {
			std::max(0.01f, (maxsB.x - minsB.x) * 0.5f),
			std::max(0.01f, (maxsB.y - minsB.y) * 0.5f),
			std::max(0.01f, (maxsB.z - minsB.z) * 0.5f)
		};

		const Vector uA[3] = {
			Vector(xformA[0][0], xformA[1][0], xformA[2][0]),
			Vector(xformA[0][1], xformA[1][1], xformA[2][1]),
			Vector(xformA[0][2], xformA[1][2], xformA[2][2])
		};
		const Vector uB[3] = {
			Vector(xformB[0][0], xformB[1][0], xformB[2][0]),
			Vector(xformB[0][1], xformB[1][1], xformB[2][1]),
			Vector(xformB[0][2], xformB[1][2], xformB[2][2])
		};

		float R[3][3]{};
		float AbsR[3][3]{};
		for (int i = 0; i < 3; ++i)
		{
			for (int j = 0; j < 3; ++j)
			{
				R[i][j] = Dot3(uA[i], uB[j]);
				AbsR[i][j] = std::fabs(R[i][j]) + 1e-6f;
			}
		}

		const Vector cAWorld = TransformPoint3x4(xformA, cALocal);
		const Vector cBWorld = TransformPoint3x4(xformB, cBLocal);
		const Vector dWorld = cBWorld - cAWorld;
		const float t[3] = { Dot3(dWorld, uA[0]), Dot3(dWorld, uA[1]), Dot3(dWorld, uA[2]) };

		for (int i = 0; i < 3; ++i)
		{
			const float ra = eA[i];
			const float rb = eB[0] * AbsR[i][0] + eB[1] * AbsR[i][1] + eB[2] * AbsR[i][2];
			if (std::fabs(t[i]) > ra + rb)
				return false;
		}

		for (int j = 0; j < 3; ++j)
		{
			const float ra = eA[0] * AbsR[0][j] + eA[1] * AbsR[1][j] + eA[2] * AbsR[2][j];
			const float rb = eB[j];
			const float proj = std::fabs(t[0] * R[0][j] + t[1] * R[1][j] + t[2] * R[2][j]);
			if (proj > ra + rb)
				return false;
		}

		for (int i = 0; i < 3; ++i)
		{
			const int i1 = (i + 1) % 3;
			const int i2 = (i + 2) % 3;
			for (int j = 0; j < 3; ++j)
			{
				const int j1 = (j + 1) % 3;
				const int j2 = (j + 2) % 3;
				const float ra = eA[i1] * AbsR[i2][j] + eA[i2] * AbsR[i1][j];
				const float rb = eB[j1] * AbsR[i][j2] + eB[j2] * AbsR[i][j1];
				const float proj = std::fabs(t[i2] * R[i1][j] - t[i1] * R[i2][j]);
				if (proj > ra + rb)
					return false;
			}
		}
		return true;
	}

	bool OH_IsValidClassnamePtr(const char* cls)
	{
		const uintptr_t addr = reinterpret_cast<uintptr_t>(cls);
		if (!cls || addr < 0x10000u)
			return false;
		if (IsPtrInCachedServerReadable(cls, 32u))
			return true;
		const size_t pageRem = 4096u - (addr & 4095u);
		if (pageRem >= 32u)
			return SigScanner::IsReadableMemoryRange(cls, 32u);
		if (SigScanner::IsReadableMemoryRange(cls, 32u))
			return true;
		if (!SigScanner::IsReadableMemoryRange(cls, pageRem))
			return false;
		return strnlen(cls, pageRem) < pageRem;
	}

	bool OH_IsDoorClassName(const char* cls)
	{
		return cls &&
		       (std::strcmp(cls, "prop_door_rotating") == 0 ||
		        std::strcmp(cls, "func_door_rotating") == 0 ||
		        std::strcmp(cls, "func_door") == 0);
	}

	bool OH_IsTouchButtonClassName(const char* cls)
	{
		return cls &&
		       (std::strcmp(cls, "func_button") == 0 ||
		        std::strcmp(cls, "func_rot_button") == 0 ||
		        std::strcmp(cls, "infra_button") == 0 ||
		        std::strcmp(cls, "prop_button") == 0 ||
		        std::strcmp(cls, "prop_under_button") == 0);
	}

	bool OH_IsDoorClass(const void* ent)
	{
		if (!ent || !SigScanner::IsReadableMemoryRange(ent, kSrvEnt_Classname + sizeof(const char*)))
			return false;
		const char* cls = *reinterpret_cast<const char* const*>(reinterpret_cast<uintptr_t>(ent) + kSrvEnt_Classname);
		return OH_IsValidClassnamePtr(cls) && OH_IsDoorClassName(cls);
	}

	DoorCooldownSlot* FindDoorCooldownSlot(uint32_t entIdx, uint32_t serial)
	{
		return FindLruSlot(s_DoorCooldowns, entIdx, serial);
	}

	DoorCooldownSlot* FindOrAllocateDoorCooldownSlot(uint32_t entIdx, uint32_t serial)
	{
		return FindOrAllocateLruSlot(s_DoorCooldowns, entIdx, serial,
			[](const DoorCooldownSlot& s) { return s.nextMs; });
	}

	bool OH_IsTouchButtonClass(const void* ent)
	{
		if (!ent || !SigScanner::IsReadableMemoryRange(ent, kSrvEnt_Classname + sizeof(const char*)))
			return false;
		const char* cls = *reinterpret_cast<const char* const*>(reinterpret_cast<uintptr_t>(ent) + kSrvEnt_Classname);
		return OH_IsValidClassnamePtr(cls) && OH_IsTouchButtonClassName(cls);
	}

	ButtonTouchSlot* FindButtonTouchSlot(uint32_t entIdx, uint32_t serial)
	{
		return FindLruSlot(s_ButtonTouchSlots, entIdx, serial);
	}

	ButtonTouchSlot* FindOrAllocateButtonTouchSlot(uint32_t entIdx, uint32_t serial)
	{
		return FindOrAllocateLruSlot(s_ButtonTouchSlots, entIdx, serial,
			[](const ButtonTouchSlot& s) { return s.cooldownUntilMs; });
	}

	void StampDoorGripUseCooldown(uint32_t entIdx, uint32_t serial, uint64_t nowMs, uint64_t cooldownMs)
	{
		DoorCooldownSlot* slot = FindOrAllocateDoorCooldownSlot(entIdx, serial);
		const uint64_t targetMs = nowMs + cooldownMs;
		if (targetMs > slot->nextMs)
			slot->nextMs = targetMs;
	}

	Vector OH_ComputeContactAndInwardNormal(
		const matrix3x4_t& wristToWorld,
		const Vector& boxMins,
		const Vector& boxMaxs,
		const matrix3x4_t& entCoord,
		const Vector& entMins,
		const Vector& entMaxs,
		const Vector& palmVel,
		Vector& outClosestWorld)
	{
		const Vector entCenterWorld = TransformPoint3x4(entCoord, (entMins + entMaxs) * 0.5f);
		const Vector entCenterInWrist = InvTransformPointOrtho3x4(wristToWorld, entCenterWorld);
		const Vector handContactWorld = TransformPoint3x4(
			wristToWorld,
			OH_ClampToBox(entCenterInWrist, boxMins, boxMaxs));
		const Vector handInEnt = InvTransformPointOrtho3x4(entCoord, handContactWorld);
		const Vector closestLocal = OH_ClampToBox(handInEnt, entMins, entMaxs);
		outClosestWorld = TransformPoint3x4(entCoord, closestLocal);

		Vector toObj = outClosestWorld - handContactWorld;
		if (Len3(toObj) < 1e-3f)
		{
			const float faceDists[6] = {
				handInEnt.x - entMins.x, entMaxs.x - handInEnt.x,
				handInEnt.y - entMins.y, entMaxs.y - handInEnt.y,
				handInEnt.z - entMins.z, entMaxs.z - handInEnt.z
			};
			const Vector faceNormalsLocal[6] = {
				Vector( 1.0f,  0.0f,  0.0f), Vector(-1.0f,  0.0f,  0.0f),
				Vector( 0.0f,  1.0f,  0.0f), Vector( 0.0f, -1.0f,  0.0f),
				Vector( 0.0f,  0.0f,  1.0f), Vector( 0.0f,  0.0f, -1.0f)
			};
			int bestFace = 0;
			for (int fi = 1; fi < 6; ++fi)
			{
				if (faceDists[fi] < faceDists[bestFace])
					bestFace = fi;
			}
			const Vector& nl = faceNormalsLocal[bestFace];
			toObj = Vector(
				entCoord[0][0] * nl.x + entCoord[0][1] * nl.y + entCoord[0][2] * nl.z,
				entCoord[1][0] * nl.x + entCoord[1][1] * nl.y + entCoord[1][2] * nl.z,
				entCoord[2][0] * nl.x + entCoord[2][1] * nl.y + entCoord[2][2] * nl.z);
		}
		return NormalizeSafe(toObj, NormalizeSafe(palmVel, Vector(1.0f, 0.0f, 0.0f)));
	}

	Vector OH_ComputeDoorInwardNormal(
		const matrix3x4_t& wristToWorld,
		const matrix3x4_t& entCoord,
		const Vector& entMins,
		const Vector& entMaxs,
		const Vector& fallbackDir)
	{
		const Vector forearmWorld = TransformPoint3x4(wristToWorld, Vector(-2.5f, 0.0f, 0.0f));
		const Vector forearmLocal = InvTransformPointOrtho3x4(entCoord, forearmWorld);
		const Vector closestLocal = OH_ClampToBox(forearmLocal, entMins, entMaxs);
		const Vector deltaLocal = closestLocal - forearmLocal;
		const Vector refDir = (Len3(fallbackDir) > 1e-3f)
			? fallbackDir
			: Vector(wristToWorld[0][0], wristToWorld[1][0], wristToWorld[2][0]);
		if (Len3(deltaLocal) > 1e-3f)
		{
			const Vector worldDir(
				entCoord[0][0] * deltaLocal.x + entCoord[0][1] * deltaLocal.y + entCoord[0][2] * deltaLocal.z,
				entCoord[1][0] * deltaLocal.x + entCoord[1][1] * deltaLocal.y + entCoord[1][2] * deltaLocal.z,
				entCoord[2][0] * deltaLocal.x + entCoord[2][1] * deltaLocal.y + entCoord[2][2] * deltaLocal.z);
			return NormalizeSafe(worldDir, NormalizeSafe(refDir, Vector(1.0f, 0.0f, 0.0f)));
		}

		const float ext[3] = {
			entMaxs.x - entMins.x,
			entMaxs.y - entMins.y,
			entMaxs.z - entMins.z
		};
		int thinAxis = 0;
		if (ext[1] < ext[thinAxis])
			thinAxis = 1;
		if (ext[2] < ext[thinAxis])
			thinAxis = 2;
		Vector axisWorld(entCoord[0][thinAxis], entCoord[1][thinAxis], entCoord[2][thinAxis]);
		if (Dot3(axisWorld, refDir) < 0.0f)
			axisWorld = axisWorld * -1.0f;
		return NormalizeSafe(axisWorld, NormalizeSafe(refDir, Vector(1.0f, 0.0f, 0.0f)));
	}

	Vector OH_ComputeButtonOutwardNormal(
		const Vector& visTip,
		const Vector& rawTip,
		const Vector& wristPos,
		const matrix3x4_t& entCoord,
		const Vector& entMins,
		const Vector& entMaxs)
	{
		// 1. Active surface collision pushback points directly along the true wall/keypad outward normal.
		const Vector pushVec = visTip - rawTip;
		if (Len3(pushVec) >= 0.08f)
			return NormalizeSafe(pushVec, Vector(1.0f, 0.0f, 0.0f));

		// 2. When the visual fingertip is outside the button OBB, use the closest-face outward direction.
		const Vector localVis   = InvTransformPointOrtho3x4(entCoord, visTip);
		const Vector clamped    = OH_ClampToBox(localVis, entMins, entMaxs);
		const Vector deltaLocal = localVis - clamped;
		if (Len3(deltaLocal) > 1e-3f)
		{
			const Vector worldDir(
				entCoord[0][0] * deltaLocal.x + entCoord[0][1] * deltaLocal.y + entCoord[0][2] * deltaLocal.z,
				entCoord[1][0] * deltaLocal.x + entCoord[1][1] * deltaLocal.y + entCoord[1][2] * deltaLocal.z,
				entCoord[2][0] * deltaLocal.x + entCoord[2][1] * deltaLocal.y + entCoord[2][2] * deltaLocal.z);
			return NormalizeSafe(worldDir, Vector(1.0f, 0.0f, 0.0f));
		}

		// 3. Inside an invisible button brush OBB (e.g. keypad_button_*): use the thin axis aligned toward the wrist.
		const Vector obbCenterWorld = TransformPoint3x4(entCoord, (entMins + entMaxs) * 0.5f);
		const Vector toWrist = wristPos - obbCenterWorld;
		const float ext[3] = {
			std::fabs(entMaxs.x - entMins.x),
			std::fabs(entMaxs.y - entMins.y),
			std::fabs(entMaxs.z - entMins.z)
		};
		int thinAxis = 0;
		if (ext[1] < ext[thinAxis]) thinAxis = 1;
		if (ext[2] < ext[thinAxis]) thinAxis = 2;
		const float otherMin = std::min(ext[(thinAxis + 1) % 3], ext[(thinAxis + 2) % 3]);
		if (otherMin > 1e-3f && ext[thinAxis] <= 0.85f * otherMin)
		{
			Vector axisWorld(entCoord[0][thinAxis], entCoord[1][thinAxis], entCoord[2][thinAxis]);
			if (Dot3(axisWorld, toWrist) < 0.0f)
				axisWorld = axisWorld * -1.0f;
			return NormalizeSafe(axisWorld, NormalizeSafe(toWrist, Vector(1.0f, 0.0f, 0.0f)));
		}

		return NormalizeSafe(toWrist, Vector(1.0f, 0.0f, 0.0f));
	}

	void ResetOpenHandStateOnly()
	{
		std::lock_guard<std::recursive_mutex> ohLock(s_OpenHandMutex);
		s_OpenHand = OpenHandState{};
		ClearDoorAndImpulseCooldowns();
	}
}

namespace VRGrab
{
	using namespace VRGrabInternal;

	void ResetOpenHandPhysics()
	{
		ResetOpenHandStateOnly();
		UpdateCachedServerModuleBounds(0u);
		{
			std::lock_guard<std::recursive_mutex> grabLock(s_SrvGrabMutex);
			s_SrvGrab = ServerGrabSession{};
		}
		s_HeldSnapshot.Clear();
		VRHands::ClearHeldHandPhysicsFeedback();
		ResetClientCurlSlot(0, false);
		ResetClientCurlSlot(1, true);
		{
			std::lock_guard<std::mutex> gripLock(s_HandGripMutex);
			s_HandGrip[0].Reset();
			s_HandGrip[1].Reset();
		}
		{
			std::lock_guard<std::mutex> cmLock(s_CreateMoveUseMutex);
			s_CreateMoveUse.Reset();
		}
		s_ActiveUseHoldHand[0].store(false, std::memory_order_relaxed);
		s_ActiveUseHoldHand[1].store(false, std::memory_order_relaxed);
		s_ServerUseCtrlActive.store(false, std::memory_order_relaxed);
		s_LastSentInUse.store(false, std::memory_order_relaxed);
		s_LastPropDropMs.store(0ULL, std::memory_order_relaxed);
		s_LastDroppedEntIdx.store(-1, std::memory_order_relaxed);
		{
			std::lock_guard<std::mutex> throwLock(s_ThrowHistMutex);
			s_ThrowHist[0].Clear();
			s_ThrowHist[1].Clear();
		}
	}

	bool FilterServerPlayerUseTarget(Game* game, void* srvEnt, int entIndex, bool isNewUsePress)
	{
		if (!srvEnt || !game)
			return true;

		// Allow USE_OFF release edges (e.g. momentary FCAP_ONOFF_USE switches) through before grip acquisition gating.
		if (!isNewUsePress)
			return true;

		if (VR* vr = game->m_VR)
		{
			if (vr->m_IsVREnabled && !vr->m_IsHoldingObject)
			{
				const bool triggerUse = vr->m_TriggerButtonUseActive.load(std::memory_order_relaxed);
				const bool leftGrip = EvaluateHandGripInput(vr, true, false);
				const bool rightGrip = EvaluateHandGripInput(vr, false, false);
				const bool leftCanAcquire = leftGrip && !IsHandBusyWithInventory(true);
				const bool rightCanAcquire = rightGrip && !IsHandBusyWithInventory(false);
				if (!leftCanAcquire && !rightCanAcquire && !(triggerUse && OH_IsTouchButtonClass(srvEnt)))
					return false;
			}
		}

		uintptr_t entArr = 0;
		if (!TryGetServerEntArrayBase(game, entArr))
			return true;

		const int maxEnts = GetMaxEntitiesLimit(game);
		const bool entArrValid = ValidateServerEntInfoArray(entArr, maxEnts);
		int idx = (entIndex > 0 && entIndex < maxEnts) ? entIndex : -1;
		if (idx <= 0 && game->m_Offsets && game->m_Offsets->CBaseEntity_entindex.address &&
		    SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(game->m_Offsets->CBaseEntity_entindex.address), 4u))
		{
			typedef int(__thiscall* tEntIndex)(void*);
			auto fnEntIndex = reinterpret_cast<tEntIndex>(game->m_Offsets->CBaseEntity_entindex.address);
			const int queried = fnEntIndex(srvEnt);
			if (queried > 0 && queried < maxEnts)
				idx = queried;
		}
		if (idx <= 0)
		{
			for (int i = 1; i < maxEnts; ++i)
			{
				void* candEnt = nullptr;
				if (TryReadServerEntInfoFromArray(entArr, maxEnts, i, candEnt, nullptr, entArrValid, 0u) && candEnt == srvEnt)
				{
					idx = i;
					break;
				}
			}
		}
		if (idx <= 0)
			return true;

		void* resolvedEnt = nullptr;
		uint32_t serial = 0u;
		if (!TryReadServerEntInfoFromArray(entArr, maxEnts, idx, resolvedEnt, &serial, entArrValid) || resolvedEnt != srvEnt)
			return true;

		const uint64_t nowMs = GetTickCount64();
		const bool isDoor = OH_IsDoorClass(srvEnt);
		const bool isButton = !isDoor && OH_IsTouchButtonClass(srvEnt);

		std::lock_guard<std::recursive_mutex> ohLock(s_OpenHandMutex);

		// 1. Cross-trigger guard: if open-hand palm push just toggled this door, suppress immediate Grip PlayerUse.
		if (isDoor)
		{
			if (DoorCooldownSlot* ds = FindDoorCooldownSlot(static_cast<uint32_t>(idx), serial))
			{
				if (ds->lastOpenHandPushMs != 0ULL && nowMs >= ds->lastOpenHandPushMs &&
				    (nowMs - ds->lastOpenHandPushMs) < 650ULL)
				{
					return false;
				}
			}
		}
		else if (isButton)
		{
			if (ButtonTouchSlot* bs = FindButtonTouchSlot(static_cast<uint32_t>(idx), serial))
			{
				if (bs->lastTouchClickMs != 0ULL && nowMs >= bs->lastTouchClickMs &&
				    (nowMs - bs->lastTouchClickMs) < 500ULL)
				{
					return false;
				}
			}
		}

		// 2. Rapid retoggle guard on the exact same impulse target (doors / switches / buttons).
		{
			std::lock_guard<std::mutex> impLock(s_LastServerImpulseUseMutex);
			if (s_LastServerImpulseUse.entIdx == static_cast<uint32_t>(idx) &&
			    s_LastServerImpulseUse.serial == serial &&
			    s_LastServerImpulseUse.tickMs != 0ULL &&
			    nowMs >= s_LastServerImpulseUse.tickMs)
			{
				const uint64_t minGapMs = isDoor ? 450ULL : 300ULL;
				if ((nowMs - s_LastServerImpulseUse.tickMs) < minGapMs)
					return false;
			}

			s_LastServerImpulseUse.entIdx = static_cast<uint32_t>(idx);
			s_LastServerImpulseUse.serial = serial;
			s_LastServerImpulseUse.tickMs = nowMs;
		}

		if (isDoor)
			StampDoorGripUseCooldown(static_cast<uint32_t>(idx), serial, nowMs, 1200ULL);
		else if (isButton)
		{
			ButtonTouchSlot* bs = FindOrAllocateButtonTouchSlot(static_cast<uint32_t>(idx), serial);
			const uint64_t targetMs = nowMs + 500ULL;
			if (targetMs > bs->cooldownUntilMs)
				bs->cooldownUntilMs = targetMs;
		}

		return true;
	}
}
