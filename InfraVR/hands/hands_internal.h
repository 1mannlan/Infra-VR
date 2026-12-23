#pragma once

#include "vr_hands.h"
#include "../core/seqlock.h"
#include "../core/vr_math.h"
#include "../sdk/sdk.h"
#include "../sdk/trace.h"

#include <atomic>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>

class Game;
class VR;
class IEngineTrace;

namespace VRHandsInternal
{
	inline constexpr float kPi = VRMath::kPi;
	inline constexpr float kDeg2Rad = VRMath::kDegToRad;
	inline constexpr float kRad2Deg = VRMath::kRadToDeg;

	// Visual hand collision & coupling constants calibrated to exact player_hands VVD skin geometry.
	inline constexpr float kPalmCoreRadius       = 0.44f;   // ~10.2 mm compact anti-tunneling core strictly inside mid-palm
	inline constexpr float kHeldSafetyWallRadius = 0.72f;   // Conservative static-world mid-palm safety hull while holding props
	inline constexpr float kShoulderHullRadius   = 1.0f;    // HMD -> shoulder safety hull
	inline constexpr float kTargetSkinClearance  = 0.018f;  // ~0.42 mm target clearance (+0.72 mm engine DIST_EPSILON => ~1.1 mm)
	inline constexpr float kMaxTetherDist        = 18.0f;   // ~41.7 cm max visual stretch from live controller

	// Distal phalanx fingertip local +X extents (measured from player_hands VVD mesh)
	inline constexpr float kLeftTipExtent[5]  = { 0.995f, 1.035f, 1.037f, 0.882f, 0.875f };
	inline constexpr float kRightTipExtent[5] = { 1.057f, 1.065f, 1.549f, 0.938f, 0.857f };

	// Graduated phalanx capsule radii (decreasing by >= 0.04u distally so child joint pivots stay clear of startsolid)
	inline constexpr float kThumbPhalanxRadii[3] = { 0.34f, 0.29f, 0.24f };
	inline constexpr float kFingerPhalanxRadii[4][3] = {
		{ 0.32f, 0.27f, 0.22f }, // Index
		{ 0.32f, 0.27f, 0.22f }, // Middle
		{ 0.30f, 0.25f, 0.20f }, // Ring
		{ 0.28f, 0.23f, 0.19f }  // Pinky
	};
	inline constexpr float kSplayWeights[4]     = { -1.0f, -0.35f, 0.35f, 1.0f };
	inline constexpr float kSurfaceSpreadDeg[4] = { 10.5f, 3.0f, 3.5f, 11.5f };

	inline constexpr float kHeldBlendMinPos       = 0.9f;   // Free-air 1-tick lag allowance (~2.1 cm)
	inline constexpr float kHeldBlendFullPos      = 3.2f;   // Full prop coupling deflection (~7.4 cm)
	inline constexpr float kHeldBlendMinRotDeg    = 5.0f;
	inline constexpr float kHeldBlendFullRotDeg   = 16.0f;
	inline constexpr float kHeldFreeAirMinRotDeg  = 18.0f;  // Unblocked free-air rotational lag deadzone during fast 0->140 deg tilts
	inline constexpr float kHeldFreeAirFullRotDeg = 35.0f;
	inline constexpr unsigned int kMaskOpenHandSolid =
		CONTENTS_SOLID | CONTENTS_MOVEABLE | CONTENTS_WINDOW | CONTENTS_GRATE;
	inline constexpr unsigned int kMaskStaticWorldSolid =
		CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_GRATE;

