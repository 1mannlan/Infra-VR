#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "vr_grab.h"
#include "vr_inventory.h"
#include "../hands/vr_hands.h"
#include "../core/seqlock.h"
#include "../core/vr_math.h"
#include "../engine/offsets.h"
#include "../engine/sigscanner.h"
#include "../engine/source_entities.h"
#include "../sdk/sdk.h"
#include "../sdk/trace.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>

class ICollideable;

namespace VRGrabInternal
{
	inline constexpr float kRad2Deg = VRMath::kRadToDeg;

	// Verified binary field offsets on server CGrabController (server.dll+0x3A6B00..0x3AB320):
	inline constexpr uintptr_t kGrabOff_TargetPos     = 0x0004;
	inline constexpr uintptr_t kGrabOff_TargetAng     = 0x0010;
	inline constexpr uintptr_t kGrabOff_MaxAngular    = 0x001C;
	inline constexpr uintptr_t kGrabOff_MaxDampAng    = 0x0020;
	inline constexpr uintptr_t kGrabOff_ErrorTime     = 0x2038; // when <= 0, ComputeError immediately returns 0.0f
	inline constexpr uintptr_t kGrabOff_Error         = 0x203C;
	inline constexpr uintptr_t kGrabOff_AngleAlign    = 0x2040;
	inline constexpr uintptr_t kGrabOff_AttachedEnt   = 0x2054;
	inline constexpr uintptr_t kGrabOff_ObjSpacePos   = 0x2078;
	inline constexpr uintptr_t kGrabOff_PlayerHandle  = 0x2094;

	// Verified binary field offsets on server CINFRA_Player / CBasePlayer:
	inline constexpr uintptr_t kSrvPlayer_Buttons        = 0x0B50;
	inline constexpr uintptr_t kSrvPlayer_UsingVMGrab    = 0x139D;
	inline constexpr uintptr_t kSrvPlayer_CarriedByLocal = 0x139E; // when != 0, SetTargetPosition early-outs
	inline constexpr uintptr_t kSrvPlayer_AttachedObj    = 0x13AC;
	inline constexpr uintptr_t kSrvPlayer_CarryOffAng    = 0x13C8;

	// Verified binary field offsets on server CBaseEntity:
	inline constexpr uintptr_t kSrvEnt_Effects        = 0x00A8;
	inline constexpr uintptr_t kSrvEnt_EFlags         = 0x00C8;   // uint32 m_iEFlags (EFL_KILLME = 0x1, EFL_DIRTY_ABSTRANSFORM = 0x800)
	inline constexpr uintptr_t kSrvEnt_CollisionRad   = 0x010C;
	inline constexpr uintptr_t kSrvEnt_PhysicsObject  = 0x014C;
	inline constexpr uintptr_t kSrvEnt_AbsVelocity    = 0x016C;
	inline constexpr uintptr_t kSrvEnt_CoordFrame     = 0x0184;
	inline constexpr uintptr_t kSrvEnt_VPhysObjListVt = 0x0284;   // CBaseEntity::VPhysicsGetObjectList
	inline constexpr uintptr_t kPhysObj_SetVelInstVt  = 0x00C8;   // IPhysicsObject::SetVelocityInstantaneous

	// Verified client.dll field offsets on C_INFRA_Player:
	inline constexpr uintptr_t kCliPlayer_UsingVMGrab    = 0x215D;
	inline constexpr uintptr_t kCliPlayer_CarriedByLocal = 0x215E;
	inline constexpr uintptr_t kCliPlayer_AttachedObj    = 0x2160;
	inline constexpr uintptr_t kCliPlayer_HeldObj        = 0x2514;

	using VRMath::ClampF;
	using VRMath::SmoothStep01;
	using VRMath::Dot3;
	using VRMath::LenSq3;
	using VRMath::Len3;
	using VRMath::NormalizeSafe;
	using VRMath::Cross3;

	inline float WrapDeg180(float a)
	{
		return VRMath::WrapAngle180(a);
	}

	inline bool IsFiniteVec3(const Vector& v)
	{
		return VRMath::IsFiniteVec(v);
	}

