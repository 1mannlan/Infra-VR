#include "grab_internal.h"
#include "../engine/game.h"
#include "../vr/vr_session.h"

namespace
{
	using namespace VRGrabInternal;

	struct ClientCurlState
	{
		struct PoseMemo
		{
			bool valid = false;
			int heldIdx = -1;
			bool holdLeft = false;
			bool isLeftModelRig = false;
			bool mirrorLocalZ = false;
			bool usePhoneOpenTable = false;
			ICollideable* collideable = nullptr;
			int solidType = 0;
			bool useLiveRigidMap = false;
			matrix3x4_t relHandToColl{};
			Vector obbMins{ 0.0f, 0.0f, 0.0f };
			Vector obbMaxs{ 0.0f, 0.0f, 0.0f };
			float splays[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
			float rawMaxCurl[5]{ 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
		};

		std::atomic<bool> active{ false };
		std::atomic<float> smoothed[5]{
			{ 1.0f }, { 1.0f }, { 1.0f }, { 1.0f }, { 1.0f }
		};
		std::atomic<int> lastEntIndex{ -1 };
		std::mutex memoMutex;
		PoseMemo memo{};
	};

	ClientCurlState s_ClientCurl[2];

	bool IsValidBoundsPair(const Vector& mins, const Vector& maxs) noexcept
	{
		return VRMath::IsFiniteVec(mins) &&
		       VRMath::IsFiniteVec(maxs) &&
		       mins.x <= maxs.x &&
		       mins.y <= maxs.y &&
		       mins.z <= maxs.z;
	}

	bool MatricesNearlyEqual(const matrix3x4_t& a, const matrix3x4_t& b, float rotEps, float posEps) noexcept
	{
		for (int r = 0; r < 3; ++r)
		{
			for (int c = 0; c < 3; ++c)
			{
				if (!(std::fabs(a[r][c] - b[r][c]) <= rotEps))
					return false;
			}
			if (!(std::fabs(a[r][3] - b[r][3]) <= posEps))
				return false;
		}
		return true;
	}

	bool QueryEntityCollideableBounds(
		const void* ent,
		ICollideable*& outCollideable,
		Vector& outMins,
		Vector& outMaxs,
		size_t preValidatedEntBytes = 0u)
	{
		outCollideable = nullptr;
		if (!ent)
			return false;
		if (preValidatedEntBytes < sizeof(uintptr_t) && !SigScanner::IsPlausibleUserPtr(ent, sizeof(uintptr_t)))
			return false;

		const auto srvSnap = SigScanner::ServerRanges().ReadSnapshot();
		const auto cliSnap = SigScanner::ClientRanges().ReadSnapshot();
		auto isModReadable = [&](const void* ptr, size_t len) noexcept -> bool {
			return srvSnap.IsReadable(ptr, len, false) ||
			       cliSnap.IsReadable(ptr, len, true);
		};
		auto isModCode = [&](const void* ptr, size_t len) noexcept -> bool {
			return srvSnap.IsCode(ptr, len, false) ||
			       cliSnap.IsCode(ptr, len, true);
		};

		const uintptr_t entVtbl = *reinterpret_cast<const uintptr_t*>(ent);
		const void* entVtblPtr = reinterpret_cast<const void*>(entVtbl);
		if (!entVtbl || !isModReadable(entVtblPtr, 0x10u))
			return false;

		typedef ICollideable* (__thiscall* tGetCollideable)(const void*);
		auto fnGetCollideable = *reinterpret_cast<tGetCollideable const*>(entVtbl + 0x0Cu); // slot 3
		const void* fnGetCollPtr = reinterpret_cast<const void*>(fnGetCollideable);
		if (!fnGetCollideable || !isModCode(fnGetCollPtr, 4u))
			return false;
		ICollideable* coll = fnGetCollideable(ent);
		if (!coll)
			return false;

		const uintptr_t entAddr = reinterpret_cast<uintptr_t>(ent);
		const uintptr_t collAddr = reinterpret_cast<uintptr_t>(coll);
		const bool collInsideValidatedEnt =
			(preValidatedEntBytes >= sizeof(uintptr_t)) &&
			(collAddr >= entAddr) &&
			((collAddr - entAddr) <= (preValidatedEntBytes - sizeof(uintptr_t)));
		if (!collInsideValidatedEnt && !SigScanner::IsPlausibleUserPtr(coll, sizeof(uintptr_t)))
			return false;

		const uintptr_t collVtbl = *reinterpret_cast<const uintptr_t*>(coll);
		const void* collVtblPtr = reinterpret_cast<const void*>(collVtbl);
		if (!collVtbl || !isModReadable(collVtblPtr, 0x0Cu))
			return false;

		typedef const Vector& (__thiscall* tOBBVec)(const void*);
		auto fnMins = *reinterpret_cast<tOBBVec const*>(collVtbl + 0x04u);
		auto fnMaxs = *reinterpret_cast<tOBBVec const*>(collVtbl + 0x08u);
		const void* fnMinsPtr = reinterpret_cast<const void*>(fnMins);
		const void* fnMaxsPtr = reinterpret_cast<const void*>(fnMaxs);
		if (!fnMins || !fnMaxs || !isModCode(fnMinsPtr, 4u) || !isModCode(fnMaxsPtr, 4u))
			return false;

		const Vector mins = fnMins(coll);
		const Vector maxs = fnMaxs(coll);
		if (!IsValidBoundsPair(mins, maxs))
			return false;

		outMins = mins;
		outMaxs = maxs;
		outCollideable = coll;
		return true;
	}