	// Natural resting flexion added to bare hands at the open end-pose (curl = 0)
	inline constexpr float kBareThumbRestDeg[3]  = { 0.0f, 1.0f, 1.0f };
	inline constexpr float kBareFingerRestDeg[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	inline constexpr float kDorsalBioMinDeg[4]   = { 0.0f, -17.0f, -3.5f, -5.5f };

	enum class HandSkinPreset : uint8_t
	{
		RightCam   = 0, // v_camera.mdl / v_light.mdl Right Hand
		RightPhone = 1, // v_phone.mdl Right Hand
		RightSuper = 2, // v_superlight.mdl Right Hand
		LeftLight  = 3, // v_light.mdl Left Hand
		LeftSuper  = 4, // v_superlight.mdl Left Hand
		LeftPhone  = 5  // v_phone.mdl Left Hand
	};

	struct DrawModelStateSubset
	{
		void* m_pStudioHdr;
		void* m_pStudioHWData;
		void* m_pRenderable;
		const matrix3x4_t* m_pModelToWorld;
	};

	using VRMath::ClampF;
	using VRMath::NormalizeSafe;

	inline float VecLen3(const Vector& v) noexcept
	{
		return VRMath::Len3(v);
	}

	inline Vector ClampVectorMaxLength(const Vector& v, float maxLen) noexcept
	{
		return VRMath::ClampMaxLength(v, maxLen);
	}

	// Returns how strongly a phalanx segment (P -> Q) pokes head-on into a surface with outward normal hitN.
	inline float ComputeSegmentAxialPoke(const Vector& P, const Vector& Q, const Vector& hitN) noexcept
	{
		const Vector seg = Q - P;
		const float segLenSq = VRMath::LenSq3(seg);
		const float nLenSq = VRMath::LenSq3(hitN);
		if (!std::isfinite(segLenSq) || !std::isfinite(nLenSq) || segLenSq <= 1e-8f || nLenSq <= 1e-8f)
			return 0.0f;
		return VRMath::ClampF(-VRMath::Dot3(seg, hitN) / std::sqrt(segLenSq * nLenSq), 0.0f, 1.0f);
	}

	// Keeps an extended index finger firm when poking head-on into buttons/keypads (~15% dorsal yield)
	// while preserving full dorsal conformation (1.0) for flat-hand wall/railing contact.
	inline float ComputeIndexAxialPokeDorsalScale(float cUser, float axialPoke) noexcept
	{
		if (!std::isfinite(cUser) || !std::isfinite(axialPoke))
			return 1.0f;
		const float extMask  = 1.0f - VRMath::SmoothStepRange(0.28f, 0.50f, cUser);
		const float pokeMask = VRMath::SmoothStepRange(0.35f, 0.72f, axialPoke);
		return 1.0f - 0.85f * extMask * pokeMask;
	}

	inline void Mul3x4(const matrix3x4_t& A, const matrix3x4_t& B, matrix3x4_t& out) noexcept
	{
		VRMath::MultiplyMatrix3x4(A, B, out);
	}

	inline void InvertOrtho3x4(const matrix3x4_t& m, matrix3x4_t& inv) noexcept
	{
		VRMath::InvertRigidMatrix3x4(m, inv);
	}

	inline Vector TransformPoint3x4(const matrix3x4_t& m, float x, float y, float z) noexcept
	{
		return VRMath::TransformPoint(m, Vector(x, y, z));
	}

	inline Vector RotateVec3x4(const matrix3x4_t& m, const Vector& v) noexcept
	{
		return VRMath::RotateVector(m, v);
	}

	inline void AnglePosToMatrix3x4(const QAngle& ang, const Vector& pos, matrix3x4_t& out) noexcept
	{
		VRMath::AngleMatrix(ang, out);
		out[0][3] = pos.x;
		out[1][3] = pos.y;
		out[2][3] = pos.z;
	}

	inline void Matrix3x4ToAngles(const matrix3x4_t& m, Vector& outPos, QAngle& outAng) noexcept
	{
		outPos = Vector(m[0][3], m[1][3], m[2][3]);
		VRMath::MatrixAngles(m, outAng);
	}

	using Quat4 = VRMath::Quat4;
	using VRMath::Mat3ToQuat;
	using VRMath::QuatToMat3;

	inline void SlerpOrtho3x4(const matrix3x4_t& a, const matrix3x4_t& b, float t, const Vector& pos, matrix3x4_t& out) noexcept
	{
		auto isFinite3x3 = [](const matrix3x4_t& m) noexcept -> bool
		{
			for (int r = 0; r < 3; ++r)
			{
				for (int c = 0; c < 3; ++c)
				{
					if (!std::isfinite(m[r][c]))
						return false;
				}
			}
			return true;
		};
		const Vector safePos = VRMath::IsFiniteVec(pos) ? pos : Vector(0.0f, 0.0f, 0.0f);
		if (!std::isfinite(t) || !isFinite3x3(a) || !isFinite3x3(b))
		{
			if (isFinite3x3(a))
			{
				out = a;
			}
			else
			{
				out = matrix3x4_t{};
				out[0][0] = 1.0f;
				out[1][1] = 1.0f;
				out[2][2] = 1.0f;
			}
			out[0][3] = safePos.x;
			out[1][3] = safePos.y;
			out[2][3] = safePos.z;
			return;
		}
		const float alpha = VRMath::ClampFinite(t, 0.0f, 1.0f, 0.0f);
		const Quat4 qr = VRMath::QuatSlerp(VRMath::Mat3ToQuat(a), VRMath::Mat3ToQuat(b), alpha);
		VRMath::QuatToMat3(qr, out);
		out[0][3] = safePos.x;
		out[1][3] = safePos.y;
		out[2][3] = safePos.z;
	}

	inline float ComputeRotationDeltaDeg(const matrix3x4_t& a, const matrix3x4_t& b) noexcept
	{
		for (int r = 0; r < 3; ++r)
		{
			for (int c = 0; c < 3; ++c)
			{
				if (!std::isfinite(a[r][c]) || !std::isfinite(b[r][c]))
					return 0.0f;
			}
		}
		float tr = 0.0f;
		for (int c = 0; c < 3; ++c)
			tr += a[0][c] * b[0][c] + a[1][c] * b[1][c] + a[2][c] * b[2][c];
		const float cosHalf = VRMath::ClampFinite(0.5f * (tr - 1.0f), -1.0f, 1.0f, 1.0f);
		return std::acos(cosHalf) * kRad2Deg;
	}

	inline bool IsRotationBasisValid(const matrix3x4_t& m) noexcept
	{
		for (int r = 0; r < 3; ++r)
		{
			for (int c = 0; c < 4; ++c)
			{
				if (!std::isfinite(m[r][c]))
					return false;
			}
		}
		const float l0 = m[0][0] * m[0][0] + m[1][0] * m[1][0] + m[2][0] * m[2][0];
		const float l1 = m[0][1] * m[0][1] + m[1][1] * m[1][1] + m[2][1] * m[2][1];
		const float l2 = m[0][2] * m[0][2] + m[1][2] * m[1][2] + m[2][2] * m[2][2];
		return (std::isfinite(l0) && l0 > 0.25f && l0 < 4.0f &&
		        std::isfinite(l1) && l1 > 0.25f && l1 < 4.0f &&
		        std::isfinite(l2) && l2 > 0.25f && l2 < 4.0f);
	}

	using VRMath::MirrorModelWristForLeftHanded;

	inline void ReflectBonesAcrossModelY(
		const matrix3x4_t& modelToWorld,
		matrix3x4_t* bones,
		int startBone,
		int endBoneInclusive) noexcept
	{
		matrix3x4_t invModel{};
		InvertOrtho3x4(modelToWorld, invModel);
		for (int b = startBone; b <= endBoneInclusive; ++b)
		{
			matrix3x4_t localB{};
			Mul3x4(invModel, bones[b], localB);
			localB[1][0] = -localB[1][0];
			localB[1][1] = -localB[1][1];
			localB[1][2] = -localB[1][2];
			localB[1][3] = -localB[1][3];
			Mul3x4(modelToWorld, localB, bones[b]);
		}
	}

	enum class ModelToWristMode : uint8_t
	{
		Bare       = 0,
		Camera     = 1,
		Phone      = 2,
		Flashlight = 3
	};

	// Cross-thread snapshot slots (main <-> render thread) ---------------------------------------
	struct ModelToWristEntry
	{
		matrix3x4_t mat{};
		unsigned long long tickMs = 0ULL;
		bool usePhoneOpenTable = false;
		HandSkinPreset skinPreset = HandSkinPreset::RightCam;
		ModelToWristMode mode = ModelToWristMode::Bare;
	};

	struct VisualWristEntry
	{
		matrix3x4_t wrist{};
		matrix3x4_t delta{};
		unsigned long long tickMs = 0ULL;
	};

	struct PhoneScreenQuad
	{
		Vector ul{ 0.0f, 0.0f, 0.0f };
		Vector rightVec{ 0.0f, 0.0f, 0.0f };
		Vector downVec{ 0.0f, 0.0f, 0.0f };
		Vector normal{ 0.0f, 0.0f, 1.0f };
		float widthLenSq = 1.0f;
		float heightLenSq = 1.0f;
	};

	struct PhoneScreenEntry
	{
		PhoneScreenQuad quad{};
		unsigned long long tickMs = 0ULL;
	};

	struct HeldPhysicsEntry
	{
		VRHands::HeldHandPhysicsFeedback fb{};
		unsigned long long tickMs = 0ULL;
	};

	struct HandSurfaceFingerPose
	{
		float blendAlpha = 0.0f;
		float thumbCurlDeg[3]{ 0.0f, 0.0f, 0.0f };
		float thumbSplayDeg[2]{ 0.0f, 0.0f }; // [0] = CMC, [1] = MCP
		float fingerCurlDeg[4][4]{};          // [Index..Pinky][Meta, MCP, PIP, DIP]
		float fingerSplayDeg[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
	};

	struct SurfaceFingerEntry
	{
		HandSurfaceFingerPose pose{};
		unsigned long long tickMs = 0ULL;
	};

	struct LensSnapshotEntry
	{
		VRHands::ViewModelLensInfo info{};
		unsigned long long flashlightTickMs = 0ULL;
		unsigned long long cameraTickMs = 0ULL;
	};

	struct MainThreadViewModelStatePod
	{
		bool active = false;
		uintptr_t vm0Renderable = 0;
		uintptr_t vm1Renderable = 0;
		bool isBareRightHand = false;
		bool leftHanded = false;
		bool flashlightEquipped = false;
		float bareHandPitchOffsetDeg = 0.0f;
		float bareHandYawOffsetDeg = 0.0f;
		float leftCurls[5]{};
		float rightCurls[5]{};
		float leftSplays[4]{};
		float rightSplays[4]{};
		float flashlightFlipBlend = 0.0f;
	};

	inline MutexSlot<ModelToWristEntry>           s_ModelToWristCache[2];
	inline MutexSlot<VisualWristEntry>            s_VisualWristSlots[2];
	inline MutexSlot<PhoneScreenEntry>            s_PhoneScreenSlot;
	inline MutexSlot<HeldPhysicsEntry>            s_HeldPhysicsSlot;
	inline MutexSlot<SurfaceFingerEntry>          s_SurfaceFingerSlots[2];
	inline MutexSlot<LensSnapshotEntry>           s_LensSnapshotSlot;
	inline MutexSlot<MainThreadViewModelStatePod> s_MainThreadVmStateSlot;
	inline std::atomic<uintptr_t>                 s_FastVm0Renderable{ 0 };
	inline std::atomic<uintptr_t>                 s_FastVm1Renderable{ 0 };

	inline bool IsTickExpired(unsigned long long nowMs, unsigned long long tickMs, unsigned long long maxAgeMs) noexcept
	{
		return maxAgeMs != 0ULL && nowMs > tickMs && (nowMs - tickMs) > maxAgeMs;
	}

	inline void WriteModelToWristSlot(int slotIdx, const matrix3x4_t& mat, bool phoneOpen, HandSkinPreset preset, ModelToWristMode mode, unsigned long long nowMs)
	{
		s_ModelToWristCache[slotIdx].Write(ModelToWristEntry{ mat, nowMs, phoneOpen, preset, mode });
	}

	inline bool ReadModelToWristSlot(int slotIdx, ModelToWristMode expectedMode, matrix3x4_t& outMat, bool& outPhoneOpen, HandSkinPreset* outPreset, unsigned long long nowMs, unsigned long long maxAgeMs)
	{
		ModelToWristEntry entry{};
		if (!s_ModelToWristCache[slotIdx].Read(entry) ||
		    entry.mode != expectedMode ||
		    IsTickExpired(nowMs, entry.tickMs, maxAgeMs) ||
		    !IsRotationBasisValid(entry.mat))
		{
			return false;
		}
		outMat = entry.mat;
		outPhoneOpen = entry.usePhoneOpenTable;
		if (outPreset)
			*outPreset = entry.skinPreset;
		return true;
	}

	inline void WriteVisualWristSlot(int slotIdx, const matrix3x4_t& wrist, const matrix3x4_t& delta, unsigned long long nowMs)
	{
		s_VisualWristSlots[slotIdx].Write(VisualWristEntry{ wrist, delta, nowMs });
	}

	inline bool ReadVisualWristSlot(int slotIdx, matrix3x4_t& outWrist, matrix3x4_t* outDelta, unsigned long long nowMs, unsigned long long maxAgeMs)
	{
		VisualWristEntry entry{};
		if (!s_VisualWristSlots[slotIdx].Read(entry) || IsTickExpired(nowMs, entry.tickMs, maxAgeMs) || !IsRotationBasisValid(entry.wrist))
			return false;
		if (outDelta)
		{
			if (!VRMath::IsFiniteMatrix3x4(entry.delta))
				return false;
			*outDelta = entry.delta;
		}
		outWrist = entry.wrist;
		return true;
	}

	inline void WritePhoneScreenSlot(const PhoneScreenQuad& q, unsigned long long nowMs)
	{
		s_PhoneScreenSlot.Write(PhoneScreenEntry{ q, nowMs });
	}

	inline bool ReadPhoneScreenSlot(PhoneScreenQuad& outQ, unsigned long long nowMs, unsigned long long maxAgeMs)
	{
		PhoneScreenEntry entry{};
		if (!s_PhoneScreenSlot.Read(entry) || IsTickExpired(nowMs, entry.tickMs, maxAgeMs))
			return false;
		const PhoneScreenQuad& q = entry.quad;
		if (!(q.widthLenSq > 1e-4f) || !(q.heightLenSq > 1e-4f) ||
		    !VRMath::IsFiniteVec(q.ul) || !VRMath::IsFiniteVec(q.rightVec) ||
		    !VRMath::IsFiniteVec(q.downVec) || !VRMath::IsFiniteVec(q.normal))
		{
			return false;
		}
		outQ = q;
		return true;
	}

	inline void WriteSurfaceFingerSlot(int slotIdx, const HandSurfaceFingerPose& pose, unsigned long long nowMs)
	{
		s_SurfaceFingerSlots[slotIdx].Write(SurfaceFingerEntry{ pose, nowMs });
	}

	inline bool ReadSurfaceFingerSlot(int slotIdx, HandSurfaceFingerPose& outPose, unsigned long long nowMs, unsigned long long maxAgeMs)
	{
		SurfaceFingerEntry entry{};
		if (!s_SurfaceFingerSlots[slotIdx].Read(entry) || IsTickExpired(nowMs, entry.tickMs, maxAgeMs))
			return false;
		outPose = entry.pose;
		return true;
	}

	inline void PublishViewModelLensSnapshot(const VRHands::ViewModelLensInfo& info, unsigned long long nowMs = 0ULL)
	{
		LensSnapshotEntry entry{};
		entry.info = info;
		entry.flashlightTickMs = (info.updated || info.tailUpdated) ? nowMs : 0ULL;
		entry.cameraTickMs = info.cameraUpdated ? nowMs : 0ULL;
		s_LensSnapshotSlot.Write(entry);
	}

	template <typename MergeFn>
	inline void UpdateViewModelLensSnapshot(unsigned long long nowMs, bool updateVm0Camera, MergeFn&& mergeFn)
	{
		s_LensSnapshotSlot.Update([&](LensSnapshotEntry& entry) {
			mergeFn(entry.info);
			if (updateVm0Camera)
				entry.cameraTickMs = entry.info.cameraUpdated ? nowMs : 0ULL;
			else
				entry.flashlightTickMs = (entry.info.updated || entry.info.tailUpdated) ? nowMs : 0ULL;
		});
	}

	struct PalmContactResult
	{
		Vector resolvedPalm{ 0.0f, 0.0f, 0.0f };
		Vector hardSafePalm{ 0.0f, 0.0f, 0.0f };
		bool hadPalmContact = false;
		bool hadFingerPushback = false;
		bool broadphaseEvaluated = false;
		bool broadphaseHit = false;
		Vector broadphaseCenter{ 0.0f, 0.0f, 0.0f };
		Vector contactNormal{ 0.0f, 0.0f, 0.0f };
		float palmarSurfaceDist = 999.0f;
	};

	enum class HandTraceEntityClass : uint8_t
	{
		AlwaysIgnore = 0,
		AlwaysSolid  = 1,
		PhysicsProp  = 2
	};

	struct HandEntityClassCache
	{
		static constexpr size_t kSlots = 1024u;
		static constexpr size_t kMask  = kSlots - 1u;

		struct Entry
		{
			IHandleEntity* ent = nullptr;
			HandTraceEntityClass cls = HandTraceEntityClass::AlwaysSolid;
		};

		Entry entries[kSlots]{};
		size_t count = 0u;

		void Clear() noexcept
		{
			if (count == 0u)
				return;
			std::memset(entries, 0, sizeof(entries));
			count = 0u;
		}

		static size_t HashPtr(const IHandleEntity* ent) noexcept
		{
			uint32_t x = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ent));
			x ^= (x >> 16u);
			x *= 0x85EBCA6Bu;
			x ^= (x >> 13u);
			x *= 0xC2B2AE35u;
			x ^= (x >> 16u);
			return static_cast<size_t>(x) & kMask;
		}

		bool Lookup(const IHandleEntity* ent, HandTraceEntityClass& outCls) const noexcept
		{
			if (!ent)
				return false;
			const size_t base = HashPtr(ent);
			for (size_t probe = 0u; probe < 32u; ++probe)
			{
				const Entry& e = entries[(base + probe) & kMask];
				if (e.ent == ent)
				{
					outCls = e.cls;
					return true;
				}
				if (e.ent == nullptr)
					return false;
			}
			return false;
		}

		void Insert(IHandleEntity* ent, HandTraceEntityClass cls) noexcept
		{
			if (!ent)
				return;
			const size_t base = HashPtr(ent);
			for (size_t probe = 0u; probe < 32u; ++probe)
			{
				Entry& e = entries[(base + probe) & kMask];
				if (e.ent == nullptr)
				{
					e.ent = ent;
					e.cls = cls;
					++count;
					return;
				}
				if (e.ent == ent)
				{
					e.cls = cls;
					return;
				}
			}
			entries[base] = Entry{ ent, cls };
		}
	};

