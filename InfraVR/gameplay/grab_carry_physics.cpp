#include "grab_internal.h"
#include "../engine/cvar.h"
#include "../engine/game.h"
#include "../vr/vr_session.h"

namespace
{
	using namespace VRGrabInternal;

	// Computes the hand's instantaneous pure linear & angular velocity averaged over the last 35 ms.
	bool ComputeRecentHandVelocity(bool physicalLeftHand, Vector& outLinVelWorld, Vector& outAngVelWorldDeg)
	{
		outLinVelWorld = Vector(0.0f, 0.0f, 0.0f);
		outAngVelWorldDeg = Vector(0.0f, 0.0f, 0.0f);

		const uint64_t nowMs = GetTickCount64();
		constexpr uint64_t kShortWindowMs = 35ULL;

		Vector sumLin(0.0f, 0.0f, 0.0f);
		Vector sumAng(0.0f, 0.0f, 0.0f);
		float wSum = 0.0f;

		{
			std::lock_guard<std::mutex> lock(s_ThrowHistMutex);
			const HandThrowHistory& hist = s_ThrowHist[physicalLeftHand ? 1 : 0];
			for (int i = 0; i < hist.count; ++i)
			{
				const int idx = (hist.writeIdx - 1 - i + HandThrowHistory::kCapacity) % HandThrowHistory::kCapacity;
				const HandThrowSample& s = hist.samples[idx];
				if (s.tickMs == 0ULL || nowMs < s.tickMs || (nowMs - s.tickMs) > kShortWindowMs)
					continue;
				const float ageFrac = static_cast<float>(nowMs - s.tickMs) / static_cast<float>(kShortWindowMs);
				const float w = 1.0f - 0.4f * ageFrac;
				sumLin = sumLin + s.linVelWorld * w;
				sumAng = sumAng + s.angVelWorldDeg * w;
				wSum += w;
			}
		}

		if (wSum <= 1e-4f)
			return false;

		outLinVelWorld = sumLin * (1.0f / wSum);
		outAngVelWorldDeg = sumAng * (1.0f / wSum);
		return true;
	}
}

