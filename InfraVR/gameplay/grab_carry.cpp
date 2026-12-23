#include "grab_internal.h"
#include "../engine/cvar.h"
#include "../engine/game.h"
#include "../sdk/usercmd.h"
#include "../vr/vr_session.h"

namespace
{
	using namespace VRGrabInternal;

	float ComputeMinimumPalmClearancePush(
		const float R_obj[3][3],
		const Vector& obbHalfExtents,
		const matrix3x4_t& wristToWorld,
		const Vector& wristLocalCenter,
		float palmSkinY)
	{
		const float effSupport = ComputeEffectivePalmHalfThickness(R_obj, obbHalfExtents, wristToWorld);
		const float have = wristLocalCenter.y - palmSkinY;
		return std::max(0.0f, effSupport - have);
	}
}

namespace VRGrab
{
	using namespace VRGrabInternal;

	void OnObjectDropped(VR* vr)
	{
		if (vr)
			vr->m_IsHoldingObject = false;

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
			for (int i = 0; i < 2; ++i)
			{
				s_HandGrip[i].curlGraspUnopened.store(false, std::memory_order_relaxed);
				s_HandGrip[i].curlGraspStartMs.store(0ULL, std::memory_order_relaxed);
			}
		}
		s_LastPropDropMs.store(GetTickCount64(), std::memory_order_relaxed);
		ResetLastServerImpulseUse();
	}

	void MaintainServerGrabState(Game* game, VR* vr, void* grabCtrl, void* pServerPlayer)
	{
		if (!vr || !vr->m_IsVREnabled)
			return;

		std::lock_guard<std::recursive_mutex> grabLock(s_SrvGrabMutex);
		NeutralizeVMGrabAndClientClone(game, vr, grabCtrl, pServerPlayer);

		if (pServerPlayer && !grabCtrl && vr->m_IsHoldingObject)
		{
			bool stillHoldingOnServer = true;
			if (SigScanner::IsReadableMemoryRange(pServerPlayer, SourceEntities::kServerPlayerHeldObjectOffset + sizeof(uint32_t)))
			{
				const bool playerHolding =
					(*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(pServerPlayer) + SourceEntities::kServerPlayerHeldObjectOffset) != SourceEntities::kInvalidEHandle) ||
					(*reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(pServerPlayer) + SourceEntities::kServerPlayerHoldingFlagOffset) != 0u);
				if (!playerHolding)
					stillHoldingOnServer = false;
			}
			if (stillHoldingOnServer && s_SrvGrab.lastEHandle != SourceEntities::kInvalidEHandle && game)
			{
				void* heldEnt = ResolveServerEntityByEHandle(game, s_SrvGrab.lastEHandle);
				if (!heldEnt || (*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(heldEnt) + kSrvEnt_EFlags) & 0x1u) != 0u)
					stillHoldingOnServer = false;
			}
			if (!stillHoldingOnServer)
			{
				int droppedEntIdx = s_SrvGrab.heldEntIndex;
				if (droppedEntIdx <= 0 && s_SrvGrab.lastEHandle != SourceEntities::kInvalidEHandle && game)
					droppedEntIdx = ResolveServerEntityIndex(game, nullptr, s_SrvGrab.lastEHandle);
				s_LastDroppedEntIdx.store(droppedEntIdx, std::memory_order_relaxed);
				OnObjectDropped(vr);
				return;
			}
		}

		if (pServerPlayer && vr->m_IsHoldingObject &&
		    SigScanner::IsWritableMemoryRange(pServerPlayer, kSrvPlayer_Buttons + sizeof(int)))
			*reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pServerPlayer) + kSrvPlayer_Buttons) &= ~IN_ATTACK;

		if (grabCtrl && SigScanner::IsWritableMemoryRange(grabCtrl, kGrabOff_AttachedEnt + sizeof(uint32_t)))
		{
			// Keeping m_errorTime at -1000.0f guarantees ComputeError() returns 0.0f, preventing
			// forced drops when tilting the VR hand >70 degrees backwards or behind the HMD.
			*reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(grabCtrl) + kGrabOff_ErrorTime) = -1000.0f;
			*reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(grabCtrl) + kGrabOff_Error) = 0.0f;
			*reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(grabCtrl) + kGrabOff_AngleAlign) = 1.0f;

			float& maxAng = *reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(grabCtrl) + kGrabOff_MaxAngular);
			float& maxDamp = *reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(grabCtrl) + kGrabOff_MaxDampAng);
			if (maxAng < 3600.0f)
				maxAng = 3600.0f;
			if (maxDamp < 3600.0f)
				maxDamp = 3600.0f;

			const uint32_t eh = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(grabCtrl) + kGrabOff_AttachedEnt);
			if (eh != SourceEntities::kInvalidEHandle)
			{
				void* srvEnt = ResolveServerEntityByEHandle(game, eh);
				if (srvEnt && SigScanner::IsReadableMemoryRange(srvEnt, kSrvEnt_EFlags + sizeof(uint32_t)))
				{
					const uint32_t eFlags = *reinterpret_cast<const uint32_t*>(
						reinterpret_cast<uintptr_t>(srvEnt) + kSrvEnt_EFlags);
					if ((eFlags & 0x1u) == 0u) // EFL_KILLME
						WakeServerEntityPhysics(srvEnt);
				}
			}
		}
	}

	bool EvaluateCarryGripHeld(Game* game, VR* vr, void* /*pServerPlayer*/)
	{
		if (!vr || !vr->m_IsVREnabled)
			return true;

		std::lock_guard<std::recursive_mutex> grabLock(s_SrvGrabMutex);
		const bool holdLeft = vr->m_HoldingWithLeftHand;
		const bool leftGrip = EvaluateHandGripInput(vr, true, vr->m_IsHoldingObject && holdLeft);
		const bool rightGrip = EvaluateHandGripInput(vr, false, vr->m_IsHoldingObject && !holdLeft);
		if (!vr->m_IsHoldingObject)
			return (leftGrip && !IsHandBusyWithInventory(true)) || (rightGrip && !IsHandBusyWithInventory(false));

		if (holdLeft ? leftGrip : rightGrip)
			return true;

		const bool otherGrip = holdLeft ? rightGrip : leftGrip;
		if (!otherGrip || IsHandBusyWithInventory(!holdLeft))
			return false;

		void* srvEnt = (s_SrvGrab.lastEHandle != SourceEntities::kInvalidEHandle)
			? ResolveServerEntityByEHandle(game, s_SrvGrab.lastEHandle)
			: nullptr;
		matrix3x4_t coord{};
		if (!srvEnt || !ReadFreshServerCoordFrame(game, srvEnt, coord))
			return false;

		Vector mins(0.0f, 0.0f, 0.0f), maxs(0.0f, 0.0f, 0.0f);
		if (!QueryServerCollideableBounds(srvEnt, mins, maxs))
			return false;

		LocalGripPose gpOther{};
		if (!EvaluateHandGripPose(vr, !holdLeft, gpOther))
			return false;

		constexpr float kTransferReach = 6.5f;
		if (ComputePointToEntityOBBDist(gpOther.palmSkinWorldPos, coord, mins, maxs) > kTransferReach)
			return false;

		return TransferCarryToHand(game, vr, !holdLeft);
	}

	bool BeginPickupUpdate(
		Game* game,
		VR* vr,
		void* grabCtrl,
		void* pServerPlayer,
		VRGrabUpdateScope& outScope,
		float& inOutMaxError)
	{
		outScope = VRGrabUpdateScope{};
		if (!vr || !vr->m_IsVREnabled)
			return true;

		std::lock_guard<std::recursive_mutex> grabLock(s_SrvGrabMutex);
		const bool leftGrip = EvaluateHandGripInput(vr, true, vr->m_IsHoldingObject && vr->m_HoldingWithLeftHand);
		const bool rightGrip = EvaluateHandGripInput(vr, false, vr->m_IsHoldingObject && !vr->m_HoldingWithLeftHand);
		const bool gripHeld = EvaluateCarryGripHeld(game, vr, pServerPlayer);

		if (!gripHeld)
		{
			ReleaseCarriedObject(game, vr, grabCtrl, pServerPlayer);
			return false;
		}

		if (!vr->m_IsHoldingObject)
		{
			const bool leftCanGrab = leftGrip && !IsHandBusyWithInventory(true);
			const bool rightCanGrab = rightGrip && !IsHandBusyWithInventory(false);
			if (!leftCanGrab && !rightCanGrab)
			{
				ReleaseCarriedObject(game, vr, grabCtrl, pServerPlayer);
				return false;
			}
			vr->m_HoldingWithLeftHand = (leftCanGrab != rightCanGrab)
				? leftCanGrab
				: (vr->m_LeftHanded ? !vr->m_UseWithLeftHand : vr->m_UseWithLeftHand);
		}

		MaintainServerGrabState(game, vr, grabCtrl, pServerPlayer);

		outScope.grabCtrl = grabCtrl;
		outScope.serverPlayer = pServerPlayer;
		outScope.prevOverrideEyeAngles = vr->m_OverrideEyeAngles;
		outScope.prevInPickupUpdate = vr->m_InPickupUpdate;
		const bool grabCtrlReadable = grabCtrl &&
			SigScanner::IsReadableMemoryRange(grabCtrl, kGrabOff_TargetAng + sizeof(QAngle));
		outScope.preTargetPos = grabCtrlReadable
			? *reinterpret_cast<const Vector*>(reinterpret_cast<uintptr_t>(grabCtrl) + kGrabOff_TargetPos)
			: Vector(0.0f, 0.0f, 0.0f);
		outScope.preTargetAng = grabCtrlReadable
			? *reinterpret_cast<const QAngle*>(reinterpret_cast<uintptr_t>(grabCtrl) + kGrabOff_TargetAng)
			: QAngle(0.0f, 0.0f, 0.0f);
		outScope.active = true;

		s_SrvGrab.setTargetCalledInUpdate = false;
		vr->m_OverrideEyeAngles = true;
		vr->m_InPickupUpdate = true;
		inOutMaxError = 999999.0f;
		return true;
	}

	void NotifySetTargetPositionCalled()
	{
		std::lock_guard<std::recursive_mutex> grabLock(s_SrvGrabMutex);
		s_SrvGrab.setTargetCalledInUpdate = true;
	}

	bool WasSetTargetPositionCalledInScope()
	{
		std::lock_guard<std::recursive_mutex> grabLock(s_SrvGrabMutex);
		return s_SrvGrab.setTargetCalledInUpdate;
	}

	void EndPickupUpdate(
		Game* game,
		VR* vr,
		bool updateSucceeded,
		bool /*bIsTeleport*/,
		VRGrabUpdateScope& scope)
	{
		if (!scope.active || !vr)
			return;

		std::lock_guard<std::recursive_mutex> grabLock(s_SrvGrabMutex);
		if (updateSucceeded && scope.grabCtrl && vr->m_IsVREnabled)
		{
			MaintainServerGrabState(game, vr, scope.grabCtrl, scope.serverPlayer);

			void* srvPlayer = scope.serverPlayer;
			if (!srvPlayer && game &&
			    SigScanner::IsReadableMemoryRange(scope.grabCtrl, kGrabOff_PlayerHandle + sizeof(uint32_t)))
			{
				const uint32_t playerEh = *reinterpret_cast<const uint32_t*>(
					reinterpret_cast<uintptr_t>(scope.grabCtrl) + kGrabOff_PlayerHandle);
				srvPlayer = ResolveServerEntityByEHandle(game, playerEh);
			}
			if (srvPlayer && SigScanner::IsWritableMemoryRange(
				reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(srvPlayer) + kSrvPlayer_CarryOffAng), sizeof(QAngle)))
			{
				QAngle& carryAng = *reinterpret_cast<QAngle*>(
					reinterpret_cast<uintptr_t>(srvPlayer) + kSrvPlayer_CarryOffAng);
				carryAng.x = WrapDeg180(carryAng.x);
				carryAng.y = WrapDeg180(carryAng.y);
				carryAng.z = WrapDeg180(carryAng.z);
			}
		}
		else if (!updateSucceeded && vr->m_IsVREnabled)
		{
			int droppedEntIdx = s_SrvGrab.heldEntIndex;
			if (droppedEntIdx <= 0 && s_SrvGrab.lastEHandle != 0xFFFFFFFFu)
				droppedEntIdx = ResolveServerEntityIndex(game, nullptr, s_SrvGrab.lastEHandle);
			s_LastDroppedEntIdx.store(droppedEntIdx, std::memory_order_relaxed);
			OnObjectDropped(vr);
		}

		vr->m_InPickupUpdate = scope.prevInPickupUpdate;
		if (!scope.prevOverrideEyeAngles)
			vr->m_OverrideEyeAngles = false;
		scope.active = false;
	}

	Vector GetPickupShootPosition(VR* vr)
	{
		if (!vr || !vr->m_IsVREnabled)
			return Vector(0.0f, 0.0f, 0.0f);

		LocalGripPose gp{};
		if (EvaluateHandGripPose(vr, vr->m_HoldingWithLeftHand, gp))
			return gp.gripWorldPos;

		return vr->m_HoldingWithLeftHand ? vr->GetLeftPointerAbsPos() : vr->GetRightPointerAbsPos();
	}

	QAngle& GetPickupEyeAngles(VR* vr)
	{
		static thread_local QAngle tl_PickupEyeAngles(0.0f, 0.0f, 0.0f);
		{
			std::lock_guard<std::recursive_mutex> grabLock(s_SrvGrabMutex);
			if (!vr || !vr->m_IsVREnabled)
			{
				tl_PickupEyeAngles = s_SrvGrab.cachedPickupEyeAngles;
				return tl_PickupEyeAngles;
			}

			LocalGripPose gp{};
			if (EvaluateHandGripPose(vr, vr->m_HoldingWithLeftHand, gp))
			{
				Vector horiz(gp.fingerDistalDir.x, gp.fingerDistalDir.y, 0.0f);
				const float horizLenSq = horiz.x * horiz.x + horiz.y * horiz.y;

				if (!s_SrvGrab.yawInitialized)
				{
					Vector initDir(vr->m_HmdForward.x, vr->m_HmdForward.y, 0.0f);
					if (horizLenSq > 0.12f)
						initDir = horiz;
					initDir = NormalizeSafe(initDir, Vector(1.0f, 0.0f, 0.0f));
					s_SrvGrab.prevHorizontalDir = initDir;
					s_SrvGrab.stablePickupYaw = std::atan2(initDir.y, initDir.x) * kRad2Deg;
					s_SrvGrab.yawInitialized = true;
				}
				else if (horizLenSq > 0.16f)
				{
					const float invLen = 1.0f / std::sqrt(horizLenSq);
					const Vector cand(horiz.x * invLen, horiz.y * invLen, 0.0f);
					const float cosDelta = cand.x * s_SrvGrab.prevHorizontalDir.x + cand.y * s_SrvGrab.prevHorizontalDir.y;
					if (cosDelta > 0.25f)
					{
						const Vector blended = NormalizeSafe(
							s_SrvGrab.prevHorizontalDir * 0.65f + cand * 0.35f,
							s_SrvGrab.prevHorizontalDir);
						s_SrvGrab.prevHorizontalDir = blended;
						s_SrvGrab.stablePickupYaw = std::atan2(blended.y, blended.x) * kRad2Deg;
					}
				}

				s_SrvGrab.cachedPickupEyeAngles = QAngle(0.0f, s_SrvGrab.stablePickupYaw, 0.0f);
			}
			else
			{
				s_SrvGrab.cachedPickupEyeAngles = QAngle(0.0f, vr->m_HmdAngAbs.y, 0.0f);
			}
			tl_PickupEyeAngles = s_SrvGrab.cachedPickupEyeAngles;
		}
		return tl_PickupEyeAngles;
	}

	bool ComputeTargetTransform(
		Game* game,
		VR* vr,
		void* grabCtrl,
		void* fallbackServerEnt,
		const Vector& engineTargetPos,
		const QAngle& engineTargetAng,
		bool bIsTeleport,
		Vector& outTargetPos,
		QAngle& outTargetAng)
	{
		if (!vr || !vr->m_IsVREnabled || !grabCtrl ||
		    !SigScanner::IsWritableMemoryRange(grabCtrl, kGrabOff_ObjSpacePos + sizeof(Vector)))
		{
			return false;
		}

		std::lock_guard<std::recursive_mutex> grabLock(s_SrvGrabMutex);
		NotifySetTargetPositionCalled();
		const bool wasHolding = vr->m_IsHoldingObject;

		const uint32_t eh = *reinterpret_cast<const uint32_t*>(
			reinterpret_cast<uintptr_t>(grabCtrl) + kGrabOff_AttachedEnt);

		const bool isInitialAttach =
			!vr->m_InPickupUpdate ||
			grabCtrl != s_SrvGrab.lastGrabCtrl ||
			(eh != SourceEntities::kInvalidEHandle && s_SrvGrab.lastEHandle != SourceEntities::kInvalidEHandle && eh != s_SrvGrab.lastEHandle);

		if (isInitialAttach &&
		    (!IsFiniteVec3(engineTargetPos) ||
		     !std::isfinite(engineTargetAng.x) || !std::isfinite(engineTargetAng.y) || !std::isfinite(engineTargetAng.z)))
		{
			return false;
		}

		bool holdingWithLeft = vr->m_HoldingWithLeftHand;
		if (isInitialAttach)
		{
			const bool leftGrip = EvaluateHandGripInput(vr, true, wasHolding && vr->m_HoldingWithLeftHand);
			const bool rightGrip = EvaluateHandGripInput(vr, false, wasHolding && !vr->m_HoldingWithLeftHand);
			const bool leftCanGrab = leftGrip && (wasHolding || !IsHandBusyWithInventory(true));
			const bool rightCanGrab = rightGrip && (wasHolding || !IsHandBusyWithInventory(false));
			holdingWithLeft = (leftCanGrab != rightCanGrab)
				? leftCanGrab
				: (vr->m_LeftHanded ? !vr->m_UseWithLeftHand : vr->m_UseWithLeftHand);
		}

		LocalGripPose gp{};
		if (!EvaluateHandGripPose(vr, holdingWithLeft, gp))
			return false;

		vr->m_IsHoldingObject = true;
		vr->m_HoldingWithLeftHand = holdingWithLeft;
		vr->m_LastGrabUpdateTime = std::chrono::steady_clock::now();

		if (isInitialAttach)
		{
			s_SrvGrab.lastGrabCtrl = grabCtrl;
			s_SrvGrab.lastEHandle = eh;
			s_SrvGrab.heldEntIndex = -1;
			s_SrvGrab.objRadius = 0.0f;
			s_SrvGrab.localOBBCenter = Vector(0.0f, 0.0f, 0.0f);
			s_SrvGrab.obbHalfExtents = Vector(1.5f, 1.5f, 1.5f);
			s_SrvGrab.initialWristLocalCenter = Vector(3.88f, 0.90f, 0.22f);
			s_SrvGrab.targetWristLocalCenter = Vector(3.88f, 0.90f, 0.22f);
			s_SrvGrab.hasLocalCenter = false;
			s_SrvGrab.hasServerOBB = false;
			s_SrvGrab.hasCalibratedSeating = false;
			s_SrvGrab.isLargeObject = false;
			s_SrvGrab.seatDurationMs = 0ULL;
			s_SrvGrab.yawInitialized = false;
			s_SrvGrab.hasSettledInHand = false;
			s_SrvGrab.attachTickMs = GetTickCount64();
			s_SrvGrab.wasWallBlocked = false;
			s_SrvGrab.lastHapticTickMs = 0;
			s_SrvGrab.hasLastTarget = false;
			s_SrvGrab.ClearPropVel();
			ResetLastServerImpulseUse();
			VRHands::ClearHeldHandPhysicsFeedback();

			BuildRotFromAngles(engineTargetAng, s_SrvGrab.initialObjRot);
			MulTransposeA3x3(gp.wristR, s_SrvGrab.initialObjRot, s_SrvGrab.R_rel);
			s_SrvGrab.initialEngineTargetPos = engineTargetPos;
			s_SrvGrab.initialGripPose = gp;
		}
		else if (eh != 0xFFFFFFFFu)
		{
			s_SrvGrab.lastEHandle = eh;
		}

		void* srvEnt = (eh != 0xFFFFFFFFu) ? ResolveServerEntityByEHandle(game, eh) : nullptr;
		if (srvEnt)
		{
			const uint32_t eFlags = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(srvEnt) + kSrvEnt_EFlags);
			if ((eFlags & 0x1u) != 0u) // EFL_KILLME
				srvEnt = nullptr;
		}
		int fallbackIdx = -1;
		if (!srvEnt && eh == 0xFFFFFFFFu && IsLiveServerEntityInList(game, fallbackServerEnt, &fallbackIdx))
			srvEnt = fallbackServerEnt;
		int entIdx = ResolveServerEntityIndex(game, srvEnt, eh);
		if (entIdx <= 0 && fallbackIdx > 0)
			entIdx = fallbackIdx;
		if (entIdx > 0)
			s_SrvGrab.heldEntIndex = entIdx;

		if (srvEnt && !s_SrvGrab.hasServerOBB)
		{
			const float rawRad = *reinterpret_cast<const float*>(reinterpret_cast<uintptr_t>(srvEnt) + kSrvEnt_CollisionRad);
			s_SrvGrab.objRadius = std::isfinite(rawRad) ? ClampF(rawRad, 0.0f, 120.0f) : 0.0f;

			Vector mins(0.0f, 0.0f, 0.0f), maxs(0.0f, 0.0f, 0.0f);
			if (QueryServerCollideableBounds(srvEnt, mins, maxs))
			{
				s_SrvGrab.localOBBCenter = (mins + maxs) * 0.5f;
				s_SrvGrab.obbHalfExtents = Vector(
					std::max(0.25f, (maxs.x - mins.x) * 0.5f),
					std::max(0.25f, (maxs.y - mins.y) * 0.5f),
					std::max(0.25f, (maxs.z - mins.z) * 0.5f));
				if (s_SrvGrab.objRadius <= 0.01f)
					s_SrvGrab.objRadius = Len3(s_SrvGrab.obbHalfExtents);
				s_SrvGrab.hasServerOBB = true;
				s_SrvGrab.hasLocalCenter = true;
				s_SrvGrab.hasCalibratedSeating = false;
			}
		}

		if (!s_SrvGrab.hasLocalCenter)
		{
			if (eh != 0xFFFFFFFFu)
			{
				const Vector rawObjSpacePos = *reinterpret_cast<const Vector*>(
					reinterpret_cast<uintptr_t>(grabCtrl) + kGrabOff_ObjSpacePos);
				if (IsFiniteVec3(rawObjSpacePos))
				{
					s_SrvGrab.localOBBCenter = rawObjSpacePos;
					const float he = std::max(0.5f, s_SrvGrab.objRadius * 0.577f);
					s_SrvGrab.obbHalfExtents = Vector(he, he, he);
					s_SrvGrab.hasLocalCenter = true;
				}
			}
			else if (srvEnt)
			{
				typedef const Vector& (__thiscall* tWorldSpaceCenter)(void*);
				if (const auto fnCenter = OH_Fn<tWorldSpaceCenter>(srvEnt, 0x254u))
				{
					const Vector& wCenter = fnCenter(srvEnt);
					matrix3x4_t coordFrame{};
					if (IsFiniteVec3(wCenter) && ReadFreshServerCoordFrame(game, srvEnt, coordFrame))
					{
						const Vector localCenter = InvTransformPointOrtho3x4(coordFrame, wCenter);
						if (IsFiniteVec3(localCenter))
						{
							s_SrvGrab.localOBBCenter = localCenter;
							const float he = std::max(0.5f, s_SrvGrab.objRadius * 0.577f);
							s_SrvGrab.obbHalfExtents = Vector(he, he, he);
							s_SrvGrab.hasLocalCenter = true;
						}
					}
				}
			}
		}

		if (!s_SrvGrab.hasCalibratedSeating && s_SrvGrab.hasLocalCenter)
		{
			const LocalGripPose& calGp = s_SrvGrab.initialGripPose;
			s_SrvGrab.isLargeObject = (s_SrvGrab.objRadius > 16.5f);

			const Vector objCenterInit = s_SrvGrab.initialEngineTargetPos +
				RotateVec3x3(s_SrvGrab.initialObjRot, s_SrvGrab.localOBBCenter);
			const Vector initWristLocal = InvTransformPointOrtho3x4(calGp.wristToWorld, objCenterInit);
			s_SrvGrab.initialWristLocalCenter = initWristLocal;

			const Vector& palmSkinLocal = calGp.palmSkinLocal;
			const Vector skinInObj = InvRotateVec3x3(s_SrvGrab.initialObjRot, calGp.palmSkinWorldPos - objCenterInit);
			const Vector& he = s_SrvGrab.obbHalfExtents;
			const float sdx = std::max(0.0f, std::fabs(skinInObj.x) - he.x);
			const float sdy = std::max(0.0f, std::fabs(skinInObj.y) - he.y);
			const float sdz = std::max(0.0f, std::fabs(skinInObj.z) - he.z);
			const float skinSurfaceDist = std::sqrt(sdx * sdx + sdy * sdy + sdz * sdz);

			if (s_SrvGrab.isLargeObject)
			{
				const Vector deltaWorld = objCenterInit - calGp.gripWorldPos;
				const float dist = Len3(deltaWorld);
				const Vector dir = (dist > 0.001f) ? (deltaWorld * (1.0f / dist)) : calGp.palmOutwardNormal;
				const float minKeep = ClampF(s_SrvGrab.objRadius * 0.45f, 3.0f, 22.0f);
				const float maxKeep = std::max(minKeep, s_SrvGrab.objRadius + 6.0f);
				const Vector clampedCenterWorld = calGp.gripWorldPos + dir * ClampF(dist, minKeep, maxKeep);
				const Vector clampedLocal = InvTransformPointOrtho3x4(calGp.wristToWorld, clampedCenterWorld);
				s_SrvGrab.initialWristLocalCenter = clampedLocal;
				s_SrvGrab.targetWristLocalCenter = clampedLocal;
				s_SrvGrab.seatDurationMs = 0ULL;
			}
			else if (s_SrvGrab.hasServerOBB && skinSurfaceDist <= 2.0f)
			{
				const float effHalfThick = ComputeEffectivePalmHalfThickness(
					s_SrvGrab.initialObjRot, s_SrvGrab.obbHalfExtents, calGp.wristToWorld);
				const float tx = ClampF(initWristLocal.x, 2.45f, 5.05f);
				const float ty = palmSkinLocal.y + effHalfThick;
				const float tz = ClampF(initWristLocal.z, palmSkinLocal.z - 1.25f, palmSkinLocal.z + 1.25f);
				s_SrvGrab.targetWristLocalCenter = Vector(tx, ty, tz);
				const float seatDelta = Len3(s_SrvGrab.targetWristLocalCenter - initWristLocal);
				s_SrvGrab.seatDurationMs = (bIsTeleport || seatDelta <= 0.12f) ? 0ULL : 90ULL;
			}
			else
			{
				const float effHalfThick = ComputeEffectivePalmHalfThickness(
					s_SrvGrab.initialObjRot, s_SrvGrab.obbHalfExtents, calGp.wristToWorld);
				s_SrvGrab.targetWristLocalCenter = Vector(
					palmSkinLocal.x,
					palmSkinLocal.y + effHalfThick,
					palmSkinLocal.z);
				s_SrvGrab.seatDurationMs = bIsTeleport ? 0ULL : 115ULL;
			}
			s_SrvGrab.hasCalibratedSeating = true;
		}

		float R_obj[3][3]{};
		Mul3x3(gp.wristR, s_SrvGrab.R_rel, R_obj);
		outTargetAng = AnglesFromRot3x3(R_obj);

		const uint64_t seatNowMs = GetTickCount64();
		float seatBlend = 1.0f;
		if (!bIsTeleport && s_SrvGrab.seatDurationMs > 0ULL &&
			seatNowMs >= s_SrvGrab.attachTickMs &&
			(seatNowMs - s_SrvGrab.attachTickMs) < s_SrvGrab.seatDurationMs)
		{
			seatBlend = SmoothStep01(
				static_cast<float>(seatNowMs - s_SrvGrab.attachTickMs) /
				static_cast<float>(s_SrvGrab.seatDurationMs));
		}

		Vector activeLocalCenter = s_SrvGrab.initialWristLocalCenter +
			(s_SrvGrab.targetWristLocalCenter - s_SrvGrab.initialWristLocalCenter) * seatBlend;

		if (!s_SrvGrab.isLargeObject && seatBlend >= 1.0f)
		{
			const Vector& livePalmSkinLocal = gp.palmSkinLocal;
			const float push = ComputeMinimumPalmClearancePush(
				R_obj, s_SrvGrab.obbHalfExtents, gp.wristToWorld, activeLocalCenter, livePalmSkinLocal.y);
			activeLocalCenter.y += ClampF(push, 0.0f, 6.0f);
		}

		const Vector desiredCenterWorld = TransformPoint3x4(gp.wristToWorld, activeLocalCenter);
		outTargetPos = desiredCenterWorld - RotateVec3x3(R_obj, s_SrvGrab.localOBBCenter);
		if (!IsFiniteVec3(outTargetPos) ||
		    !std::isfinite(outTargetAng.x) || !std::isfinite(outTargetAng.y) || !std::isfinite(outTargetAng.z))
		{
			return false;
		}

		*reinterpret_cast<Vector*>(reinterpret_cast<uintptr_t>(grabCtrl) + kGrabOff_TargetPos) = outTargetPos;
		*reinterpret_cast<QAngle*>(reinterpret_cast<uintptr_t>(grabCtrl) + kGrabOff_TargetAng) = outTargetAng;
		NeutralizeVMGrabAndClientClone(game, vr, grabCtrl, nullptr, srvEnt);
		MaintainServerGrabState(game, vr, grabCtrl, nullptr);
		if (srvEnt)
		{
			WakeServerEntityPhysics(srvEnt);
			Vector propLin(0.0f, 0.0f, 0.0f), propAng(0.0f, 0.0f, 0.0f);
			if (QueryServerEntityPhysicsVelocity(srvEnt, propLin, propAng))
				s_SrvGrab.PushPropVel(seatNowMs, propLin, propAng);
		}

		if (s_SrvGrab.heldEntIndex > 0)
		{
			const Vector wristLocalOrig = InvTransformPointOrtho3x4(gp.wristToWorld, outTargetPos);
			s_HeldSnapshot.Publish(
				s_SrvGrab.heldEntIndex,
				vr->m_HoldingWithLeftHand,
				s_SrvGrab.R_rel,
				wristLocalOrig,
				s_SrvGrab.localOBBCenter,
				s_SrvGrab.obbHalfExtents,
				seatNowMs);
		}

		if (srvEnt && s_SrvGrab.heldEntIndex > 0)
		{
			const uint64_t nowMs = seatNowMs;
			matrix3x4_t coord{};
			if (ReadFreshServerCoordFrame(game, srvEnt, coord))
			{
			float R_act[3][3]{};
			for (int r = 0; r < 3; ++r)
			{
				for (int c = 0; c < 3; ++c)
					R_act[r][c] = coord[r][c];
			}
			const Vector actualPos(coord[0][3], coord[1][3], coord[2][3]);
			const QAngle actualAng = AnglesFromRot3x3(R_act);
			const float posErr = Len3(actualPos - outTargetPos);

			if (!s_SrvGrab.hasSettledInHand && seatBlend >= 1.0f &&
				(posErr <= 4.0f || nowMs < s_SrvGrab.attachTickMs || (nowMs - s_SrvGrab.attachTickMs) >= 350ULL))
			{
				s_SrvGrab.hasSettledInHand = true;
			}

			float curTargetSpeed = s_SrvGrab.lastTargetSpeed;
			if (s_SrvGrab.hasLastTarget && nowMs >= s_SrvGrab.lastTargetTickMs + 5ULL)
			{
				const float dtSec = static_cast<float>(nowMs - s_SrvGrab.lastTargetTickMs) * 0.001f;
				curTargetSpeed = (dtSec <= 0.25f)
					? Len3(outTargetPos - s_SrvGrab.lastTargetPos) / dtSec
					: 0.0f;
				s_SrvGrab.lastTargetSpeed = curTargetSpeed;
				s_SrvGrab.lastTargetPos = outTargetPos;
				s_SrvGrab.lastTargetTickMs = nowMs;
			}
			else if (!s_SrvGrab.hasLastTarget)
			{
				s_SrvGrab.lastTargetPos = outTargetPos;
				s_SrvGrab.lastTargetTickMs = nowMs;
				s_SrvGrab.lastTargetSpeed = 0.0f;
				s_SrvGrab.hasLastTarget = true;
				curTargetSpeed = 0.0f;
			}

			bool blocked = false;
			if (s_SrvGrab.hasSettledInHand)
			{
				const float allowedLag = 3.0f + 0.06f * curTargetSpeed;
				blocked = s_SrvGrab.wasWallBlocked ? (posErr > allowedLag * 0.5f) : (posErr > allowedLag);
				if (blocked)
				{
					const float impactSpeedMps = std::max(
						UnitsPerSecToMps(vr, curTargetSpeed),
						GetControllerSpeedMps(vr, vr->m_HoldingWithLeftHand));
					const float impactAmp = VR::ComputeImpactHapticAmplitude(impactSpeedMps, 0.10f, 2.3f);
					if (!s_SrvGrab.wasWallBlocked)
						TriggerControllerHaptic(vr, vr->m_HoldingWithLeftHand, 900, impactAmp, 60ULL, s_SrvGrab.lastHapticTickMs);
					else if (posErr > allowedLag + 3.0f)
						TriggerControllerHaptic(vr, vr->m_HoldingWithLeftHand, 750, impactAmp, 120ULL, s_SrvGrab.lastHapticTickMs);
				}
			}
			s_SrvGrab.wasWallBlocked = blocked;

			VRHands::HeldHandPhysicsFeedback fb{};
			fb.heldEntIndex = s_SrvGrab.heldEntIndex;
			fb.holdingLeftHand = vr->m_HoldingWithLeftHand;
			fb.targetEntPos = outTargetPos;
			fb.targetEntAng = outTargetAng;
			fb.actualEntPos = s_SrvGrab.hasSettledInHand ? actualPos : outTargetPos;
			fb.actualEntAng = s_SrvGrab.hasSettledInHand ? actualAng : outTargetAng;
			fb.targetWristToWorld = gp.wristToWorld;
			fb.isWallBlocked = blocked;
			VRHands::PublishHeldHandPhysicsFeedback(fb);
			}
		}

		return true;
	}
}