	void UpdateCachedClientModuleBounds(uintptr_t clientBase);
	bool IsPtrInCachedClientCode(const void* ptr, size_t len) noexcept;
	bool IsClientRvaInCachedCode(uintptr_t clientBase, uintptr_t rva, size_t len) noexcept;

	class CHandWorldPropTraceFilter final : public CTraceFilter
	{
	public:
		CHandWorldPropTraceFilter(
			IHandleEntity* localPlayer,
			IHandleEntity* skip1,
			IHandleEntity* skip2,
			IHandleEntity* skip3,
			bool checkNPCs,
			bool includePhysicsProps,
			HandEntityClassCache& sharedCache)
			: CTraceFilter(localPlayer, 0)
			, m_LocalPass(localPlayer)
			, m_Skip1(skip1)
			, m_Skip2(skip2)
			, m_Skip3(skip3)
			, m_CheckNPCs(checkNPCs)
			, m_IncludePhysicsProps(includePhysicsProps)
			, m_SharedCache(sharedCache)
		{
		}

		bool ShouldHitEntity(IHandleEntity* pServerEntity, int contentsMask) override;

	private:
		bool RememberClass(IHandleEntity* ent, HandTraceEntityClass cls);

		IHandleEntity*        m_LocalPass;
		IHandleEntity*        m_Skip1;
		IHandleEntity*        m_Skip2;
		IHandleEntity*        m_Skip3;
		bool                  m_CheckNPCs;
		bool                  m_IncludePhysicsProps;
		HandEntityClassCache& m_SharedCache;
	};