namespace VRGrabInternal
{
	bool ValidateServerEntInfoArray(uintptr_t entArrayBase, int maxEnts)
	{
		if (entArrayBase == 0 || maxEnts <= 0)
			return false;
		const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(entArrayBase)) << 32) |
			static_cast<uint32_t>(maxEnts);
		static std::atomic<uint64_t> s_ValidatedKey{ 0ULL };
		if (s_ValidatedKey.load(std::memory_order_acquire) == key)
			return true;
		if (!SigScanner::IsReadableMemoryRange(
			reinterpret_cast<const void*>(entArrayBase + 4u),
			static_cast<size_t>(maxEnts) * 24u))
		{
			return false;
		}
		s_ValidatedKey.store(key, std::memory_order_release);
		return true;
	}

	bool TryGetServerEntArrayBase(const Game* game, uintptr_t& outBase)
	{
		outBase = 0;
		if (!game || !HasModuleRange(game->m_BaseServer, Offsets::ServerRva::GlobalEntityList, sizeof(uintptr_t)))
			return false;
		SigScanner::ServerRanges().Update(game->m_BaseServer);
		const uintptr_t addr = game->m_BaseServer + Offsets::ServerRva::GlobalEntityList;
		if (!SigScanner::ServerRanges().IsReadable(reinterpret_cast<const void*>(addr), sizeof(uintptr_t), true))
			return false;
		outBase = *reinterpret_cast<const uintptr_t*>(addr);
		return SigScanner::IsPlausibleUserPtr(reinterpret_cast<const void*>(outBase), 32u);
	}

	bool TryReadServerEntInfoFromArray(
		uintptr_t entArrayBase,
		int maxEnts,
		int idx,
		void*& outEnt,
		uint32_t* outSerial,
		bool arrayPreValidated,
		size_t minEntBytes)
	{
		outEnt = nullptr;
		if (outSerial)
			*outSerial = 0u;
		if (idx < 0 || idx >= maxEnts || entArrayBase == 0)
			return false;
		const uintptr_t infoAddr = entArrayBase + 4u + static_cast<uintptr_t>(idx) * 24u;
		if (!arrayPreValidated && !SigScanner::IsReadableMemoryRange(reinterpret_cast<const void*>(infoAddr), 8u))
			return false;
		void* ent = *reinterpret_cast<void* const*>(infoAddr);
		const uint32_t serial = *reinterpret_cast<const uint32_t*>(infoAddr + 4u);
		if (!ent)
			return false;
		if (minEntBytes > 0u && !SigScanner::IsPlausibleUserPtr(ent, minEntBytes))
			return false;
		outEnt = ent;
		if (outSerial)
			*outSerial = serial;
		return true;
	}

	bool TryReadServerEntInfo(const Game* game, int idx, void*& outEnt, uint32_t* outSerial)
	{
		outEnt = nullptr;
		if (outSerial)
			*outSerial = 0u;
		uintptr_t entArrayBase = 0;
		if (idx < 0 || !TryGetServerEntArrayBase(game, entArrayBase))
			return false;
		const int maxEnts = GetMaxEntitiesLimit(game);
		return TryReadServerEntInfoFromArray(entArrayBase, maxEnts, idx, outEnt, outSerial);
	}

	bool IsLiveServerEntityInList(Game* game, const void* candidate, int* outIdx)
	{
		if (outIdx)
			*outIdx = -1;
		uintptr_t entArrayBase = 0;
		if (!candidate || !game || !TryGetServerEntArrayBase(game, entArrayBase))
			return false;
		const int maxEnts = GetMaxEntitiesLimit(game);
		const bool arrayValid = ValidateServerEntInfoArray(entArrayBase, maxEnts);
		for (int idx = 1; idx < maxEnts; ++idx)
		{
			void* ent = nullptr;
			if (!TryReadServerEntInfoFromArray(entArrayBase, maxEnts, idx, ent, nullptr, arrayValid, 0u) || ent != candidate)
				continue;
			if (!SigScanner::IsReadableMemoryRange(ent, kSrvEnt_CoordFrame + sizeof(matrix3x4_t)))
				return false;
			const uint32_t eFlags = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(ent) + kSrvEnt_EFlags);
			if ((eFlags & 0x1u) != 0u) // EFL_KILLME
				return false;
			if (outIdx)
				*outIdx = idx;
			return true;
		}
		return false;
	}

	int ResolveServerEntityIndex(Game* game, void* serverEnt, uint32_t eh)
	{
		const int maxEnts = GetMaxEntitiesLimit(game);
		const int ehIdx = SourceEntities::DecodeEHandleIndex(eh, maxEnts);
		if (ehIdx > 0)
			return ehIdx;
		if (game && serverEnt && game->m_Offsets && game->m_Offsets->CBaseEntity_entindex.address &&
			SigScanner::IsPlausibleUserPtr(serverEnt, sizeof(void*)) &&
			SigScanner::ServerRanges().IsCode(reinterpret_cast<const void*>(game->m_Offsets->CBaseEntity_entindex.address), 4u, true))
		{
			typedef int(__thiscall* tEntIndex)(void*);
			auto fnEntIndex = reinterpret_cast<tEntIndex>(game->m_Offsets->CBaseEntity_entindex.address);
			const int idx = fnEntIndex(serverEnt);
			if (idx > 0 && idx < maxEnts)
				return idx;
		}
		return -1;
	}

	bool ReadFreshServerCoordFrame(const Game* game, void* srvEnt, matrix3x4_t& outCoord)
	{
		if (!SigScanner::IsPlausibleUserPtr(srvEnt, kSrvEnt_CoordFrame + sizeof(matrix3x4_t)))
			return false;
		const uintptr_t entAddr = reinterpret_cast<uintptr_t>(srvEnt);
		const uint32_t eFlags = *reinterpret_cast<const uint32_t*>(entAddr + kSrvEnt_EFlags);
		if ((eFlags & 0x1u) != 0u) // EFL_KILLME
			return false;
		if ((eFlags & 0x800u) != 0u && game && HasExecutableFn(game->m_BaseServer, Offsets::ServerRva::CalcAbsolutePosition))
		{
			typedef void(__thiscall* tCalcAbsPos)(void*);
			auto fnCalcAbs = reinterpret_cast<tCalcAbsPos>(game->m_BaseServer + Offsets::ServerRva::CalcAbsolutePosition);
			fnCalcAbs(srvEnt);
		}
		outCoord = *reinterpret_cast<const matrix3x4_t*>(entAddr + kSrvEnt_CoordFrame);
		return VRMath::IsFiniteMatrix3x4(outCoord);
	}

	void WakeServerEntityPhysics(void* serverEnt)
	{
		if (!serverEnt || !SigScanner::IsReadableMemoryRange(serverEnt, kSrvEnt_PhysicsObject + sizeof(void*)))
			return;
		void* physObj = *reinterpret_cast<void* const*>(reinterpret_cast<uintptr_t>(serverEnt) + kSrvEnt_PhysicsObject);
		if (!physObj || !SigScanner::IsReadableMemoryRange(physObj, sizeof(void*)))
			return;
		const uintptr_t vtbl = *reinterpret_cast<const uintptr_t*>(physObj);
		if (!vtbl || !SigScanner::IsReadableMemoryRange(reinterpret_cast<const void*>(vtbl + SourceEntities::kIPhysicsObjectWakeVtblOff), sizeof(void*)))
			return;
		typedef void(__thiscall* tWake)(void*);
		auto fnWake = *reinterpret_cast<tWake const*>(vtbl + SourceEntities::kIPhysicsObjectWakeVtblOff);
		if (fnWake && SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(fnWake), 1u))
			fnWake(physObj);
	}

	// Effective cross-sectional half-thickness along -palmOutwardNormal so elongated props
	// seat against the VVD inner palm skin by their barrel cross-section rather than half
	// their longitudinal height when grabbed at an angle.
	float ComputeEffectivePalmHalfThickness(
		const float R_obj[3][3],
		const Vector& obbHalfExtents,
		const matrix3x4_t& wristToWorld)
	{
		const Vector palmN(wristToWorld[0][1], wristToWorld[1][1], wristToWorld[2][1]);
		const Vector negPalmObj = InvRotateVec3x3(R_obj, Vector(-palmN.x, -palmN.y, -palmN.z));
		const float rawSupport =
			std::fabs(negPalmObj.x) * obbHalfExtents.x +
			std::fabs(negPalmObj.y) * obbHalfExtents.y +
			std::fabs(negPalmObj.z) * obbHalfExtents.z;

		float hSorted[3] = { obbHalfExtents.x, obbHalfExtents.y, obbHalfExtents.z };
		if (hSorted[0] > hSorted[1]) std::swap(hSorted[0], hSorted[1]);
		if (hSorted[1] > hSorted[2]) std::swap(hSorted[1], hSorted[2]);
		if (hSorted[0] > hSorted[1]) std::swap(hSorted[0], hSorted[1]);
		return std::min(rawSupport, hSorted[1]);
	}

	bool QueryServerEntityPhysicsVelocity(void* srvEnt, Vector& outLinVel, Vector& outAngVel)
	{
		outLinVel = Vector(0.0f, 0.0f, 0.0f);
		outAngVel = Vector(0.0f, 0.0f, 0.0f);
		if (!srvEnt || !SigScanner::IsReadableMemoryRange(srvEnt, kSrvEnt_PhysicsObject + sizeof(void*)))
			return false;

		void* physObj = *reinterpret_cast<void* const*>(
			reinterpret_cast<uintptr_t>(srvEnt) + kSrvEnt_PhysicsObject);
		if (!physObj || !SigScanner::IsReadableMemoryRange(physObj, sizeof(void*)))
			return false;

		const uintptr_t pVtbl = *reinterpret_cast<const uintptr_t*>(physObj);
		if (!pVtbl || !SigScanner::IsReadableMemoryRange(reinterpret_cast<const void*>(pVtbl + SourceEntities::kIPhysicsObjectGetVelVtblOff), sizeof(void*)))
			return false;

		typedef void(__thiscall* tGetVel)(void*, Vector*, Vector*);
		auto fnGetVel = *reinterpret_cast<tGetVel const*>(pVtbl + SourceEntities::kIPhysicsObjectGetVelVtblOff);
		if (!fnGetVel || !SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(fnGetVel), 1u))
			return false;

		fnGetVel(physObj, &outLinVel, &outAngVel);
		if (!IsFiniteVec3(outLinVel) || !IsFiniteVec3(outAngVel))
			return false;
		return true;
	}

	// Restores the prop's exact release velocity (1:1, no artificial boost) onto all moveable IPhysicsObject(s)
	// immediately after CGrabController::DetachEntity so DetachEntity cannot strip its momentum.
	void RestoreReleaseVelocityOnEntity(
		Game* game,
		void* srvEnt,
		const Vector& releaseLinVelWorld,
		const Vector& releaseAngVelLocalDeg)
	{
		if (!game || !srvEnt || !HasModuleRange(game->m_BaseServer, Offsets::ServerRva::PhysicsEnvironment, sizeof(void*)) ||
			!SigScanner::IsReadableMemoryRange(srvEnt, kSrvEnt_PhysicsObject + sizeof(void*)))
		{
			return;
		}
		if (!IsFiniteVec3(releaseLinVelWorld))
			return;

		void* physEnv = *reinterpret_cast<void* const*>(game->m_BaseServer + Offsets::ServerRva::PhysicsEnvironment);
		if (!physEnv || !SigScanner::IsReadableMemoryRange(physEnv, sizeof(void*)))
			return;
		const uintptr_t envVtbl = *reinterpret_cast<const uintptr_t*>(physEnv);
		if (envVtbl && SigScanner::IsReadableMemoryRange(reinterpret_cast<const void*>(envVtbl + 0x13Cu), sizeof(void*)))
		{
			typedef bool(__thiscall* tIsInSim)(void*);
			auto fnInSim = *reinterpret_cast<tIsInSim const*>(envVtbl + 0x13Cu);
			if (fnInSim && SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(fnInSim), 1u) && fnInSim(physEnv))
				return;
		}

		void* physList[16]{};
		int numPhys = 0;
		const uintptr_t entVtbl = *reinterpret_cast<const uintptr_t*>(srvEnt);
		if (entVtbl && SigScanner::IsReadableMemoryRange(reinterpret_cast<const void*>(entVtbl + kSrvEnt_VPhysObjListVt), sizeof(void*)))
		{
			typedef int(__thiscall* tGetObjList)(void*, void**, int);
			auto fnGetList = *reinterpret_cast<tGetObjList const*>(entVtbl + kSrvEnt_VPhysObjListVt);
			if (fnGetList && SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(fnGetList), 1u))
				numPhys = fnGetList(srvEnt, physList, 16);
		}
		numPhys = std::clamp(numPhys, 0, 16);
		if (numPhys == 0)
		{
			void* singlePhys = *reinterpret_cast<void* const*>(
				reinterpret_cast<uintptr_t>(srvEnt) + kSrvEnt_PhysicsObject);
			if (singlePhys)
			{
				physList[0] = singlePhys;
				numPhys = 1;
			}
		}
		if (numPhys <= 0)
			return;

		Vector finalLinVel = releaseLinVelWorld;
		const float finalSpeed = Len3(finalLinVel);
		if (finalSpeed > 1000.0f)
			finalLinVel = finalLinVel * (1000.0f / finalSpeed);

		Vector finalAngVel = IsFiniteVec3(releaseAngVelLocalDeg)
			? releaseAngVelLocalDeg
			: Vector(0.0f, 0.0f, 0.0f);
		const float angMag = Len3(finalAngVel);
		if (angMag > 720.0f)
			finalAngVel = finalAngVel * (720.0f / angMag);

		typedef bool(__thiscall* tPhysBool)(void*);
		typedef void(__thiscall* tPhysVoid)(void*);
		typedef void(__thiscall* tSetVelInst)(void*, const Vector*, const Vector*);

		for (int i = 0; i < numPhys; ++i)
		{
			void* physObj = physList[i];
			if (!physObj || !SigScanner::IsReadableMemoryRange(physObj, sizeof(void*)))
				continue;
			const uintptr_t pVtbl = *reinterpret_cast<const uintptr_t*>(physObj);
			if (!pVtbl || !SigScanner::IsReadableMemoryRange(reinterpret_cast<const void*>(pVtbl), SourceEntities::kIPhysicsObjectSetVelInstVtblOff + sizeof(void*)))
				continue;

			auto fnIsStatic   = *reinterpret_cast<tPhysBool const*>(pVtbl + SourceEntities::kIPhysicsObjectIsStaticVtblOff);
			auto fnIsMoveable = *reinterpret_cast<tPhysBool const*>(pVtbl + SourceEntities::kIPhysicsObjectIsMoveableVtblOff);
			auto fnWake       = *reinterpret_cast<tPhysVoid const*>(pVtbl + SourceEntities::kIPhysicsObjectWakeVtblOff);
			auto fnSetVelInst = *reinterpret_cast<tSetVelInst const*>(pVtbl + SourceEntities::kIPhysicsObjectSetVelInstVtblOff);
			if (!fnSetVelInst || !SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(fnSetVelInst), 1u))
				continue;
			if (fnIsStatic && SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(fnIsStatic), 1u) && fnIsStatic(physObj))
				continue;
			if (fnIsMoveable && SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(fnIsMoveable), 1u) && !fnIsMoveable(physObj))
				continue;

			if (fnWake && SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(fnWake), 1u))
				fnWake(physObj);
			fnSetVelInst(physObj, &finalLinVel, &finalAngVel);
		}
	}

	// Moves carry ownership to the opposite physical hand without dropping or snapping the prop.
	bool TransferCarryToHand(Game* game, VR* vr, bool newHoldLeft)
	{
		std::lock_guard<std::recursive_mutex> grabLock(s_SrvGrabMutex);
		LocalGripPose gpNew{};
		if (!EvaluateHandGripPose(vr, newHoldLeft, gpNew))
			return false;

		void* srvEnt = (s_SrvGrab.lastEHandle != SourceEntities::kInvalidEHandle)
			? ResolveServerEntityByEHandle(game, s_SrvGrab.lastEHandle)
			: nullptr;
		matrix3x4_t coord{};
		if (!srvEnt || !s_SrvGrab.hasLocalCenter || !ReadFreshServerCoordFrame(game, srvEnt, coord))
			return false;
		float R_obj[3][3]{};
		for (int r = 0; r < 3; ++r)
		{
			for (int c = 0; c < 3; ++c)
				R_obj[r][c] = coord[r][c];
		}
		const Vector origin(coord[0][3], coord[1][3], coord[2][3]);
		const Vector centerWorld = origin + RotateVec3x3(R_obj, s_SrvGrab.localOBBCenter);

		MulTransposeA3x3(gpNew.wristR, R_obj, s_SrvGrab.R_rel);
		const Vector initLocal = InvTransformPointOrtho3x4(gpNew.wristToWorld, centerWorld);
		s_SrvGrab.initialWristLocalCenter = initLocal;
		if (s_SrvGrab.isLargeObject)
		{
			s_SrvGrab.targetWristLocalCenter = initLocal;
			s_SrvGrab.seatDurationMs = 0ULL;
		}
		else
		{
			const Vector& ps = gpNew.palmSkinLocal;
			const float effHalfThick = ComputeEffectivePalmHalfThickness(R_obj, s_SrvGrab.obbHalfExtents, gpNew.wristToWorld);
			s_SrvGrab.targetWristLocalCenter = Vector(
				ClampF(initLocal.x, 2.45f, 5.05f),
				ps.y + effHalfThick,
				ClampF(initLocal.z, ps.z - 1.25f, ps.z + 1.25f));
			s_SrvGrab.seatDurationMs = 80ULL;
		}
		s_SrvGrab.hasCalibratedSeating = true;
		s_SrvGrab.hasSettledInHand = true;
		s_SrvGrab.attachTickMs = GetTickCount64();
		s_SrvGrab.wasWallBlocked = false;
		s_SrvGrab.hasLastTarget = false;

		vr->m_HoldingWithLeftHand = newHoldLeft;
		const int newSlot = newHoldLeft ? 1 : 0;
		const int oldSlot = newHoldLeft ? 0 : 1;
		{
			std::lock_guard<std::mutex> gripLock(s_HandGripMutex);
			if (s_HandGrip[newSlot].curlLatched.load(std::memory_order_relaxed))
				s_HandGrip[newSlot].curlSustained.store(true, std::memory_order_relaxed);
			s_HandGrip[oldSlot].curlSustained.store(false, std::memory_order_relaxed);
		}
		s_HeldSnapshot.Clear();
		VRHands::ClearHeldHandPhysicsFeedback();
		ResetClientCurlSlot(0, false);
		ResetClientCurlSlot(1, true);
		return true;
	}

	void* ResolveServerEntityByEHandle(Game* game, uint32_t eh)
	{
		if (eh == SourceEntities::kInvalidEHandle)
			return nullptr;
		const int entryIdx = SourceEntities::DecodeEHandleIndex(eh, GetMaxEntitiesLimit(game));
		const uint32_t serial = SourceEntities::DecodeEHandleSerial(eh);
		void* ent = nullptr;
		uint32_t actualSerial = 0u;
		if (!TryReadServerEntInfo(game, entryIdx, ent, &actualSerial) || actualSerial != serial)
			return nullptr;
		if (!SigScanner::IsReadableMemoryRange(ent, kSrvEnt_CoordFrame + sizeof(matrix3x4_t)))
			return nullptr;
		return ent;
	}

	// Disables Source Engine singleplayer VM-grab / viewmodel held clone hijacking while preserving m_hHeldObject.
	void NeutralizeVMGrabAndClientClone(
		Game* game,
		VR* vr,
		void* grabCtrl,
		void* pServerPlayer,
		void* fallbackSrvEnt)
	{
		if (game)
		{
			static std::atomic<VRCvar::RawConVarView*> s_VmGrabCvar{ nullptr };
			VRCvar::RawConVarView* var = s_VmGrabCvar.load(std::memory_order_acquire);
			if (!var && VRCvar::IsAvailable())
			{
				var = VRCvar::FindVar("player_held_object_use_view_model");
				if (var)
					s_VmGrabCvar.store(var, std::memory_order_release);
			}
			if (var && VRCvar::ReadIntDirect(var, 0) != 0)
				VRCvar::WriteRawInt(var, 0);
		}

		if (!pServerPlayer && grabCtrl && game &&
		    SigScanner::IsReadableMemoryRange(grabCtrl, kGrabOff_PlayerHandle + sizeof(uint32_t)))
		{
			const uint32_t playerEh = *reinterpret_cast<const uint32_t*>(
				reinterpret_cast<uintptr_t>(grabCtrl) + kGrabOff_PlayerHandle);
			pServerPlayer = ResolveServerEntityByEHandle(game, playerEh);
		}

		if (pServerPlayer)
		{
			static std::atomic<uintptr_t> s_ValidatedSrvPlayer{ 0u };
			const uintptr_t spAddr = reinterpret_cast<uintptr_t>(pServerPlayer);
			const bool spWritable = (s_ValidatedSrvPlayer.load(std::memory_order_acquire) == spAddr) ||
				(SigScanner::IsWritableMemoryRange(
					reinterpret_cast<void*>(spAddr + kSrvPlayer_UsingVMGrab),
					(kSrvPlayer_AttachedObj + sizeof(uint32_t)) - kSrvPlayer_UsingVMGrab) &&
				 (s_ValidatedSrvPlayer.store(spAddr, std::memory_order_release), true));
			if (spWritable)
			{
				*reinterpret_cast<uint8_t*>(spAddr + kSrvPlayer_UsingVMGrab) = 0u;

				if (*reinterpret_cast<const uint8_t*>(spAddr + kSrvPlayer_CarriedByLocal) != 0u)
				{
					if (grabCtrl)
					{
						typedef void(__thiscall* tRestoreNonVMGrab)(void*, bool);
						if (const auto fnRestore = OH_Fn<tRestoreNonVMGrab>(grabCtrl, 0x10u))
							fnRestore(grabCtrl, false);
					}
					*reinterpret_cast<uint8_t*>(spAddr + kSrvPlayer_CarriedByLocal) = 0u;
				}

				*reinterpret_cast<uint32_t*>(spAddr + kSrvPlayer_AttachedObj) = 0xFFFFFFFFu;
			}
		}

		void* srvEnt = fallbackSrvEnt;
		if (!srvEnt && grabCtrl && game &&
		    SigScanner::IsReadableMemoryRange(grabCtrl, kGrabOff_AttachedEnt + sizeof(uint32_t)))
		{
			const uint32_t eh = *reinterpret_cast<const uint32_t*>(
				reinterpret_cast<uintptr_t>(grabCtrl) + kGrabOff_AttachedEnt);
			if (eh != SourceEntities::kInvalidEHandle)
				srvEnt = ResolveServerEntityByEHandle(game, eh);
		}
		else if (!srvEnt && pServerPlayer && game && vr && vr->m_IsHoldingObject)
		{
			const uintptr_t heldFieldAddr = reinterpret_cast<uintptr_t>(pServerPlayer) + SourceEntities::kServerPlayerHeldObjectOffset;
			if (SigScanner::IsReadableMemoryRange(reinterpret_cast<const void*>(heldFieldAddr), sizeof(uint32_t)))
			{
				const uint32_t heldEh = *reinterpret_cast<const uint32_t*>(heldFieldAddr);
				if (heldEh != SourceEntities::kInvalidEHandle)
					srvEnt = ResolveServerEntityByEHandle(game, heldEh);
			}
			if (!srvEnt)
			{
				std::lock_guard<std::recursive_mutex> grabLock(s_SrvGrabMutex);
				if (s_SrvGrab.lastEHandle != SourceEntities::kInvalidEHandle)
					srvEnt = ResolveServerEntityByEHandle(game, s_SrvGrab.lastEHandle);
			}
		}

		if (srvEnt && SigScanner::IsWritableMemoryRange(srvEnt, std::max(kSrvEnt_EFlags, kSrvEnt_Effects) + sizeof(uint32_t)))
		{
			const uintptr_t entAddr = reinterpret_cast<uintptr_t>(srvEnt);
			const uint32_t eFlags = *reinterpret_cast<const uint32_t*>(entAddr + kSrvEnt_EFlags);
			if ((eFlags & 0x1u) == 0u) // EFL_KILLME
			{
				uint32_t& effects = *reinterpret_cast<uint32_t*>(entAddr + kSrvEnt_Effects);
				if ((effects & 0x20u) != 0u)
				{
					if (game && HasExecutableFn(game->m_BaseServer, Offsets::ServerRva::RemoveEffects))
					{
						typedef void(__thiscall* tRemoveEffects)(void*, int);
						auto fnRemoveEffects = reinterpret_cast<tRemoveEffects>(game->m_BaseServer + Offsets::ServerRva::RemoveEffects);
						fnRemoveEffects(srvEnt, 0x20);
					}
					effects &= ~0x20u;
				}
			}
		}
	}

	bool IsHandNearHeldObjectForTransfer(VR* vr, bool physicalLeftHand)
	{
		if (!vr || !vr->m_IsVREnabled || !vr->m_IsHoldingObject)
			return false;
		if (vr->m_HoldingWithLeftHand == physicalLeftHand)
			return false;
		if (IsHandBusyWithInventory(physicalLeftHand))
			return false;

		int snapIdx = -1;
		bool snapHoldLeft = false;
		float R_rel[3][3]{};
		Vector wristLocalOrig(0.0f, 0.0f, 0.0f);
		Vector obbCenter(0.0f, 0.0f, 0.0f);
		Vector obbHalf(1.5f, 1.5f, 1.5f);
		unsigned long long snapMs = 0ULL;
		const unsigned long long nowMs = GetTickCount64();
		if (!s_HeldSnapshot.Read(snapIdx, snapHoldLeft, R_rel, wristLocalOrig, snapMs, &obbCenter, &obbHalf))
			return false;
		if (nowMs >= snapMs && (nowMs - snapMs) > 300ULL)
			return false;

		LocalGripPose gpHold{}, gpOther{};
		if (!EvaluateHandGripPose(vr, snapHoldLeft, gpHold) || !EvaluateHandGripPose(vr, physicalLeftHand, gpOther))
			return false;

		float R_obj[3][3]{};
		Mul3x3(gpHold.wristR, R_rel, R_obj);
		const Vector origWorld = TransformPoint3x4(gpHold.wristToWorld, wristLocalOrig);
		const Vector centerWorld = origWorld + RotateVec3x3(R_obj, obbCenter);
		const Vector dObj = InvRotateVec3x3(R_obj, gpOther.palmSkinWorldPos - centerWorld);
		if (!VRMath::IsFiniteVec(dObj) || !VRMath::IsFiniteVec(obbHalf))
			return false;
		const float ex = std::max(0.0f, std::fabs(dObj.x) - obbHalf.x);
		const float ey = std::max(0.0f, std::fabs(dObj.y) - obbHalf.y);
		const float ez = std::max(0.0f, std::fabs(dObj.z) - obbHalf.z);
		constexpr float kTransferReach = 6.5f;
		return (ex * ex + ey * ey + ez * ez) <= (kTransferReach * kTransferReach);
	}
}