	int GetMaxEntitiesLimit(const Game* game);

	inline bool HasModuleRange(uintptr_t base, uintptr_t rva, size_t bytes = 4u)
	{
		return SigScanner::IsWithinModuleRange(base, rva, bytes);
	}

	inline bool HasExecutableFn(uintptr_t base, uintptr_t rva)
	{
		if (!HasModuleRange(base, rva, 16u))
			return false;
		const void* fnPtr = reinterpret_cast<const void*>(base + rva);
		if (!SigScanner::IsExecutableCodePtr(fnPtr, 16u) ||
		    !SigScanner::IsReadableMemoryRange(fnPtr, 1u))
		{
			return false;
		}
		const uint8_t b0 = *reinterpret_cast<const uint8_t*>(fnPtr);
		return b0 != 0x00u && b0 != 0xCCu;
	}

	bool ValidateServerEntInfoArray(uintptr_t entArrayBase, int maxEnts);
	bool TryGetServerEntArrayBase(const Game* game, uintptr_t& outBase);
	bool TryReadServerEntInfoFromArray(
		uintptr_t entArrayBase,
		int maxEnts,
		int idx,
		void*& outEnt,
		uint32_t* outSerial = nullptr,
		bool arrayPreValidated = false,
		size_t minEntBytes = kSrvEnt_EFlags + sizeof(uint32_t));
	bool TryReadServerEntInfo(const Game* game, int idx, void*& outEnt, uint32_t* outSerial = nullptr);

	inline void Mul3x3(const float A[3][3], const float B[3][3], float out[3][3])
	{
		for (int i = 0; i < 3; ++i)
		{
			for (int j = 0; j < 3; ++j)
			{
				out[i][j] = A[i][0] * B[0][j] + A[i][1] * B[1][j] + A[i][2] * B[2][j];
			}
		}
	}

	inline void MulTransposeA3x3(const float A[3][3], const float B[3][3], float out[3][3])
	{
		for (int i = 0; i < 3; ++i)
		{
			for (int j = 0; j < 3; ++j)
			{
				out[i][j] = A[0][i] * B[0][j] + A[1][i] * B[1][j] + A[2][i] * B[2][j];
			}
		}
	}

	inline Vector RotateVec3x3(const float R[3][3], const Vector& v)
	{
		return Vector(
			R[0][0] * v.x + R[0][1] * v.y + R[0][2] * v.z,
			R[1][0] * v.x + R[1][1] * v.y + R[1][2] * v.z,
			R[2][0] * v.x + R[2][1] * v.y + R[2][2] * v.z);
	}

	inline Vector InvRotateVec3x3(const float R[3][3], const Vector& v)
	{
		return Vector(
			R[0][0] * v.x + R[1][0] * v.y + R[2][0] * v.z,
			R[0][1] * v.x + R[1][1] * v.y + R[2][1] * v.z,
			R[0][2] * v.x + R[1][2] * v.y + R[2][2] * v.z);
	}

	inline void BuildRotFromAngles(const QAngle& ang, float R[3][3])
	{
		Vector fwd, right, up;
		QAngle::AngleVectors(ang, &fwd, &right, &up);
		const Vector left(-right.x, -right.y, -right.z);
		R[0][0] = fwd.x;  R[0][1] = left.x; R[0][2] = up.x;
		R[1][0] = fwd.y;  R[1][1] = left.y; R[1][2] = up.y;
		R[2][0] = fwd.z;  R[2][1] = left.z; R[2][2] = up.z;
	}

	inline QAngle AnglesFromRot3x3(const float R[3][3])
	{
		const float xyDist = std::sqrt(R[0][0] * R[0][0] + R[1][0] * R[1][0]);
		QAngle out;
		if (xyDist > 0.001f)
		{
			out.x = std::atan2(-R[2][0], xyDist) * kRad2Deg;
			out.y = std::atan2(R[1][0], R[0][0]) * kRad2Deg;
			out.z = std::atan2(R[2][1], R[2][2]) * kRad2Deg;
		}
		else
		{
			out.x = std::atan2(-R[2][0], xyDist) * kRad2Deg;
			out.y = std::atan2(-R[0][1], R[1][1]) * kRad2Deg;
			out.z = 0.0f;
		}
		return out;
	}