	// Cross-module declarations implemented in hands_poses.cpp, hands_collision.cpp, and hands_physics.cpp:
	void ApplyRadialFullnessToBone(const matrix3x4_t& wKin, const float radialParams[4], float flexSin, matrix3x4_t& outSkinBone);
	void BuildJointDeltaRotation(float curlDeg, float splayDeg, matrix3x4_t& outR);
	void CollapseBoneToPoint(matrix3x4_t* activeBones, int numBones, int boneIdx, float wx, float wy, float wz);
	void EvalBareThumbCurlDeg(float c01, float outDeg[3], bool isLeftHandMesh = false);
	void EvalBareFingerCurlDeg(int fingerSlot, float c01, float outDeg[4]);
	void AnimateHandRig(
		int numBones,
		int wristBone,
		const int thumbBones[3],
		const int fingerBones[4][4],
		const matrix3x4_t* backupBones,
		matrix3x4_t* activeBones,
		const float* rawCurls,
		const float* splays,
		const float* maxCurlClamp,
		bool isLeftHandMesh,
		bool isBareHand,
		bool usePhoneOpenTable,
		const HandSurfaceFingerPose* surfacePose = nullptr);

	void EvalFingerWorldChainFromWrist(
		const matrix3x4_t& wrist,
		const float openFinger[4][3][4],
		float tipExtent,
		const float deg[4],
		float splayDeg,
		matrix3x4_t outW[4],
		Vector outPts[5]);
	void EvalMirroredFingerChainFromWrist(
		const matrix3x4_t& wrist,
		const float openFinger[4][3][4],
		float tipExtent,
		const float deg[4],
		float physSplayDeg,
		Vector outPts[5]);
	void EvalThumbWorldChainFromWrist(
		const matrix3x4_t& wrist,
		const float openThumb[3][3][4],
		float tipExtent,
		float thumbPalmarSign,
		float baseThumbSplay,
		const float cArr[3],
		const float pArr[2],
		matrix3x4_t outW[3],
		Vector outPts[4]);
	void EvalMirroredThumbChainFromWrist(
		const matrix3x4_t& wrist,
		const float openThumb[3][3][4],
		float tipExtent,
		float thumbPalmarSign,
		float physSplayDeg,
		const float cArr[3],
		const float pArr[2],
		Vector outPts[4]);