namespace VRGrab
{
	using namespace VRGrabInternal;

	void RecordHandTrackingVelocity(VR* vr)
	{
		if (!vr || !vr->m_IsVREnabled)
			return;

		const uint64_t nowMs = GetTickCount64();
		const float vrScale = vr->GetSafeVRScale();
		const float yawOffDeg = vr->m_RotationOffset.y;

		for (int handIdx = 0; handIdx < 2; ++handIdx)
		{
			const bool physicalLeft = (handIdx == 1);
			const TrackedDevicePoseData& pose = physicalLeft ? vr->m_LeftControllerPose : vr->m_RightControllerPose;
			Vector rawVel = pose.TrackedDeviceVel;
			Vector rawAngVelDeg(pose.TrackedDeviceAngVel.x, pose.TrackedDeviceAngVel.y, pose.TrackedDeviceAngVel.z);
			if (!IsFiniteVec3(rawVel) || !IsFiniteVec3(rawAngVelDeg))
				continue;

			// Rotate pure OpenVR tracking-space velocities into Source world XY orientation and scale to Source units/s.
			VectorPivotXY(rawVel, Vector(0.0f, 0.0f, 0.0f), yawOffDeg);
			VectorPivotXY(rawAngVelDeg, Vector(0.0f, 0.0f, 0.0f), yawOffDeg);

			Vector linVelWorld = rawVel * vrScale;

			const float sp = Len3(linVelWorld);
			if (sp > 1200.0f)
				linVelWorld = linVelWorld * (1200.0f / sp);

			std::lock_guard<std::mutex> lock(s_ThrowHistMutex);
			s_ThrowHist[handIdx].Push(nowMs, linVelWorld, rawAngVelDeg);
		}
	}