	bool QueryClientCollideableBounds(
		Game* game,
		int entIndex,
		ICollideable*& outCollideable,
		Vector& outMins,
		Vector& outMaxs,
		matrix3x4_t& outCollToWorld,
		int& outSolidType)
	{
		outCollideable = nullptr;
		if (!game || entIndex <= 0)
			return false;
		void* clientEnt = game->GetClientEntity(entIndex);
		ICollideable* coll = nullptr;
		Vector mins{}, maxs{};
		if (!QueryEntityCollideableBounds(clientEnt, coll, mins, maxs))
			return false;

		SigScanner::ClientRanges().Update(game->m_BaseClient);
		const auto cliSnap = SigScanner::ClientRanges().ReadSnapshot();
		const uintptr_t collVtbl = *reinterpret_cast<const uintptr_t*>(coll);
		if (!collVtbl || !cliSnap.IsReadable(reinterpret_cast<const void*>(collVtbl), 0x30u))
			return false;

		typedef const matrix3x4_t& (__thiscall* tCollToWorld)(const void*);
		typedef int(__thiscall* tGetSolid)(const void*);

		auto fnXform = *reinterpret_cast<tCollToWorld const*>(collVtbl + 0x28u);
		auto fnSolid = *reinterpret_cast<tGetSolid const*>(collVtbl + 0x2Cu);
		if (!fnXform || !cliSnap.IsCode(reinterpret_cast<const void*>(fnXform), 4u))
			return false;

		const matrix3x4_t xform = fnXform(coll);
		if (!VRMath::IsFiniteMatrix3x4(xform))
			return false;

		outMins = mins;
		outMaxs = maxs;
		outCollToWorld = xform;
		outSolidType = (fnSolid && cliSnap.IsCode(reinterpret_cast<const void*>(fnSolid), 4u))
			? fnSolid(coll)
			: 6;
		outCollideable = coll;
		return true;
	}

	float SweepSphereAgainstLocalOBB(
		const Vector& localStart,
		const Vector& localEnd,
		const Vector& obbMins,
		const Vector& obbMaxs,
		float padRadius)
	{
		return VRMath::SweepSphereAgainstLocalOBB(localStart, localEnd, obbMins, obbMaxs, padRadius);
	}
}

namespace VRGrabInternal
{
	void ResetClientCurlSlot(int slotIdx, bool physicalLeftHand)
	{
		ClientCurlState& st = s_ClientCurl[slotIdx];
		st.active.store(false, std::memory_order_release);
		for (int i = 0; i < 5; ++i)
			st.smoothed[i].store(1.0f, std::memory_order_relaxed);
		st.lastEntIndex.store(-1, std::memory_order_relaxed);
		{
			std::lock_guard<std::mutex> lock(st.memoMutex);
			st.memo = ClientCurlState::PoseMemo{};
		}
		if (!VRInventory::IsHandHoldingBattery(physicalLeftHand))
			VRHands::ClearFingerCurlLimits(physicalLeftHand);
	}