	float EvaluateFlashlightGripBlend(bool overhandGrip);
	void SyncFlashlightGripWhenBare(bool overhandGrip);

	Vector GetPalmCenterInWristLocal(HandSkinPreset preset);
	Vector ComputeSafeElbowAnchor(const Vector& safeShoulder, const Vector& palmPos, const Vector& wristDistal);
	Vector SweepHandPalmHullWithSlide(
		IEngineTrace* engineTrace,
		CHandWorldPropTraceFilter& filter,
		const Vector& headAnchor,
		const Vector& safeShoulder,
		const Vector& elbowAnchor,
		const Vector& desiredPalm,
		float hullRadius,
		unsigned int traceMask);
	PalmContactResult ResolveOpenHandPalmContact(
		IEngineTrace* engineTrace,
		CHandWorldPropTraceFilter& palmFilter,
		CHandWorldPropTraceFilter& fingerFilter,
		const Vector& headAnchor,
		const Vector& safeShoulder,
		const Vector& rawPalmPos,
		const matrix3x4_t& rawWrist,
		HandSkinPreset preset,
		bool isPhysLeft,
		bool isLeftModelRig,
		bool mirrorLocalZ,
		const float curls5[5],
		const float splays4[4],
		bool isBareHand,
		bool usePhoneOpen,
		bool hasPrevVisualPalm,
		const Vector& prevVisualPalm,
		unsigned int traceMask);
	bool SolveHandFingerSurfaceConformation(
		int handIdx,
		bool physicalLeft,
		bool isVm1,
		bool isLeftModelRig,
		bool mirrorLocalZ,
		bool usePhoneOpen,
		bool isHoldingThisHand,
		VR* vr,
		Game* game,
		CHandWorldPropTraceFilter& fingerFilter,
		const matrix3x4_t& visualWrist,
		const Vector& rawPalmPos,
		const Vector& palmLocal,
		const float liveCurls[5],
		const PalmContactResult& palmRes,
		float dt,
		unsigned long long nowMs);
	void ResetFingerSurfaceSmoothing(int handIdx);
	void ResetFingerSurfaceSmoothing();