	void ReleaseCarriedObject(Game* game, VR* vr, void* grabCtrl, void* pServerPlayer)
	{
		if (!vr)
			return;

		std::lock_guard<std::recursive_mutex> grabLock(s_SrvGrabMutex);

		// 1. Capture the carried entity handle & check whether anything is actually held before touching state.
		uint32_t savedEh = 0xFFFFFFFFu;
		if (grabCtrl && SigScanner::IsReadableMemoryRange(grabCtrl, kGrabOff_AttachedEnt + sizeof(uint32_t)))
		{
			savedEh = *reinterpret_cast<const uint32_t*>(
				reinterpret_cast<uintptr_t>(grabCtrl) + kGrabOff_AttachedEnt);
		}
		if (savedEh == SourceEntities::kInvalidEHandle && pServerPlayer &&
			SigScanner::IsReadableMemoryRange(pServerPlayer, SourceEntities::kServerPlayerHeldObjectOffset + sizeof(uint32_t)))
		{
			savedEh = *reinterpret_cast<const uint32_t*>(
				reinterpret_cast<uintptr_t>(pServerPlayer) + SourceEntities::kServerPlayerHeldObjectOffset); // CINFRA_Player::m_hHeldObject
		}
		if (savedEh == SourceEntities::kInvalidEHandle)
			savedEh = s_SrvGrab.lastEHandle;

		const bool shouldForceDrop = pServerPlayer &&
			SigScanner::IsReadableMemoryRange(pServerPlayer, SourceEntities::kServerPlayerHeldObjectOffset + sizeof(uint32_t)) && (
			grabCtrl != nullptr ||
			*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(pServerPlayer) + SourceEntities::kServerPlayerHeldObjectOffset) != SourceEntities::kInvalidEHandle ||
			*reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(pServerPlayer) + SourceEntities::kServerPlayerHoldingFlagOffset) != 0u);

		// Early-out immediately when nothing is held so idle 66-Hz ticks never wipe drop/impulse/curl guards.
		if (!vr->m_IsHoldingObject && !shouldForceDrop && savedEh == 0xFFFFFFFFu &&
			s_SrvGrab.heldEntIndex <= 0 && !s_SrvGrab.lastGrabCtrl)
		{
			return;
		}

		const bool wasHoldingLeft = vr->m_HoldingWithLeftHand;
		const bool wasWallBlocked = s_SrvGrab.wasWallBlocked;
		const uint64_t nowMs = GetTickCount64();

		bool hasReleaseVel = false;
		Vector releaseLinVel(0.0f, 0.0f, 0.0f);
		Vector releaseAngVelLocal(0.0f, 0.0f, 0.0f);

		void* preDropEnt = (game && savedEh != 0xFFFFFFFFu)
			? ResolveServerEntityByEHandle(game, savedEh)
			: nullptr;
		if (preDropEnt)
		{
			const uint32_t eFlags = *reinterpret_cast<const uint32_t*>(
				reinterpret_cast<uintptr_t>(preDropEnt) + kSrvEnt_EFlags);
			if ((eFlags & 0x1u) == 0u)
			{
				Vector liveLin(0.0f, 0.0f, 0.0f), liveAng(0.0f, 0.0f, 0.0f);
				if (QueryServerEntityPhysicsVelocity(preDropEnt, liveLin, liveAng))
				{
					releaseLinVel = liveLin;
					releaseAngVelLocal = liveAng;
					hasReleaseVel = true;

					const float liveSpeed = Len3(liveLin);
					const Vector liveDir = NormalizeSafe(liveLin, Vector(0.0f, 0.0f, 0.0f));
					float bestSpeed = liveSpeed;
					for (int i = 0; i < s_SrvGrab.propVelCount; ++i)
					{
						const int idx = (s_SrvGrab.propVelWriteIdx - 1 - i + ServerGrabSession::kPropVelHistCap) %
							ServerGrabSession::kPropVelHistCap;
						const auto& s = s_SrvGrab.propVelHist[idx];
						if (s.tickMs == 0ULL || nowMs < s.tickMs || (nowMs - s.tickMs) > 45ULL)
							continue;
						const float sp = Len3(s.linVel);
						if (sp > bestSpeed)
						{
							const bool sameDir = (liveSpeed < 25.0f) ||
								(Dot3(NormalizeSafe(s.linVel, liveDir), liveDir) > 0.55f);
							if (sameDir)
							{
								bestSpeed = sp;
								releaseLinVel = s.linVel;
								releaseAngVelLocal = s.angVel;
							}
						}
					}
				}

				// Fallback if the prop is not wall-blocked and VPhysics lagged behind the hand's 35 ms
				// linear + angular velocity (+ player velocity) -- pure 1:1, no artificial boost.
				if (!wasWallBlocked)
				{
					Vector handLin(0.0f, 0.0f, 0.0f), handAngDeg(0.0f, 0.0f, 0.0f);
					if (ComputeRecentHandVelocity(wasHoldingLeft, handLin, handAngDeg))
					{
						Vector playerVel(0.0f, 0.0f, 0.0f);
						if (pServerPlayer && SigScanner::IsReadableMemoryRange(pServerPlayer, kSrvEnt_AbsVelocity + sizeof(Vector)))
						{
							const Vector rawPV = *reinterpret_cast<const Vector*>(
								reinterpret_cast<uintptr_t>(pServerPlayer) + kSrvEnt_AbsVelocity);
							if (IsFiniteVec3(rawPV) && Len3(rawPV) < 800.0f)
								playerVel = rawPV;
						}
						matrix3x4_t coord{};
						const bool hasFreshCoord = ReadFreshServerCoordFrame(game, preDropEnt, coord);
						float R_obj[3][3]{
							{ 1.0f, 0.0f, 0.0f },
							{ 0.0f, 1.0f, 0.0f },
							{ 0.0f, 0.0f, 1.0f }
						};
						if (hasFreshCoord)
						{
							for (int r = 0; r < 3; ++r)
							{
								for (int c = 0; c < 3; ++c)
									R_obj[r][c] = coord[r][c];
							}
						}
						const Vector handTotalVel = handLin + playerVel;
						const float handTotalSpeed = Len3(handTotalVel);
						const float propSpeed = hasReleaseVel ? Len3(releaseLinVel) : 0.0f;
						if (!hasReleaseVel || propSpeed < handTotalSpeed * 0.70f)
						{
							releaseLinVel = handTotalVel;
							releaseAngVelLocal = InvRotateVec3x3(R_obj, handAngDeg);
							hasReleaseVel = true;
						}
					}
				}
			}
		}

		// 2. Let Source cleanly detach the shadow controller and restore mass/gravity/collision flags.
		if (shouldForceDrop)
		{
			typedef void(__thiscall* tForceDrop)(void*, void*);
			if (const auto fnForceDrop = OH_Fn<tForceDrop>(pServerPlayer, SourceEntities::kServerPlayerForceDropVtblOffset))
				fnForceDrop(pServerPlayer, nullptr);
		}

		// 3. Immediately restore the prop's exact pre-drop velocity onto the detached IPhysicsObject(s).
		int droppedEntIdx = -1;
		if (game && savedEh != 0xFFFFFFFFu)
		{
			void* srvEnt = ResolveServerEntityByEHandle(game, savedEh);
			if (srvEnt)
			{
				const uint32_t eFlags = *reinterpret_cast<const uint32_t*>(
					reinterpret_cast<uintptr_t>(srvEnt) + kSrvEnt_EFlags);
				if ((eFlags & 0x1u) == 0u) // not EFL_KILLME
				{
					droppedEntIdx = ResolveServerEntityIndex(game, srvEnt, savedEh);
					if (hasReleaseVel)
						RestoreReleaseVelocityOnEntity(game, srvEnt, releaseLinVel, releaseAngVelLocal);
				}
			}
		}

		s_LastDroppedEntIdx.store(droppedEntIdx, std::memory_order_relaxed);
		OnObjectDropped(vr);
	}

	bool HasActiveServerGrabState() noexcept
	{
		std::lock_guard<std::recursive_mutex> grabLock(s_SrvGrabMutex);
		return (s_SrvGrab.heldEntIndex > 0) ||
		       (s_SrvGrab.lastGrabCtrl != nullptr) ||
		       (s_SrvGrab.lastEHandle != SourceEntities::kInvalidEHandle);
	}
}