	inline Vector TransformPoint3x4(const matrix3x4_t& m, const Vector& p)
	{
		return VRMath::TransformPoint(m, p);
	}

	inline Vector InvTransformPointOrtho3x4(const matrix3x4_t& m, const Vector& p)
	{
		const float dx = p.x - m[0][3];
		const float dy = p.y - m[1][3];
		const float dz = p.z - m[2][3];
		return Vector(
			m[0][0] * dx + m[1][0] * dy + m[2][0] * dz,
			m[0][1] * dx + m[1][1] * dy + m[2][1] * dz,
			m[0][2] * dx + m[1][2] * dy + m[2][2] * dz);
	}

	struct LocalGripPose
	{
		Vector gripWorldPos{ 0.0f, 0.0f, 0.0f };
		Vector palmSkinWorldPos{ 0.0f, 0.0f, 0.0f };
		Vector pinchWorldPos{ 0.0f, 0.0f, 0.0f };
		Vector wristWorldPos{ 0.0f, 0.0f, 0.0f };
		Vector palmOutwardNormal{ 0.0f, 0.0f, 1.0f };
		Vector fingerDistalDir{ 1.0f, 0.0f, 0.0f };
		Vector thumbRadialDir{ 0.0f, 1.0f, 0.0f };
		Vector palmSkinLocal{ 0.0f, 0.0f, 0.0f };
		float wristR[3][3]{
			{ 1.0f, 0.0f, 0.0f },
			{ 0.0f, 1.0f, 0.0f },
			{ 0.0f, 0.0f, 1.0f }
		};
		matrix3x4_t wristToWorld{};
		bool isLeftHandMesh = false;
		bool usePhoneOpenTable = false;
	};

	struct HandCurlGripState
	{
		std::atomic<bool> curlArmed{ false };
		std::atomic<bool> curlLatched{ false };
		std::atomic<bool> curlSustained{ false };
		std::atomic<bool> curlGraspUnopened{ false };
		std::atomic<unsigned long long> latchStartMs{ 0 };
		std::atomic<unsigned long long> curlGraspStartMs{ 0 };
		std::atomic<bool> hasCloseTarget{ false };
		std::atomic<unsigned long long> closeTargetMs{ 0 };

		bool hasEvalCache = false;
		unsigned long long lastEvalTickMs = 0ULL;
		bool lastCachedResult = false;
		bool lastDigitalGrip = false;
		bool lastHoldingOnThisHand = false;
		bool lastHandFreeForCurl = false;
		bool lastUseCtrlActive = false;
		bool lastIsHoldingObject = false;
		int lastSkelState = -1;
		bool lastHasCloseTarget = false;
		float lastCurls[3]{ 0.0f, 0.0f, 0.0f };

		void Reset()
		{
			curlArmed.store(false, std::memory_order_relaxed);
			curlLatched.store(false, std::memory_order_relaxed);
			curlSustained.store(false, std::memory_order_relaxed);
			curlGraspUnopened.store(false, std::memory_order_relaxed);
			latchStartMs.store(0ULL, std::memory_order_relaxed);
			curlGraspStartMs.store(0ULL, std::memory_order_relaxed);
			hasCloseTarget.store(false, std::memory_order_relaxed);
			closeTargetMs.store(0ULL, std::memory_order_relaxed);
			hasEvalCache = false;
			lastEvalTickMs = 0ULL;
			lastCachedResult = false;
		}
	};

	inline HandCurlGripState s_HandGrip[2];
	inline std::mutex s_HandGripMutex;
	inline std::atomic<bool> s_ServerUseCtrlActive{ false };
	inline std::atomic<bool> s_ActiveUseHoldHand[2]{ false, false };
	inline std::atomic<bool> s_LastSentInUse{ false };
	inline std::atomic<unsigned long long> s_LastPropDropMs{ 0ULL };
	inline std::atomic<int> s_LastDroppedEntIdx{ -1 };