	bool ComputeRawControllerWristPose(
		VR* vr,
		bool physicalLeftHand,
		const Vector& eyePosition,
		unsigned long long nowMs,
		matrix3x4_t& outModelToWorld,
		matrix3x4_t& outWristToWorld,
		bool& outUsePhoneOpen,
		bool& outIsLeftModelRig,
		bool& outMirrorLocalZ,
		Vector& outFwd,
		Vector& outLeft,
		Vector& outUp,
		HandSkinPreset* outSkinPreset = nullptr);

	void ComputeCoupledHeldWrist(
		const VRHands::HeldHandPhysicsFeedback& fb,
		const matrix3x4_t& rawWrist,
		matrix3x4_t& outCoupledTargetWrist,
		float& outAlpha);

	inline float ExtractExactTracePlaneDist(const CGameTrace& tr, const Vector& unitNormal, float boxHalfExtent)
	{
		const float bevel = boxHalfExtent * (std::fabs(unitNormal.x) + std::fabs(unitNormal.y) + std::fabs(unitNormal.z));
		const float endDist = DotProduct(tr.endpos, unitNormal) - bevel;
		const float rawPlaneLenSq = DotProduct(tr.plane.normal, tr.plane.normal);
		if (rawPlaneLenSq > 0.5f)
		{
			const float diff = endDist - tr.plane.dist;
			if (diff > 1e-4f && diff < 0.06f)
				return tr.plane.dist;
		}
		return endDist;
	}