	bool QueryServerCollideableBounds(
		const void* srvEnt,
		Vector& outMins,
		Vector& outMaxs,
		ICollideable** outCollideable)
	{
		ICollideable* coll = nullptr;
		const bool ok = QueryEntityCollideableBounds(srvEnt, coll, outMins, outMaxs, 0u);
		if (outCollideable)
			*outCollideable = coll;
		return ok;
	}

	bool QueryPrevalidatedServerCollideableBounds(
		const void* srvEnt,
		size_t validatedEntBytes,
		Vector& outMins,
		Vector& outMaxs,
		ICollideable** outCollideable)
	{
		ICollideable* coll = nullptr;
		const bool ok = QueryEntityCollideableBounds(srvEnt, coll, outMins, outMaxs, validatedEntBytes);
		if (outCollideable)
			*outCollideable = coll;
		return ok;
	}

	bool ClipSweptSphereToCollideable(
		IEngineTrace* engineTrace,
		ICollideable* collideable,
		const Vector& startWorld,
		const Vector& endWorld,
		float radius,
		float& outFraction,
		bool& outStartSolid)
	{
		outFraction = 1.0f;
		outStartSolid = false;
		if (!engineTrace || !collideable ||
		    !VRMath::IsFiniteVec(startWorld) || !VRMath::IsFiniteVec(endWorld) ||
		    !std::isfinite(radius) || radius < 0.0f)
		{
			return false;
		}
		typedef void(__thiscall* tClipRayToCollideable)(
			void* thisptr,
			const Ray_t& ray,
			unsigned int fMask,
			ICollideable* pCollideable,
			trace_t* pTrace);

		static SigScanner::VtableSlotCache<> s_ClipCache;
		auto fnClip = s_ClipCache.ResolveByOffset<tClipRayToCollideable>(engineTrace, 0x10u, 4u);
		if (!fnClip)
			return false;

		Ray_t ray{};
		const Vector ext(-radius, -radius, -radius);
		const Vector extPos(radius, radius, radius);
		ray.Init(startWorld, endWorld, ext, extPos);

		CGameTrace tr{};
		tr.fraction = 1.0f;
		tr.startsolid = false;
		tr.allsolid = false;

		constexpr unsigned int kClipMask = 0xFFFFFFFFu;
		fnClip(engineTrace, ray, kClipMask, collideable, &tr);

		outStartSolid = tr.startsolid || tr.allsolid;
		outFraction = tr.fraction;
		return outStartSolid || (tr.fraction < 1.0f);
	}
}

namespace VRGrab
{
	using namespace VRGrabInternal;