	struct HandThrowSample
	{
		uint64_t tickMs = 0ULL;
		Vector linVelWorld{ 0.0f, 0.0f, 0.0f };
		Vector angVelWorldDeg{ 0.0f, 0.0f, 0.0f };
	};

	struct HandThrowHistory
	{
		static constexpr int kCapacity = 24;
		HandThrowSample samples[kCapacity]{};
		int writeIdx = 0;
		int count = 0;

		void Push(uint64_t nowMs, const Vector& linVel, const Vector& angVelDeg)
		{
			samples[writeIdx] = HandThrowSample{ nowMs, linVel, angVelDeg };
			writeIdx = (writeIdx + 1) % kCapacity;
			if (count < kCapacity)
				++count;
		}

		void Clear()
		{
			writeIdx = 0;
			count = 0;
		}
	};

	inline HandThrowHistory s_ThrowHist[2];
	inline std::mutex s_ThrowHistMutex;

	struct CreateMoveUseButtonState
	{
		bool prevDig[2]{ false, false };
		bool prevCurl[2]{ false, false };
		bool prevEffGrip[2]{ false, false };
		bool handCycleActive[2]{ false, false };
		bool hadHoldInCycle[2]{ false, false };
		bool bounceBlocked[2]{ false, false };
		bool staggeredSqueezeSuppressed[2]{ false, false };
		bool blockUntilGripRelease[2]{ false, false };
		unsigned long long lastImpulseReleaseMs[2]{ 0ULL, 0ULL };
		bool prevInUseSent = false;
		bool prevTriggerUse = false;
		bool reassertNextCmd = false;

		void Reset()
		{
			prevDig[0] = prevDig[1] = false;
			prevCurl[0] = prevCurl[1] = false;
			prevEffGrip[0] = prevEffGrip[1] = false;
			handCycleActive[0] = handCycleActive[1] = false;
			hadHoldInCycle[0] = hadHoldInCycle[1] = false;
			bounceBlocked[0] = bounceBlocked[1] = false;
			staggeredSqueezeSuppressed[0] = staggeredSqueezeSuppressed[1] = false;
			blockUntilGripRelease[0] = blockUntilGripRelease[1] = false;
			lastImpulseReleaseMs[0] = lastImpulseReleaseMs[1] = 0ULL;
			prevInUseSent = false;
			prevTriggerUse = false;
			reassertNextCmd = false;
		}
	};

	inline CreateMoveUseButtonState s_CreateMoveUse;
	inline std::mutex s_CreateMoveUseMutex;

	struct LastServerImpulseUse
	{
		uint32_t entIdx = 0;
		uint32_t serial = 0;
		uint64_t tickMs = 0;
	};
	inline LastServerImpulseUse s_LastServerImpulseUse{};
	inline std::mutex s_LastServerImpulseUseMutex;

	inline void WriteLastServerImpulseUse(uint32_t entIdx, uint32_t serial, uint64_t tickMs)
	{
		std::lock_guard<std::mutex> lock(s_LastServerImpulseUseMutex);
		s_LastServerImpulseUse = LastServerImpulseUse{ entIdx, serial, tickMs };
	}

	inline void ResetLastServerImpulseUse()
	{
		std::lock_guard<std::mutex> lock(s_LastServerImpulseUseMutex);
		s_LastServerImpulseUse = LastServerImpulseUse{};
	}

	struct HeldAttachmentData
	{
		int entIndex = -1;
		bool holdingLeftHand = false;
		float R_rel[3][3]{
			{ 1.0f, 0.0f, 0.0f },
			{ 0.0f, 1.0f, 0.0f },
			{ 0.0f, 0.0f, 1.0f }
		};
		Vector wristLocalOrigin{ 3.88f, 0.90f, 0.22f };
		Vector localOBBCenter{ 0.0f, 0.0f, 0.0f };
		Vector obbHalfExtents{ 1.5f, 1.5f, 1.5f };
		unsigned long long tickMs = 0ULL;
	};

	struct HeldAttachmentSnapshot
	{
		MutexSlot<HeldAttachmentData> slot;