	inline void RunZeroedBoxTrace(
		IEngineTrace* engineTrace,
		CTraceFilter& filter,
		const Vector& start,
		const Vector& end,
		float r,
		unsigned int mask,
		CGameTrace& tr)
	{
		std::memset(&tr, 0, sizeof(tr));
		tr.fraction = 1.0f;
		if (!engineTrace ||
		    !VRMath::IsFiniteVec(start) || !VRMath::IsFiniteVec(end) ||
		    !std::isfinite(r) || r < 0.0f)
		{
			return;
		}
		Ray_t ray;
		std::memset(&ray, 0, sizeof(ray));
		if (r > 0.0f)
			ray.Init(start, end, Vector(-r, -r, -r), Vector(r, r, r));
		else
			ray.Init(start, end);
		engineTrace->TraceRay(ray, mask, &filter, &tr);
	}

	inline bool TestPhalanxSegment(
		IEngineTrace* engineTrace,
		CHandWorldPropTraceFilter& filter,
		const Vector& P,
		const Vector& Q,
		float r,
		unsigned int mask,
		const Vector* fallbackNormal = nullptr,
		Vector* outHitNormal = nullptr)
	{
		const Vector d = Q - P;
		const float segLen = VecLen3(d);
		Vector startPt = P;
		if (segLen > 1e-4f)
		{
			const float skipFrac = std::min(0.28f, 0.26f / segLen);
			startPt = P + d * skipFrac;
		}
		CGameTrace tr;
		RunZeroedBoxTrace(engineTrace, filter, startPt, Q, r, mask, tr);
		if (tr.DidHit())
		{
			if (outHitNormal)
			{
				if (VecLen3(tr.plane.normal) > 0.5f)
					*outHitNormal = NormalizeSafe(tr.plane.normal, Vector(0.0f, 0.0f, 1.0f));
				else if (fallbackNormal && VecLen3(*fallbackNormal) > 0.5f)
					*outHitNormal = *fallbackNormal;
				else
					*outHitNormal = NormalizeSafe(P - Q, Vector(0.0f, 0.0f, 1.0f));
			}
			return true;
		}
		return false;
	}