	bool UpdateHeldObjectFingerCollision(Game* game, VR* vr, float outMaxFingerCurl[5])
	{
		if (outMaxFingerCurl)
		{
			for (int i = 0; i < 5; ++i)
				outMaxFingerCurl[i] = 1.0f;
		}

		if (!game || !vr || !vr->m_IsVREnabled || !game->m_EngineClient || !game->m_EngineClient->IsInGame())
		{
			ResetClientCurlSlot(0, false);
			ResetClientCurlSlot(1, true);
			return false;
		}

		// Keep client-side VM-grab / attached-clone handles cleared on the client main thread.
		const int localIdx = game->m_EngineClient->GetLocalPlayer();
		void* localClientPlayer = (localIdx > 0) ? game->GetClientEntity(localIdx) : nullptr;
		static void* s_LastValidatedClientPlayer = nullptr;
		const size_t kClientPlayerCheckBytes = std::max(kCliPlayer_AttachedObj, kCliPlayer_HeldObj) + sizeof(uint32_t);
		const bool clientPlayerValid = (localClientPlayer != nullptr) &&
			(localClientPlayer == s_LastValidatedClientPlayer ||
			 (SigScanner::IsWritableMemoryRange(localClientPlayer, kClientPlayerCheckBytes) &&
			  ((s_LastValidatedClientPlayer = localClientPlayer) != nullptr)));
		if (clientPlayerValid)
		{
			const uintptr_t cpAddr = reinterpret_cast<uintptr_t>(localClientPlayer);
			*reinterpret_cast<uint8_t*>(cpAddr + kCliPlayer_UsingVMGrab) = 0u;
			*reinterpret_cast<uint8_t*>(cpAddr + kCliPlayer_CarriedByLocal) = 0u;
			*reinterpret_cast<uint32_t*>(cpAddr + kCliPlayer_AttachedObj) = 0xFFFFFFFFu;
		}

		int heldIdx = -1;
		bool holdLeft = vr->m_HoldingWithLeftHand;
		float R_rel[3][3]{
			{ 1.0f, 0.0f, 0.0f },
			{ 0.0f, 1.0f, 0.0f },
			{ 0.0f, 0.0f, 1.0f }
		};
		Vector wristLocalObjOrigin(0.0f, 0.0f, 0.0f);
		unsigned long long snapTickMs = 0;
		const bool hasSnap = vr->m_IsHoldingObject &&
			s_HeldSnapshot.Read(heldIdx, holdLeft, R_rel, wristLocalObjOrigin, snapTickMs);

		if (heldIdx <= 0 && clientPlayerValid)
		{
			const uint32_t ehInfra = *reinterpret_cast<const uint32_t*>(
				reinterpret_cast<uintptr_t>(localClientPlayer) + kCliPlayer_HeldObj);
			heldIdx = SourceEntities::DecodeEHandleIndex(ehInfra, GetMaxEntitiesLimit(game));
		}

		if (!vr->m_IsHoldingObject || heldIdx <= 0)
		{
			ResetClientCurlSlot(0, false);
			ResetClientCurlSlot(1, true);
			return false;
		}

		const int activeSlot = holdLeft ? 1 : 0;
		const int otherSlot = holdLeft ? 0 : 1;
		ResetClientCurlSlot(otherSlot, !holdLeft);

		ICollideable* collideable = nullptr;
		Vector obbMins(0.0f, 0.0f, 0.0f), obbMaxs(0.0f, 0.0f, 0.0f);
		matrix3x4_t collToWorld{};
		int solidType = 0;
		if (!QueryClientCollideableBounds(game, heldIdx, collideable, obbMins, obbMaxs, collToWorld, solidType))
		{
			ResetClientCurlSlot(activeSlot, holdLeft);
			return false;
		}

		VRHandGripPose handPose{};
		if (!VRHands::ComputeHandGripPose(vr, holdLeft, vr->m_SetupOrigin, handPose, true) || !handPose.valid)
		{
			ResetClientCurlSlot(activeSlot, holdLeft);
			return false;
		}

		bool useLiveRigidMap = false;
		matrix3x4_t liveObjToWorld{};
		if (hasSnap && (GetTickCount64() - snapTickMs) <= 250ULL)
		{
			float wristR[3][3]{};
			for (int r = 0; r < 3; ++r)
			{
				for (int c = 0; c < 3; ++c)
					wristR[r][c] = handPose.wristToWorld[r][c];
			}
			float R_obj_live[3][3]{};
			Mul3x3(wristR, R_rel, R_obj_live);
			const Vector origLive = TransformPoint3x4(handPose.wristToWorld, wristLocalObjOrigin);
			const Vector origClient(collToWorld[0][3], collToWorld[1][3], collToWorld[2][3]);
			if (LenSq3(origClient - origLive) <= 16.0f)
			{
				for (int r = 0; r < 3; ++r)
				{
					liveObjToWorld[r][0] = R_obj_live[r][0];
					liveObjToWorld[r][1] = R_obj_live[r][1];
					liveObjToWorld[r][2] = R_obj_live[r][2];
				}
				liveObjToWorld[0][3] = origLive.x;
				liveObjToWorld[1][3] = origLive.y;
				liveObjToWorld[2][3] = origLive.z;
				useLiveRigidMap = true;
			}
		}

		const auto& liveSplays = holdLeft ? vr->m_LeftFingerSplay : vr->m_RightFingerSplay;
		ClientCurlState& st = s_ClientCurl[activeSlot];

		matrix3x4_t invRefFrame{};
		VRMath::InvertRigidMatrix3x4(useLiveRigidMap ? liveObjToWorld : collToWorld, invRefFrame);
		matrix3x4_t relHandToRef{};
		VRMath::MultiplyMatrix3x4(invRefFrame, handPose.wristToWorld, relHandToRef);

		float rawMaxCurl[5]{ 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
		bool usedMemo = false;
		{
			std::lock_guard<std::mutex> lock(st.memoMutex);
			const ClientCurlState::PoseMemo& m = st.memo;
			if (m.valid &&
			    m.heldIdx == heldIdx &&
			    m.holdLeft == holdLeft &&
			    m.isLeftModelRig == handPose.isLeftModelRig &&
			    m.mirrorLocalZ == handPose.mirrorLocalZ &&
			    m.usePhoneOpenTable == handPose.usePhoneOpenTable &&
			    m.collideable == collideable &&
			    m.solidType == solidType &&
			    m.useLiveRigidMap == useLiveRigidMap &&
			    LenSq3(m.obbMins - obbMins) <= 1e-6f &&
			    LenSq3(m.obbMaxs - obbMaxs) <= 1e-6f &&
			    MatricesNearlyEqual(m.relHandToColl, relHandToRef, 0.001f, 0.003f) &&
			    std::fabs(m.splays[0] - liveSplays[0]) <= 0.002f &&
			    std::fabs(m.splays[1] - liveSplays[1]) <= 0.002f &&
			    std::fabs(m.splays[2] - liveSplays[2]) <= 0.002f &&
			    std::fabs(m.splays[3] - liveSplays[3]) <= 0.002f)
			{
				for (int i = 0; i < 5; ++i)
					rawMaxCurl[i] = m.rawMaxCurl[i];
				usedMemo = true;
			}
		}

		if (!usedMemo)
		{
			auto mapHandPointToCollideableWorld = [&](const Vector& pWorld) -> Vector
			{
				if (!useLiveRigidMap)
					return pWorld;
				const Vector pObjLocal = InvTransformPointOrtho3x4(liveObjToWorld, pWorld);
				return TransformPoint3x4(collToWorld, pObjLocal);
			};

			constexpr int kCurlSteps = 12;
			const bool canClipTrace = (game->m_EngineTrace != nullptr) && (solidType != 0);
			const Vector objLocalCenter = (obbMins + obbMaxs) * 0.5f;
			const Vector objWorldCenter = TransformPoint3x4(collToWorld, objLocalCenter);

			auto sweepPadSphere = [&](const Vector& p0, const Vector& p1, float rawRadius, bool allowInitialStartSolid) -> float
			{
				const float padRad = ClampF(rawRadius * 0.50f, 0.14f, 0.24f);
				const Vector segDelta = p1 - p0;
				const Vector toCenter = objWorldCenter - p0;
				const bool movingInward = (Dot3(segDelta, toCenter) > 0.0f);

				const Vector loc0 = InvTransformPointOrtho3x4(collToWorld, p0);
				const Vector loc1 = InvTransformPointOrtho3x4(collToWorld, p1);
				if (canClipTrace)
				{
					// OBB pre-filter avoids expensive ClipRayToCollideable VCalls when segment never enters padded OBB.
					if (SweepSphereAgainstLocalOBB(loc0, loc1, obbMins, obbMaxs, padRad + 0.10f) > 1.0f)
						return 2.0f;

					float trFrac = 1.0f;
					bool startSolid = false;
					if (ClipSweptSphereToCollideable(game->m_EngineTrace, collideable, p0, p1, padRad, trFrac, startSolid))
					{
						if (startSolid)
							return (allowInitialStartSolid && movingInward) ? 0.0f : 2.0f;
						return trFrac;
					}
					return 2.0f;
				}

				const float hitFrac = SweepSphereAgainstLocalOBB(loc0, loc1, obbMins, obbMaxs, padRad);
				if (hitFrac <= 0.0f)
					return (allowInitialStartSolid && movingInward) ? 0.0f : 2.0f;
				return hitFrac;
			};

			for (int f = 0; f < 5; ++f)
			{
				const float splay = (f == 0) ? 0.0f : liveSplays[f - 1];
				Vector prevJoints[5]{};
				float segRadii[4]{};
				VRHands::EvaluateFingerWorldChain(handPose, f, 0.0f, splay, prevJoints, segRadii);
				for (int j = 0; j < 5; ++j)
					prevJoints[j] = mapHandPointToCollideableWorld(prevJoints[j]);

				float stopCurl = 1.0f;
				for (int step = 1; step <= kCurlSteps; ++step)
				{
					const float cPrev = static_cast<float>(step - 1) / static_cast<float>(kCurlSteps);
					const float cNext = static_cast<float>(step) / static_cast<float>(kCurlSteps);

					Vector nextJoints[5]{};
					VRHands::EvaluateFingerWorldChain(handPose, f, cNext, splay, nextJoints, segRadii);
					for (int j = 0; j < 5; ++j)
						nextJoints[j] = mapHandPointToCollideableWorld(nextJoints[j]);

					float earliestFrac = 2.0f;

					const Vector prevSamples[3] = {
						prevJoints[4],
						(prevJoints[3] + prevJoints[4]) * 0.5f,
						prevJoints[3]
					};
					const Vector nextSamples[3] = {
						nextJoints[4],
						(nextJoints[3] + nextJoints[4]) * 0.5f,
						nextJoints[3]
					};
					const float sampleRadii[3] = {
						segRadii[3],
						segRadii[3],
						segRadii[2]
					};

					for (int sIdx = 0; sIdx < 3; ++sIdx)
					{
						const bool allowStartSolid = (step > 1) || (sIdx == 0);
						const float hitFrac = sweepPadSphere(prevSamples[sIdx], nextSamples[sIdx], sampleRadii[sIdx], allowStartSolid);
						if (hitFrac < earliestFrac)
							earliestFrac = hitFrac;
					}

					if (earliestFrac <= 1.0f)
					{
						stopCurl = ClampF(cPrev + (cNext - cPrev) * ClampF(earliestFrac, 0.0f, 1.0f), 0.04f, 1.0f);
						break;
					}

					for (int j = 0; j < 5; ++j)
						prevJoints[j] = nextJoints[j];
				}

				rawMaxCurl[f] = stopCurl;
			}

			std::lock_guard<std::mutex> lock(st.memoMutex);
			st.memo.valid = true;
			st.memo.heldIdx = heldIdx;
			st.memo.holdLeft = holdLeft;
			st.memo.isLeftModelRig = handPose.isLeftModelRig;
			st.memo.mirrorLocalZ = handPose.mirrorLocalZ;
			st.memo.usePhoneOpenTable = handPose.usePhoneOpenTable;
			st.memo.collideable = collideable;
			st.memo.solidType = solidType;
			st.memo.useLiveRigidMap = useLiveRigidMap;
			st.memo.relHandToColl = relHandToRef;
			st.memo.obbMins = obbMins;
			st.memo.obbMaxs = obbMaxs;
			for (int i = 0; i < 4; ++i)
				st.memo.splays[i] = liveSplays[i];
			for (int i = 0; i < 5; ++i)
				st.memo.rawMaxCurl[i] = rawMaxCurl[i];
		}

		const bool freshObject = (st.lastEntIndex.load(std::memory_order_relaxed) != heldIdx) ||
		                         !st.active.load(std::memory_order_relaxed);
		st.lastEntIndex.store(heldIdx, std::memory_order_relaxed);

		float finalLimits[5]{};
		for (int i = 0; i < 5; ++i)
		{
			float sm = st.smoothed[i].load(std::memory_order_relaxed);
			if (freshObject)
			{
				sm = rawMaxCurl[i];
			}
			else
			{
				const float alpha = (rawMaxCurl[i] < sm) ? 0.65f : 0.30f;
				sm += (rawMaxCurl[i] - sm) * alpha;
			}
			st.smoothed[i].store(sm, std::memory_order_relaxed);
			finalLimits[i] = ClampF(sm, 0.04f, 1.0f);
			if (outMaxFingerCurl)
				outMaxFingerCurl[i] = finalLimits[i];
		}
		st.active.store(true, std::memory_order_release);

		VRHands::SetFingerCurlLimits(holdLeft, finalLimits);
		return true;
	}
}