		void Publish(
			int idx,
			bool leftHand,
			const float rel[3][3],
			const Vector& localOrig,
			const Vector& obbCenter,
			const Vector& obbHalf,
			unsigned long long nowMs)
		{
			HeldAttachmentData data{};
			data.entIndex = idx;
			data.holdingLeftHand = leftHand;
			std::memcpy(data.R_rel, rel, sizeof(data.R_rel));
			data.wristLocalOrigin = localOrig;
			data.localOBBCenter = obbCenter;
			data.obbHalfExtents = obbHalf;
			data.tickMs = nowMs;
			slot.Write(data);
		}

		void Clear()
		{
			slot.Clear();
		}

		bool Read(
			int& outIdx,
			bool& outLeft,
			float outRel[3][3],
			Vector& outLocalOrig,
			unsigned long long& outTickMs,
			Vector* outOBBCenter = nullptr,
			Vector* outOBBHalf = nullptr) const
		{
			HeldAttachmentData data{};
			if (!slot.Read(data) || data.entIndex <= 0 || data.tickMs == 0ULL)
				return false;
			outIdx = data.entIndex;
			outLeft = data.holdingLeftHand;
			std::memcpy(outRel, data.R_rel, sizeof(data.R_rel));
			outLocalOrig = data.wristLocalOrigin;
			if (outOBBCenter)
				*outOBBCenter = data.localOBBCenter;
			if (outOBBHalf)
				*outOBBHalf = data.obbHalfExtents;
			outTickMs = data.tickMs;
			return true;
		}
	};

	inline HeldAttachmentSnapshot s_HeldSnapshot;

	struct ServerGrabSession
	{
		void* lastGrabCtrl = nullptr;
		uint32_t lastEHandle = 0xFFFFFFFFu;
		int heldEntIndex = -1;
		bool setTargetCalledInUpdate = false;
		bool hasLocalCenter = false;
		bool hasServerOBB = false;
		bool hasCalibratedSeating = false;
		bool isLargeObject = false;
		float objRadius = 0.0f;
		float initialObjRot[3][3]{
			{ 1.0f, 0.0f, 0.0f },
			{ 0.0f, 1.0f, 0.0f },
			{ 0.0f, 0.0f, 1.0f }
		};
		float R_rel[3][3]{
			{ 1.0f, 0.0f, 0.0f },
			{ 0.0f, 1.0f, 0.0f },
			{ 0.0f, 0.0f, 1.0f }
		};
		Vector initialEngineTargetPos{ 0.0f, 0.0f, 0.0f };
		LocalGripPose initialGripPose{};
		Vector localOBBCenter{ 0.0f, 0.0f, 0.0f };
		Vector obbHalfExtents{ 1.5f, 1.5f, 1.5f };
		Vector initialWristLocalCenter{ 3.88f, 0.90f, 0.22f };
		Vector targetWristLocalCenter{ 3.88f, 0.90f, 0.22f };
		uint64_t seatDurationMs = 0;
		bool hasSettledInHand = false;
		uint64_t attachTickMs = 0;
		bool wasWallBlocked = false;
		uint64_t lastHapticTickMs = 0;
		Vector lastTargetPos{ 0.0f, 0.0f, 0.0f };
		uint64_t lastTargetTickMs = 0;
		float lastTargetSpeed = 0.0f;
		bool hasLastTarget = false;
		float stablePickupYaw = 0.0f;
		bool yawInitialized = false;
		Vector prevHorizontalDir{ 1.0f, 0.0f, 0.0f };
		QAngle cachedPickupEyeAngles{ 0.0f, 0.0f, 0.0f };

		struct PropVelSample
		{
			uint64_t tickMs = 0ULL;
			Vector linVel{ 0.0f, 0.0f, 0.0f };
			Vector angVel{ 0.0f, 0.0f, 0.0f };
		};
		static constexpr int kPropVelHistCap = 4;
		PropVelSample propVelHist[kPropVelHistCap]{};
		int propVelWriteIdx = 0;
		int propVelCount = 0;