	inline matrix3x4_t BuildEvalWristForMirror(const matrix3x4_t& wrist, bool mirrorLocalZ)
	{
		if (!mirrorLocalZ)
			return wrist;
		const matrix3x4_t refZ(
			1.0f, 0.0f,  0.0f, 0.0f,
			0.0f, 1.0f,  0.0f, 0.0f,
			0.0f, 0.0f, -1.0f, 0.0f);
		matrix3x4_t out{};
		Mul3x4(wrist, refZ, out);
		return out;
	}

	// Consolidated splay & mirror-sign math (DUP-03 / R2-22):
	// Computes base MCP splay in degrees for fingerSlot in [0=Index..3=Pinky]
	// in either physical-hand space (isLeftSpace = physicalLeft) or model-rig space (isLeftSpace = isLeftModelRig).
	inline float ComputeBaseFingerSplayDeg(int fingerSlot, float curl01, float splay01, bool isLeftSpace) noexcept
	{
		const float sign = isLeftSpace ? -1.0f : 1.0f;
		const float c = ClampF(curl01, 0.0f, 1.0f);
		const float s = ClampF(splay01, -1.0f, 1.0f);
		return sign * kSplayWeights[fingerSlot] * (s * 10.0f + (0.5f - c) * 1.5f);
	}

	inline float ComputeBaseThumbSplayDeg(float splay01, bool isLeftSpace) noexcept
	{
		const float sign = isLeftSpace ? -1.0f : 1.0f;
		return sign * ClampF(splay01, -1.0f, 1.0f) * 10.0f;
	}

	// Converts physical-hand splay to evalWrist (model-rig) space for Eval*WorldChainFromWrist.
	inline float PhysicalSplayToEvalSplay(float physSplayDeg, bool mirrorLocalZ) noexcept
	{
		return (mirrorLocalZ ? -1.0f : 1.0f) * physSplayDeg;
	}

	struct FallbackUpdateSlot
	{
		const float* curlsKey = nullptr;
		std::chrono::steady_clock::time_point lastUpdateTime{};
		bool hasLastUpdateTime = false;
	};

	struct FallbackDtTracker
	{
		FallbackUpdateSlot slots[4]{};

		void Reset() noexcept
		{
			for (auto& fb : slots)
				fb = FallbackUpdateSlot{};
		}

		float Step(
			const float* curlsKey,
			std::chrono::steady_clock::time_point now,
			float defaultDt = 1.0f / 90.0f) noexcept
		{
			int slotIdx = -1;
			for (int i = 0; i < 4; ++i)
			{
				if (slots[i].curlsKey == curlsKey)
				{
					slotIdx = i;
					break;
				}
				if (slots[i].curlsKey == nullptr && slotIdx < 0)
					slotIdx = i;
			}
			if (slotIdx < 0)
			{
				slots[0] = FallbackUpdateSlot{};
				slotIdx = 0;
			}
			FallbackUpdateSlot& fb = slots[slotIdx];
			fb.curlsKey = curlsKey;

			float safeDt = defaultDt;
			if (fb.hasLastUpdateTime)
			{
				const float rawDt = std::chrono::duration<float>(now - fb.lastUpdateTime).count();
				if (std::isfinite(rawDt) && rawDt > 0.0f && rawDt <= 0.25f)
					safeDt = ClampF(rawDt, 0.0005f, 0.05f);
			}
			fb.lastUpdateTime = now;
			fb.hasLastUpdateTime = true;
			return safeDt;
		}
	};
}