		void PushPropVel(uint64_t nowMs, const Vector& lin, const Vector& ang)
		{
			propVelHist[propVelWriteIdx] = PropVelSample{ nowMs, lin, ang };
			propVelWriteIdx = (propVelWriteIdx + 1) % kPropVelHistCap;
			if (propVelCount < kPropVelHistCap)
				++propVelCount;
		}

		void ClearPropVel()
		{
			propVelWriteIdx = 0;
			propVelCount = 0;
		}
	};

	inline ServerGrabSession s_SrvGrab;
	inline std::recursive_mutex s_SrvGrabMutex;

	inline unsigned short ClampHapticDurationUs(unsigned short durationUs)
	{
		return (durationUs < 750u) ? 750u : ((durationUs > 950u) ? 950u : durationUs);
	}

	float GetControllerSpeedMps(const VR* vr, bool physicalLeftHand);
	float UnitsPerSecToMps(const VR* vr, float speedUnitsPerSec);

	inline bool IsHandBusyWithInventory(bool physicalLeftHand)
	{
		return VRInventory::IsHandHoldingBattery(physicalLeftHand) ||
		       VRInventory::IsHandInInventoryZone(physicalLeftHand);
	}

	// grab_input.cpp helpers
	bool EvaluateHandGripPoseAtEye(VR* vr, bool physicalLeftHand, const Vector& eyeOrigin, LocalGripPose& out);
	bool EvaluateHandGripPose(VR* vr, bool physicalLeftHand, LocalGripPose& out);
	void TriggerControllerHaptic(VR* vr, bool physicalLeftHand, unsigned short durationUs, float amplitude, uint64_t cooldownMs, uint64_t& inOutLastTickMs);

	// grab_carry.cpp / grab_carry_physics.cpp helpers
	bool  ReadFreshServerCoordFrame(const Game* game, void* srvEnt, matrix3x4_t& outCoord);
	void* ResolveServerEntityByEHandle(Game* game, uint32_t eh);
	bool  IsHandNearHeldObjectForTransfer(VR* vr, bool physicalLeftHand);
	void  NeutralizeVMGrabAndClientClone(
		Game* game,
		VR* vr,
		void* grabCtrl,
		void* pServerPlayer,
		void* fallbackSrvEnt = nullptr);
	bool  IsLiveServerEntityInList(Game* game, const void* candidate, int* outIdx = nullptr);
	int   ResolveServerEntityIndex(Game* game, void* serverEnt, uint32_t eh);
	void  WakeServerEntityPhysics(void* serverEnt);
	float ComputeEffectivePalmHalfThickness(
		const float R_obj[3][3],
		const Vector& obbHalfExtents,
		const matrix3x4_t& wristToWorld);
	bool  QueryServerEntityPhysicsVelocity(void* srvEnt, Vector& outLinVel, Vector& outAngVel);
	void  RestoreReleaseVelocityOnEntity(
		Game* game,
		void* srvEnt,
		const Vector& releaseLinVelWorld,
		const Vector& releaseAngVelLocalDeg);
	bool  TransferCarryToHand(Game* game, VR* vr, bool newHoldLeft);

	// grab_finger_collision.cpp helpers
	void ResetClientCurlSlot(int slotIdx, bool physicalLeftHand);
	bool QueryServerCollideableBounds(
		const void* srvEnt,
		Vector& outMins,
		Vector& outMaxs,
		ICollideable** outCollideable = nullptr);
	bool ClipSweptSphereToCollideable(
		IEngineTrace* engineTrace,
		ICollideable* collideable,
		const Vector& startWorld,
		const Vector& endWorld,
		float radius,
		float& outFraction,
		bool& outStartSolid);

	// grab_open_hand_geom.cpp helpers & shared open-hand state
	inline constexpr uintptr_t kSrvEnt_Classname         = 0x0060;
	inline constexpr uintptr_t kSrvEnt_MoveType          = 0x00DA;
	inline constexpr uint8_t   kMoveTypeVPhysics         = 6;
	inline constexpr uintptr_t kEntObjectCapsVtblOffset  = 0x9C;
	inline constexpr uintptr_t kEntUseVtblOffset         = 0x194;
	inline constexpr int       kUseOff                   = 0;
	inline constexpr int       kUseOn                    = 1;
	inline constexpr int       kUseToggle                = 3;
	inline constexpr int       kFcapImpulseUse           = 0x01;
	inline constexpr int       kFcapOnOffUse             = 0x04;
	inline constexpr uintptr_t kEnvIsInSimulation        = 0x13C;
	inline constexpr uintptr_t kSrvEnt_SolidFlags        = 0x0108;
	inline constexpr uintptr_t kSrvEnt_SolidType         = 0x010A;

	struct DoorCooldownSlot
	{
		uint32_t entIdx = 0;
		uint32_t serial = 0;
		uint64_t nextMs = 0;
		uint64_t lastOpenHandPushMs = 0;
		bool     latchedByHand[2]{ false, false };
		uint64_t clearStartMs[2]{ 0ULL, 0ULL };
	};

	struct ButtonTouchSlot
	{
		uint32_t entIdx = 0;
		uint32_t serial = 0;
		uint64_t cooldownUntilMs = 0ULL;
		uint64_t lastTouchClickMs = 0ULL;
		bool     latchedByHand[2]{ false, false };
		uint64_t clearStartMs[2]{ 0ULL, 0ULL };
		bool     momentaryOn[2]{ false, false };
		Vector   pressOutwardNormal[2]{ { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f } };
		float    minRawProj[2]{ 0.0f, 0.0f };
		bool     hasPressAxis[2]{ false, false };
	};

	struct OpenHandSide
	{
		bool        valid = false;
		Vector      prevPalm{ 0.0f, 0.0f, 0.0f };
		matrix3x4_t prevWrist{};
		bool        tipValid = false;
		Vector      prevIndexTip{ 0.0f, 0.0f, 0.0f };
		Vector      prevRawIndexTip{ 0.0f, 0.0f, 0.0f };
		uint64_t    prevTickMs = 0;
		uint64_t    lastHapticMs = 0;
		uint64_t    lastButtonClickMs = 0ULL;
		bool        repressArmed = false;
		uint32_t    repressEntIdx = 0u;
		uint32_t    repressEntSerial = 0u;
		Vector      repressOutwardNormal{ 0.0f, 0.0f, 0.0f };
		Vector      repressAnchor{ 0.0f, 0.0f, 0.0f };
		float       repressPeakProj = 0.0f;
		float       repressSurfaceProj = 0.0f;
	};

	struct OpenHandState
	{
		bool          keyValid = false;
		bool          traceQueried = false;
		IEngineTrace* srvTrace = nullptr;
		void*         physEnv = nullptr;
		void*         worldEnt = nullptr;
		uint32_t      worldSerial = 0;
		void*         player = nullptr;
		OpenHandSide  sides[2]; // [0] physical right, [1] physical left
	};

	extern DoorCooldownSlot     s_DoorCooldowns[16];
	extern ButtonTouchSlot      s_ButtonTouchSlots[16];
	extern uint64_t             s_ButtonTouchSuppressUntilMs;
	extern OpenHandState        s_OpenHand;
	extern std::recursive_mutex s_OpenHandMutex;

	template <typename T>
	inline T OH_Fn(const void* obj, uintptr_t offset)
	{
		return SigScanner::ResolveVtableFnByOffset<T>(obj, static_cast<size_t>(offset));
	}

	inline Vector OH_ClampToBox(const Vector& p, const Vector& mins, const Vector& maxs)
	{
		const float minX = (std::isfinite(mins.x) && std::isfinite(maxs.x)) ? std::min(mins.x, maxs.x) : 0.0f;
		const float maxX = (std::isfinite(mins.x) && std::isfinite(maxs.x)) ? std::max(mins.x, maxs.x) : 0.0f;
		const float minY = (std::isfinite(mins.y) && std::isfinite(maxs.y)) ? std::min(mins.y, maxs.y) : 0.0f;
		const float maxY = (std::isfinite(mins.y) && std::isfinite(maxs.y)) ? std::max(mins.y, maxs.y) : 0.0f;
		const float minZ = (std::isfinite(mins.z) && std::isfinite(maxs.z)) ? std::min(mins.z, maxs.z) : 0.0f;
		const float maxZ = (std::isfinite(mins.z) && std::isfinite(maxs.z)) ? std::max(mins.z, maxs.z) : 0.0f;
		return Vector(
			VRMath::ClampFinite(p.x, minX, maxX, 0.5f * (minX + maxX)),
			VRMath::ClampFinite(p.y, minY, maxY, 0.5f * (minY + maxY)),
			VRMath::ClampFinite(p.z, minZ, maxZ, 0.5f * (minZ + maxZ)));
	}

	inline float ComputePointToEntityOBBDist(
		const Vector& worldPt,
		const matrix3x4_t& coord,
		const Vector& mins,
		const Vector& maxs)
	{
		if (!VRMath::IsFiniteVec(worldPt) || !VRMath::IsFiniteVec(mins) || !VRMath::IsFiniteVec(maxs))
			return 1e30f;
		const Vector localPt = InvTransformPointOrtho3x4(coord, worldPt);
		if (!VRMath::IsFiniteVec(localPt))
			return 1e30f;
		const Vector clamped = OH_ClampToBox(localPt, mins, maxs);
		const float dist = Len3(localPt - clamped);
		return std::isfinite(dist) ? dist : 1e30f;
	}

	void              UpdateCachedServerModuleBounds(uintptr_t serverBase);
	bool              IsRvaInCachedServerImage(uintptr_t serverBase, uintptr_t rva, size_t len) noexcept;
	bool              IsPtrInCachedServerReadable(const void* ptr, size_t len) noexcept;
	bool              IsPtrInCachedServerCode(const void* ptr, size_t len) noexcept;
	bool              QueryPrevalidatedServerCollideableBounds(
		const void* srvEnt,
		size_t validatedEntBytes,
		Vector& outMins,
		Vector& outMaxs,
		ICollideable** outCollideable = nullptr);
	void              ClearDoorAndImpulseCooldowns();
	bool              OH_IntersectOrientedBoxes(
		const matrix3x4_t& xformA, const Vector& minsA, const Vector& maxsA,
		const matrix3x4_t& xformB, const Vector& minsB, const Vector& maxsB);
	bool              OH_IsValidClassnamePtr(const char* cls);
	bool              OH_IsDoorClassName(const char* cls);
	bool              OH_IsTouchButtonClassName(const char* cls);
	bool              OH_IsDoorClass(const void* ent);
	DoorCooldownSlot* FindDoorCooldownSlot(uint32_t entIdx, uint32_t serial);
	DoorCooldownSlot* FindOrAllocateDoorCooldownSlot(uint32_t entIdx, uint32_t serial);
	bool              OH_IsTouchButtonClass(const void* ent);
	ButtonTouchSlot*  FindButtonTouchSlot(uint32_t entIdx, uint32_t serial);
	ButtonTouchSlot*  FindOrAllocateButtonTouchSlot(uint32_t entIdx, uint32_t serial);
	void              StampDoorGripUseCooldown(uint32_t entIdx, uint32_t serial, uint64_t nowMs, uint64_t cooldownMs);
	Vector            OH_ComputeContactAndInwardNormal(
		const matrix3x4_t& wristToWorld, const Vector& boxMins, const Vector& boxMaxs,
		const matrix3x4_t& entCoord, const Vector& entMins, const Vector& entMaxs,
		const Vector& palmVel, Vector& outClosestWorld);
	Vector            OH_ComputeDoorInwardNormal(
		const matrix3x4_t& wristToWorld, const matrix3x4_t& entCoord,
		const Vector& entMins, const Vector& entMaxs, const Vector& fallbackDir);
	Vector            OH_ComputeButtonOutwardNormal(
		const Vector& visTip, const Vector& rawTip, const Vector& wristPos,
		const matrix3x4_t& entCoord, const Vector& entMins, const Vector& entMaxs);
	void              ResetOpenHandStateOnly();
}
