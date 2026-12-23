#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "hands_internal.h"
#include "hand_pose_tables.h"
#include "../engine/game.h"
#include "../engine/offsets.h"
#include "../engine/sigscanner.h"
#include "../sdk/trace.h"
#include "../vr/vr_session.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace
{
	using namespace VRHandsInternal;

	struct VisualHandSmoothingState
	{
		bool initialized = false;
		unsigned long long lastTickMs = 0ULL;
		std::chrono::steady_clock::time_point lastSteadyTime{};
		bool hasSteadyTime = false;
		bool hasPrevVisualPalm = false;
		Vector prevVisualPalm{ 0.0f, 0.0f, 0.0f };
		Vector prevRawPalm{ 0.0f, 0.0f, 0.0f };
		Vector smoothedOffset{ 0.0f, 0.0f, 0.0f };
		float smoothedCouplingAlpha = 0.0f;
		bool hasLastCoupledRot = false;
		matrix3x4_t lastCoupledRot{};
		bool hasPrevPhoneD = false;
		bool phoneGlassFrontSide = false;
	};

	struct VisualHandTouchHapticState
	{
		bool palmArmed = true;
		bool fingerArmed = true;
		float palmClearSec = 0.0f;
		float fingerClearSec = 0.0f;
		unsigned long long lastImpulseMs = 0ULL;
		unsigned long long suppressUntilMs = 0ULL;
	};

	VisualHandSmoothingState   s_VisualSmooth[2];
	VisualHandTouchHapticState s_TouchHaptic[2];
}

namespace VRHandsInternal
{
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
		HandSkinPreset* outSkinPreset)
	{
		if (!vr || !vr->m_IsVREnabled || !VRMath::IsFiniteVec(eyePosition))
			return false;

		const bool useVm0 = vr->m_LeftHanded ? physicalLeftHand : !physicalLeftHand;
		const bool isVm1 = !useVm0;

		const Vector ctrlPos = physicalLeftHand
			? vr->GetLeftControllerAbsPos(eyePosition)
			: vr->GetRightControllerAbsPos(eyePosition);
		if (!VRMath::IsFiniteVec(ctrlPos))
			return false;

		const Vector rawBasisFwd   = physicalLeftHand ? vr->m_LeftControllerForward : vr->m_RightControllerForward;
		const Vector rawBasisRight = physicalLeftHand ? vr->m_LeftControllerRight   : vr->m_RightControllerRight;
		const Vector rawBasisUp    = physicalLeftHand ? vr->m_LeftControllerUp      : vr->m_RightControllerUp;
		const QAngle fallbackAng   = physicalLeftHand ? vr->GetLeftControllerAbsAngle() : vr->GetRightControllerAbsAngle();

		Vector right{};
		VRMath::OrthonormalizeControllerBasis(rawBasisFwd, rawBasisRight, rawBasisUp, fallbackAng, outFwd, right, outUp);
		outLeft = Vector(-right.x, -right.y, -right.z);

		// Mirror lateral vm0/vm1 viewmodel offset in LeftHanded mode matching CalcViewModelView.
		const float sideSign = vr->m_LeftHanded ? -1.0f : 1.0f;
		Vector vmOrigin = useVm0
			? (ctrlPos + (outFwd * VRMath::kVm0ShiftFwd) + (right * (VRMath::kVm0ShiftRight * sideSign)) + (outUp * VRMath::kVm0ShiftUp))
			: (ctrlPos + (outFwd * VRMath::kVm1ShiftFwd) + (right * (VRMath::kVm1ShiftRight * sideSign)) + (outUp * VRMath::kVm1ShiftUp));

		if (useVm0 && vr->m_PhoneEquipped)
		{
			VRHands::ApplyEquippedPhoneTilt(vmOrigin, outFwd, right, outUp, nullptr, vr->m_LeftHanded);
			outLeft = Vector(-right.x, -right.y, -right.z);
		}
		else if (useVm0 && !vr->m_RightHandEmpty)
		{
			const float camShiftUnits = 0.01f * vr->GetSafeVRScale();
			vmOrigin = vmOrigin + (outUp * camShiftUnits) - (outFwd * camShiftUnits);
		}

		outModelToWorld = matrix3x4_t(outFwd, outLeft, outUp, vmOrigin);

		matrix3x4_t modelToWrist = useVm0 ? s_CamRightHand : s_LightLeftHand;
		outUsePhoneOpen = false;
		HandSkinPreset preset = useVm0 ? HandSkinPreset::RightCam : HandSkinPreset::LeftLight;
		const ModelToWristMode expectedMode = useVm0
			? (vr->m_PhoneEquipped ? ModelToWristMode::Phone : (vr->m_RightHandEmpty ? ModelToWristMode::Bare : ModelToWristMode::Camera))
			: (vr->m_FlashlightEquipped ? ModelToWristMode::Flashlight : ModelToWristMode::Bare);
		if (!ReadModelToWristSlot(useVm0 ? 0 : 1, expectedMode, modelToWrist, outUsePhoneOpen, &preset, nowMs, 500ULL))
		{
			const bool isBareHand = useVm0 ? vr->m_RightHandEmpty : !vr->m_FlashlightEquipped;
			if (isBareHand)
			{
				outUsePhoneOpen = VRHands::IsUsingPhoneBareHandRig(Game::Get());
				if (outUsePhoneOpen)
					preset = useVm0 ? HandSkinPreset::RightPhone : HandSkinPreset::LeftPhone;
				const float pitchDeg = VRMath::ClampFinite(
					vr->m_BareHandPitchOffsetDeg,
					VRConfigBounds::kBareHandAngleMinDeg,
					VRConfigBounds::kBareHandAngleMaxDeg,
					0.0f);
				const float yawDeg = VRMath::ClampFinite(
					vr->m_BareHandYawOffsetDeg,
					VRConfigBounds::kBareHandAngleMinDeg,
					VRConfigBounds::kBareHandAngleMaxDeg,
					0.0f);
				if (std::fabs(pitchDeg) > 0.01f || std::fabs(yawDeg) > 0.01f)
				{
					matrix3x4_t rOff{}, rotated{};
					BuildJointDeltaRotation(pitchDeg, isVm1 ? -yawDeg : yawDeg, rOff);
					Mul3x4(modelToWrist, rOff, rotated);
					modelToWrist = rotated;
				}
			}
		}

		outIsLeftModelRig = isVm1 && !outUsePhoneOpen;
		outMirrorLocalZ = (physicalLeftHand != outIsLeftModelRig);
		if (outSkinPreset)
			*outSkinPreset = preset;

		if (vr->m_LeftHanded)
			modelToWrist = MirrorModelWristForLeftHanded(modelToWrist);

		Mul3x4(outModelToWorld, modelToWrist, outWristToWorld);
		return VRMath::IsFiniteMatrix3x4(outWristToWorld);
	}

	void ComputeCoupledHeldWrist(
		const VRHands::HeldHandPhysicsFeedback& fb,
		const matrix3x4_t& rawWrist,
		matrix3x4_t& outCoupledTargetWrist,
		float& outAlpha)
	{
		matrix3x4_t W_obj_target{}, W_obj_actual{}, W_obj_target_inv{}, T_wrist_in_obj{}, W_wrist_at_obj{};
		AnglePosToMatrix3x4(fb.targetEntAng, fb.targetEntPos, W_obj_target);
		AnglePosToMatrix3x4(fb.actualEntAng, fb.actualEntPos, W_obj_actual);

		const matrix3x4_t& baseTargetWrist = IsRotationBasisValid(fb.targetWristToWorld)
			? fb.targetWristToWorld
			: rawWrist;
		InvertOrtho3x4(W_obj_target, W_obj_target_inv);
		Mul3x4(W_obj_target_inv, baseTargetWrist, T_wrist_in_obj);
		Mul3x4(W_obj_actual, T_wrist_in_obj, W_wrist_at_obj);

		const float posDeflect = VecLen3(fb.actualEntPos - fb.targetEntPos);
		const float rotDeflectDeg = ComputeRotationDeltaDeg(W_obj_actual, W_obj_target);
		const float alphaPos = VRMath::SmoothStepRange(kHeldBlendMinPos, kHeldBlendFullPos, posDeflect);
		const bool contactActive = fb.isWallBlocked || (posDeflect > kHeldBlendMinPos);
		const float alphaRot = contactActive
			? VRMath::SmoothStepRange(kHeldBlendMinRotDeg, kHeldBlendFullRotDeg, rotDeflectDeg)
			: VRMath::SmoothStepRange(kHeldFreeAirMinRotDeg, kHeldFreeAirFullRotDeg, rotDeflectDeg);
		outAlpha = fb.isWallBlocked
			? std::max(0.85f, std::max(alphaPos, alphaRot))
			: std::max(alphaPos, alphaRot);

		if (!std::isfinite(outAlpha) || outAlpha <= 0.001f || !VRMath::IsFiniteMatrix3x4(W_wrist_at_obj))
		{
			outCoupledTargetWrist = rawWrist;
			outAlpha = 0.0f;
			return;
		}

		const Vector rawPos(rawWrist[0][3], rawWrist[1][3], rawWrist[2][3]);
		const Vector atObjPos(W_wrist_at_obj[0][3], W_wrist_at_obj[1][3], W_wrist_at_obj[2][3]);
		const Vector delta = ClampVectorMaxLength((atObjPos - rawPos) * outAlpha, kMaxTetherDist);
		const Vector desiredPos = rawPos + delta;
		outCoupledTargetWrist = W_wrist_at_obj;
		outCoupledTargetWrist[0][3] = desiredPos.x;
		outCoupledTargetWrist[1][3] = desiredPos.y;
		outCoupledTargetWrist[2][3] = desiredPos.z;
	}
}

namespace VRHands
{
	using namespace VRHandsInternal;

	void PublishHeldHandPhysicsFeedback(const HeldHandPhysicsFeedback& fb)
	{
		s_HeldPhysicsSlot.Write(HeldPhysicsEntry{ fb, GetTickCount64() });
	}

	void ClearHeldHandPhysicsFeedback()
	{
		s_HeldPhysicsSlot.Clear();
	}

	bool GetHeldHandPhysicsFeedback(HeldHandPhysicsFeedback& outFb, unsigned long long maxAgeMs)
	{
		HeldPhysicsEntry entry{};
		if (!s_HeldPhysicsSlot.Read(entry) || IsTickExpired(GetTickCount64(), entry.tickMs, maxAgeMs))
			return false;
		outFb = entry.fb;
		return true;
	}

	namespace
	{
		HandEntityClassCache s_PersistentHandEntCache{};
		void*                s_PersistentHandEntCachePlayer = nullptr;
		unsigned long long   s_PersistentHandEntCacheClearedMs = 0ULL;
	}

	void ResetVisualHandPhysics()
	{
		const unsigned long long nowMs = GetTickCount64();
		s_PersistentHandEntCache.Clear();
		s_PersistentHandEntCachePlayer = nullptr;
		s_PersistentHandEntCacheClearedMs = nowMs;
		for (int i = 0; i < 2; ++i)
		{
			s_VisualSmooth[i] = VisualHandSmoothingState{};
			s_TouchHaptic[i] = VisualHandTouchHapticState{};
			s_TouchHaptic[i].suppressUntilMs = nowMs + 250ULL;
			s_VisualWristSlots[i].Clear();
			s_SurfaceFingerSlots[i].Clear();
			s_ModelToWristCache[i].Clear();
		}
		ResetFingerSurfaceSmoothing();
		ClearHeldHandPhysicsFeedback();
		ClearFingerCurlLimits(false);
		ClearFingerCurlLimits(true);
		s_PhoneScreenSlot.Clear();
		s_FastVm0Renderable.store(0u, std::memory_order_release);
		s_FastVm1Renderable.store(0u, std::memory_order_release);
		s_MainThreadVmStateSlot.Clear();
		s_LensSnapshotSlot.Clear();
		ResetFlashlightGripAnim();
	}

	void UpdateVisualHandPhysics(Game* game, VR* vr, const Vector& eyePosition)
	{
		if (!vr || !vr->m_IsVREnabled)
		{
			ResetVisualHandPhysics();
			return;
		}

		void* localPlayer = nullptr;
		void* vm0Ent = nullptr;
		void* vm1Ent = nullptr;
		if (game && game->m_EngineClient)
		{
			const int localIdx = game->m_EngineClient->GetLocalPlayer();
			if (localIdx > 0)
				localPlayer = game->GetClientEntity(localIdx);
		}
		if (!localPlayer)
		{
			ResetVisualHandPhysics();
			return;
		}

		const bool checkNPCs = (game && game->m_BaseClient != 0);
		UpdateCachedClientModuleBounds(checkNPCs ? game->m_BaseClient : 0u);

		if (checkNPCs)
		{
			if (IsClientRvaInCachedCode(game->m_BaseClient, Offsets::ClientRva::GetViewModel, 4u))
			{
				const uintptr_t getVmAddr = game->m_BaseClient + Offsets::ClientRva::GetViewModel;
				typedef void* (__thiscall *tGetViewModel)(void* thisptr, int index);
				auto fnGetViewModel = reinterpret_cast<tGetViewModel>(getVmAddr);
				vm0Ent = fnGetViewModel(localPlayer, 0);
				vm1Ent = fnGetViewModel(localPlayer, 1);
			}
		}

		const unsigned long long nowMs = GetTickCount64();
		const auto steadyNow = std::chrono::steady_clock::now();
		if (!vr->m_PhoneEquipped)
		{
			s_PhoneScreenSlot.Clear();
		}
		const bool isPaused = (game && game->m_EngineClient && game->m_EngineClient->IsPaused());
		PhoneScreenQuad phoneQuad{};
		const bool hasPhoneQuad = vr->m_PhoneEquipped && ReadPhoneScreenSlot(phoneQuad, nowMs, 250ULL);
		HeldHandPhysicsFeedback fb{};
		const bool hasHeldFb = vr->m_IsHoldingObject && GetHeldHandPhysicsFeedback(fb, 250ULL) && fb.heldEntIndex > 0;

		void* heldClientEnt = nullptr;
		if (hasHeldFb && game && game->m_ClientEntityList)
			heldClientEnt = game->GetClientEntity(fb.heldEntIndex);

		Vector headAnchor = vr->GetViewOrigin(eyePosition);
		if (!VRMath::IsFiniteVec(headAnchor) || VecLen3(headAnchor - eyePosition) > 48.0f || VecLen3(headAnchor) < 1e-4f)
			headAnchor = eyePosition;

		// Persist the 8 KiB entity-class cache across frames to avoid 120 Hz zeroing and
		// repeated GetBaseEntity/GetClientClass/GetModelMaterials walks on nearby scene props.
		// Periodically refresh every 2 s (or on player change / high fill) against recycled pointers.
		if (localPlayer != s_PersistentHandEntCachePlayer ||
		    s_PersistentHandEntCache.count > 512u ||
		    s_PersistentHandEntCacheClearedMs == 0ULL ||
		    (nowMs >= s_PersistentHandEntCacheClearedMs && (nowMs - s_PersistentHandEntCacheClearedMs) >= 2000ULL))
		{
			s_PersistentHandEntCache.Clear();
			s_PersistentHandEntCachePlayer = localPlayer;
			s_PersistentHandEntCacheClearedMs = nowMs;
		}
		HandEntityClassCache& sharedEntCache = s_PersistentHandEntCache;
		CHandWorldPropTraceFilter palmFilter(
			reinterpret_cast<IHandleEntity*>(localPlayer),
			reinterpret_cast<IHandleEntity*>(heldClientEnt),
			reinterpret_cast<IHandleEntity*>(vm0Ent),
			reinterpret_cast<IHandleEntity*>(vm1Ent),
			checkNPCs,
			false,
			sharedEntCache);
		CHandWorldPropTraceFilter fingerFilter(
			reinterpret_cast<IHandleEntity*>(localPlayer),
			reinterpret_cast<IHandleEntity*>(heldClientEnt),
			reinterpret_cast<IHandleEntity*>(vm0Ent),
			reinterpret_cast<IHandleEntity*>(vm1Ent),
			checkNPCs,
			true,
			sharedEntCache);

		for (int handIdx = 0; handIdx < 2; ++handIdx)
		{
			const bool physicalLeft = (handIdx == 1);
			matrix3x4_t rawM2W{}, rawWrist{}, targetWrist{};
			bool usePhoneOpen = false;
			bool isLeftModelRig = false;
			bool mirrorLocalZ = false;
			HandSkinPreset skinPreset = HandSkinPreset::RightCam;
			Vector fwd, left, up;
			if (!ComputeRawControllerWristPose(
				vr, physicalLeft, eyePosition, nowMs,
				rawM2W, rawWrist, usePhoneOpen, isLeftModelRig, mirrorLocalZ, fwd, left, up, &skinPreset))
			{
				s_VisualWristSlots[handIdx].Clear();
				s_SurfaceFingerSlots[handIdx].Clear();
				s_VisualSmooth[handIdx] = VisualHandSmoothingState{};
				s_TouchHaptic[handIdx] = VisualHandTouchHapticState{};
				s_TouchHaptic[handIdx].suppressUntilMs = nowMs + 250ULL;
				ResetFingerSurfaceSmoothing(handIdx);
				continue;
			}

			const bool isVm1 = vr->m_LeftHanded ? !physicalLeft : physicalLeft;
			Vector palmLocal = GetPalmCenterInWristLocal(skinPreset);
			if (vr->m_LeftHanded)
				palmLocal.z = -palmLocal.z;
			const Vector rawWristPos(rawWrist[0][3], rawWrist[1][3], rawWrist[2][3]);
			const Vector rawPalmPos = TransformPoint3x4(rawWrist, palmLocal.x, palmLocal.y, palmLocal.z);

			Vector hmdRight = vr->m_HmdRight;
			if (!VRMath::IsFiniteVec(hmdRight) || VecLen3(hmdRight) < 0.5f)
				hmdRight = Vector(-left.x, -left.y, -left.z);
			hmdRight = NormalizeSafe(hmdRight, Vector(0.0f, -1.0f, 0.0f));
			const Vector shoulderAnchor = headAnchor + hmdRight * (physicalLeft ? -7.0f : 7.0f) - Vector(0.0f, 0.0f, 8.5f);

			Vector safeShoulder = shoulderAnchor;
			if (game && game->m_EngineTrace &&
			    VRMath::IsFiniteVec(headAnchor) && VRMath::IsFiniteVec(shoulderAnchor))
			{
				Ray_t shRay;
				std::memset(&shRay, 0, sizeof(shRay));
				shRay.Init(
					headAnchor,
					shoulderAnchor,
					Vector(-kShoulderHullRadius, -kShoulderHullRadius, -kShoulderHullRadius),
					Vector( kShoulderHullRadius,  kShoulderHullRadius,  kShoulderHullRadius));
				CGameTrace trShoulder;
				std::memset(&trShoulder, 0, sizeof(trShoulder));
				trShoulder.fraction = 1.0f;
				game->m_EngineTrace->TraceRay(shRay, kMaskStaticWorldSolid, &palmFilter, &trShoulder);
				if (trShoulder.startsolid)
					safeShoulder = headAnchor;
				else if (trShoulder.fraction < 1.0f)
					safeShoulder = trShoulder.endpos;
			}

			float liveCurls[5]{};
			{
				const auto& srcCurls = physicalLeft ? vr->m_LeftFingerCurl : vr->m_RightFingerCurl;
				float maxClamp[5] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
				const bool hasClamp = GetFingerCurlLimits(physicalLeft, maxClamp);
				for (int fi = 0; fi < 5; ++fi)
					liveCurls[fi] = ClampF(srcCurls[fi], 0.0f, hasClamp ? maxClamp[fi] : 1.0f);

				if (isVm1 && vr->m_FlashlightEquipped)
				{
					liveCurls[0] = 0.55f; liveCurls[1] = 0.68f; liveCurls[2] = 0.72f; liveCurls[3] = 0.75f; liveCurls[4] = 0.78f;
				}
				else if (!isVm1 && !vr->m_RightHandEmpty)
				{
					liveCurls[2] = 0.72f; liveCurls[3] = 0.75f; liveCurls[4] = 0.78f;
				}
			}

			VisualHandSmoothingState& st = s_VisualSmooth[handIdx];
			const bool nonFiniteState =
				!VRMath::IsFiniteVec(st.smoothedOffset) ||
				!std::isfinite(st.smoothedCouplingAlpha) ||
				!VRMath::IsFiniteVec(st.prevVisualPalm) ||
				!VRMath::IsFiniteVec(st.prevRawPalm);
			const bool resetSmooth = !st.initialized ||
				nonFiniteState ||
				(nowMs < st.lastTickMs) ||
				((nowMs - st.lastTickMs) > 250ULL) ||
				(VecLen3(rawPalmPos - st.prevRawPalm) > 24.0f);

			const bool isHoldingThisHand = (hasHeldFb && fb.holdingLeftHand == physicalLeft);
			const bool isGrabbingThisHand = isHoldingThisHand || (vr->m_IsHoldingObject && vr->m_HoldingWithLeftHand == physicalLeft);
			float targetAlpha = 0.0f;
			targetWrist = rawWrist;
			PalmContactResult palmRes{};

			if (isHoldingThisHand)
			{
				ComputeCoupledHeldWrist(fb, rawWrist, targetWrist, targetAlpha);
				if (game && game->m_EngineTrace)
				{
					const Vector coupledPalmPos = TransformPoint3x4(targetWrist, palmLocal.x, palmLocal.y, palmLocal.z);
					const Vector wristDistal = NormalizeSafe(
						Vector(targetWrist[0][0], targetWrist[1][0], targetWrist[2][0]), fwd);
					const Vector elbowAnchor = ComputeSafeElbowAnchor(safeShoulder, coupledPalmPos, wristDistal);
					const Vector safePalm = SweepHandPalmHullWithSlide(
						game->m_EngineTrace,
						palmFilter,
						headAnchor,
						safeShoulder,
						elbowAnchor,
						coupledPalmPos,
						kHeldSafetyWallRadius,
						kMaskStaticWorldSolid);
					const Vector wallAdj = safePalm - coupledPalmPos;
					targetWrist[0][3] += wallAdj.x;
					targetWrist[1][3] += wallAdj.y;
					targetWrist[2][3] += wallAdj.z;
				}
			}
			else if (!isPaused && !isGrabbingThisHand && !vr->IsCalibrationUiActive() && !vr->m_InGameComputerActive && game && game->m_EngineTrace)
			{
				const bool usePrevPalm = !resetSmooth && st.hasPrevVisualPalm;
				const auto& liveSplays = physicalLeft ? vr->m_LeftFingerSplay : vr->m_RightFingerSplay;
				const bool isBareHand = isVm1 ? (!vr->m_FlashlightEquipped) : vr->m_RightHandEmpty;
				palmRes = ResolveOpenHandPalmContact(
					game->m_EngineTrace,
					fingerFilter,
					fingerFilter,
					headAnchor,
					safeShoulder,
					rawPalmPos,
					rawWrist,
					skinPreset,
					physicalLeft,
					isLeftModelRig,
					mirrorLocalZ,
					liveCurls,
					liveSplays,
					isBareHand,
					usePhoneOpen,
					usePrevPalm,
					st.prevVisualPalm,
					kMaskOpenHandSolid);
				const Vector wallShift = palmRes.resolvedPalm - rawPalmPos;
				targetWrist[0][3] += wallShift.x;
				targetWrist[1][3] += wallShift.y;
				targetWrist[2][3] += wallShift.z;
			}

			if (!vr->Is2DSubMenuVisible() && !vr->IsCalibrationUiActive() && vr->m_PhoneEquipped && hasPhoneQuad && !isGrabbingThisHand && isVm1)
			{
				const bool isBareHand = !vr->m_FlashlightEquipped;
				if (isBareHand)
				{
					VRHandGripPose targetPose{};
					targetPose.valid = true;
					targetPose.isLeftHandMesh = physicalLeft;
					targetPose.isLeftModelRig = isLeftModelRig;
					targetPose.mirrorLocalZ = mirrorLocalZ;
					targetPose.usePhoneOpenTable = usePhoneOpen;
					targetPose.wristToWorld = targetWrist;

					Vector ptsIdx[5]{};
					const auto& liveSplays = physicalLeft ? vr->m_LeftFingerSplay : vr->m_RightFingerSplay;
					EvaluateFingerWorldChain(targetPose, 1, liveCurls[1], liveSplays[0], ptsIdx, nullptr);

					const Vector rel = ptsIdx[4] - phoneQuad.ul;
					const float d = DotProduct(rel, phoneQuad.normal);
					const float u = DotProduct(rel, phoneQuad.rightVec) / phoneQuad.widthLenSq;
					const float v = DotProduct(rel, phoneQuad.downVec) / phoneQuad.heightLenSq;
					if (!std::isfinite(d) || !std::isfinite(u) || !std::isfinite(v))
					{
						st.hasPrevPhoneD = false;
						st.phoneGlassFrontSide = false;
					}
					else
					{
						const bool inLateral = (u >= -0.06f && u <= 1.06f && v >= -0.06f && v <= 1.06f);

						if (d < -0.45f || (!inLateral && d < 0.0f))
						{
							st.phoneGlassFrontSide = false;
						}
						else if (d >= 0.22f || (!st.hasPrevPhoneD && d >= 0.0f))
						{
							st.phoneGlassFrontSide = true;
						}
						st.hasPrevPhoneD = true;

						if (st.phoneGlassFrontSide && inLateral && d < 0.22f && d > -0.45f)
						{
							Vector safeGlassPush = phoneQuad.normal * (0.22f - d);
							const Vector preGlassPalm = TransformPoint3x4(targetWrist, palmLocal.x, palmLocal.y, palmLocal.z);
							if (game && game->m_EngineTrace)
							{
								CGameTrace trGlass;
								RunZeroedBoxTrace(
									game->m_EngineTrace,
									fingerFilter,
									preGlassPalm,
									preGlassPalm + safeGlassPush,
									kPalmCoreRadius,
									kMaskOpenHandSolid,
									trGlass);
								if (trGlass.startsolid)
									safeGlassPush = Vector(0.0f, 0.0f, 0.0f);
								else if (trGlass.fraction < 1.0f)
									safeGlassPush = trGlass.endpos - preGlassPalm;
							}
							if (palmRes.hadPalmContact && VecLen3(palmRes.contactNormal) > 0.5f)
							{
								const Vector afterGlassPalm = preGlassPalm + safeGlassPush;
								const float behindWall = DotProduct(palmRes.hardSafePalm - afterGlassPalm, palmRes.contactNormal);
								if (behindWall > 0.0f)
								{
									safeGlassPush = safeGlassPush + palmRes.contactNormal * behindWall;
									if (game && game->m_EngineTrace)
									{
										CGameTrace trVerify;
										RunZeroedBoxTrace(
											game->m_EngineTrace,
											fingerFilter,
											preGlassPalm,
											preGlassPalm + safeGlassPush,
											kPalmCoreRadius,
											kMaskOpenHandSolid,
											trVerify);
										if (trVerify.startsolid)
											safeGlassPush = Vector(0.0f, 0.0f, 0.0f);
										else if (trVerify.fraction < 1.0f)
											safeGlassPush = trVerify.endpos - preGlassPalm;
									}
								}
							}
							targetWrist[0][3] += safeGlassPush.x;
							targetWrist[1][3] += safeGlassPush.y;
							targetWrist[2][3] += safeGlassPush.z;
						}
					}
				}
				else
				{
					st.hasPrevPhoneD = false;
					st.phoneGlassFrontSide = false;
				}
			}
			else
			{
				st.hasPrevPhoneD = false;
				st.phoneGlassFrontSide = false;
			}

			Vector targetOffset(
				targetWrist[0][3] - rawWristPos.x,
				targetWrist[1][3] - rawWristPos.y,
				targetWrist[2][3] - rawWristPos.z);
			targetOffset = ClampVectorMaxLength(targetOffset, kMaxTetherDist);

			float dt = 1.0f / 90.0f;
			if (st.hasSteadyTime)
			{
				const float elapsed = std::chrono::duration<float>(steadyNow - st.lastSteadyTime).count();
				dt = ClampF(elapsed, 0.0005f, 0.05f);
			}
			st.lastSteadyTime = steadyNow;
			st.hasSteadyTime = true;

			if (resetSmooth)
			{
				ResetFingerSurfaceSmoothing(handIdx);
				st.initialized = true;
				st.smoothedOffset = targetOffset;
				st.smoothedCouplingAlpha = targetAlpha;
				if (isHoldingThisHand && targetAlpha > 0.001f)
				{
					st.lastCoupledRot = targetWrist;
					st.hasLastCoupledRot = true;
				}
				else
				{
					st.hasLastCoupledRot = false;
				}
			}
			else
			{
				const Vector deltaOff = targetOffset - st.smoothedOffset;
				const float deltaLen = VecLen3(deltaOff);
				const float posRate = 24.0f + 41.0f * VRMath::SmoothStepRange(0.06f, 0.45f, deltaLen);
				const float posBlend = 1.0f - std::exp(-dt * posRate);
				const float rotBlend = 1.0f - std::exp(-dt * 38.0f);

				st.smoothedOffset = st.smoothedOffset + deltaOff * posBlend;
				if (!isHoldingThisHand && palmRes.hadPalmContact && VecLen3(palmRes.contactNormal) > 0.5f)
				{
					const Vector curVisPalm = rawPalmPos + st.smoothedOffset;
					const float penBehindCore = DotProduct(palmRes.hardSafePalm - curVisPalm, palmRes.contactNormal);
					if (penBehindCore > 0.0f)
						st.smoothedOffset = st.smoothedOffset + palmRes.contactNormal * penBehindCore;
				}
				st.smoothedOffset = ClampVectorMaxLength(st.smoothedOffset, kMaxTetherDist);
				st.smoothedCouplingAlpha += (targetAlpha - st.smoothedCouplingAlpha) * rotBlend;
				st.smoothedCouplingAlpha = ClampF(st.smoothedCouplingAlpha, 0.0f, 1.0f);

				if (isHoldingThisHand && targetAlpha > 0.001f)
				{
					st.lastCoupledRot = targetWrist;
					st.hasLastCoupledRot = true;
				}
				else if (!isHoldingThisHand && st.smoothedCouplingAlpha <= 0.001f)
				{
					st.hasLastCoupledRot = false;
				}
			}

			const Vector prevRawPalmSample = st.prevRawPalm;
			st.lastTickMs = nowMs;
			st.prevRawPalm = rawPalmPos;
			if (!isPaused && !isGrabbingThisHand && !vr->IsCalibrationUiActive() && !vr->m_InGameComputerActive)
			{
				st.prevVisualPalm = rawPalmPos + st.smoothedOffset;
				st.hasPrevVisualPalm = true;
			}
			else
			{
				st.hasPrevVisualPalm = false;
			}

			matrix3x4_t finalVisualWrist{};
			const Vector finalPos = rawWristPos + st.smoothedOffset;
			if (st.smoothedCouplingAlpha > 0.001f)
			{
				const matrix3x4_t& coupledTargetRot = isHoldingThisHand
					? targetWrist
					: (st.hasLastCoupledRot ? st.lastCoupledRot : rawWrist);
				SlerpOrtho3x4(rawWrist, coupledTargetRot, st.smoothedCouplingAlpha, finalPos, finalVisualWrist);
			}
			else
			{
				finalVisualWrist = rawWrist;
				finalVisualWrist[0][3] = finalPos.x;
				finalVisualWrist[1][3] = finalPos.y;
				finalVisualWrist[2][3] = finalPos.z;
			}

			matrix3x4_t rawWristInv{}, worldDelta{};
			InvertOrtho3x4(rawWrist, rawWristInv);
			Mul3x4(finalVisualWrist, rawWristInv, worldDelta);
			WriteVisualWristSlot(handIdx, finalVisualWrist, worldDelta, nowMs);

			// Gate finger conformation & touch haptics while paused, Calibration UI, or 3D Computer is active.
			if (!isPaused && !vr->IsCalibrationUiActive() && !vr->m_InGameComputerActive)
			{
				const bool fingerTouchNow = SolveHandFingerSurfaceConformation(
					handIdx,
					physicalLeft,
					isVm1,
					isLeftModelRig,
					mirrorLocalZ,
					usePhoneOpen,
					isHoldingThisHand,
					vr,
					game,
					fingerFilter,
					finalVisualWrist,
					rawPalmPos,
					palmLocal,
					liveCurls,
					palmRes,
					dt,
					nowMs);

				const float vrScale = vr->GetSafeVRScale();
				const float trackedSpeedMps = resetSmooth
					? 0.0f
					: ((VecLen3(rawPalmPos - prevRawPalmSample) / std::max(dt, 0.001f)) / vrScale);
				const float rawCtrlSpeed = physicalLeft ? vr->m_LeftHandSpeedMps : vr->m_RightHandSpeedMps;
				const float ctrlSpeedMps = (std::isfinite(rawCtrlSpeed) && rawCtrlSpeed > 0.0f) ? rawCtrlSpeed : 0.0f;
				const float impactSpeedMps = std::max(trackedSpeedMps, ctrlSpeedMps);

				VisualHandTouchHapticState& hSt = s_TouchHaptic[handIdx];
				if (resetSmooth)
				{
					hSt = VisualHandTouchHapticState{};
					hSt.suppressUntilMs = nowMs + 250ULL;
				}
				else if (isGrabbingThisHand)
				{
					hSt.palmArmed = false;
					hSt.fingerArmed = false;
					hSt.palmClearSec = 0.0f;
					hSt.fingerClearSec = 0.0f;
				}
				else
				{
					const bool palmEngage = palmRes.hadPalmContact || (palmRes.palmarSurfaceDist <= 0.10f);
					const bool palmStillNear = palmRes.hadPalmContact || (palmRes.palmarSurfaceDist <= 0.42f);
					if (palmStillNear)
					{
						hSt.palmClearSec = 0.0f;
					}
					else
					{
						hSt.palmClearSec += dt;
						if (hSt.palmClearSec >= 0.08f)
							hSt.palmArmed = true;
					}

					const bool effectiveFingerTouch = fingerTouchNow || palmRes.hadFingerPushback;
					if (effectiveFingerTouch)
					{
						hSt.fingerClearSec = 0.0f;
					}
					else
					{
						hSt.fingerClearSec += dt;
						if (hSt.fingerClearSec >= 0.08f)
							hSt.fingerArmed = true;
					}

					const bool canFire = (nowMs >= hSt.suppressUntilMs) &&
					                     (hSt.lastImpulseMs == 0ULL || (nowMs >= hSt.lastImpulseMs && (nowMs - hSt.lastImpulseMs) >= 110ULL));
					const bool firePalm = palmEngage && hSt.palmArmed;
					const bool fireFinger = effectiveFingerTouch && hSt.fingerArmed;

					if (firePalm || fireFinger)
					{
						if (firePalm)
							hSt.palmArmed = false;
						if (fireFinger)
							hSt.fingerArmed = false;

						if (canFire)
						{
							if (firePalm)
							{
								hSt.fingerArmed = false;
								constexpr unsigned short kPalmTouchDurUs = 850;
								const float amp = VR::ComputeImpactHapticAmplitude(impactSpeedMps, 0.10f, 2.3f);
								vr->TriggerHapticPulseOnHand(physicalLeft, kPalmTouchDurUs, amp);
							}
							else
							{
								constexpr unsigned short kFingerTouchDurUs = 750;
								const float amp = VR::ComputeImpactHapticAmplitude(impactSpeedMps, 0.08f, 2.3f);
								vr->TriggerHapticPulseOnHand(physicalLeft, kFingerTouchDurUs, amp);
							}
							hSt.lastImpulseMs = nowMs;
						}
					}
				}
			}
			else
			{
				s_SurfaceFingerSlots[handIdx].Clear();
				ResetFingerSurfaceSmoothing(handIdx);
				s_TouchHaptic[handIdx] = VisualHandTouchHapticState{};
				s_TouchHaptic[handIdx].suppressUntilMs = nowMs + 250ULL;
			}
		}
	}

	bool GetVisualViewModelTransform(
		VR* vr,
		bool isVm0,
		const Vector& eyePosition,
		const Vector& rawVmOrigin,
		const QAngle& rawVmAngles,
		Vector& outVmOrigin,
		QAngle& outVmAngles)
	{
		outVmOrigin = rawVmOrigin;
		outVmAngles = rawVmAngles;
		if (!vr || !vr->m_IsVREnabled)
			return false;

		const bool physicalLeft = isVm0 ? vr->m_LeftHanded : !vr->m_LeftHanded;
		const unsigned long long nowMs = GetTickCount64();

		matrix3x4_t visualWrist{}, mDelta{};
		if (!ReadVisualWristSlot(physicalLeft ? 1 : 0, visualWrist, &mDelta, nowMs, 250ULL))
		{
			HeldHandPhysicsFeedback fb{};
			if (!vr->m_IsHoldingObject || !GetHeldHandPhysicsFeedback(fb, 250ULL) || fb.holdingLeftHand != physicalLeft)
				return false;
			matrix3x4_t rawM2W{}, rawWrist{};
			bool usePhoneOpen = false;
			bool isLeftModelRig = false;
			bool mirrorLocalZ = false;
			Vector fwd, left, up;
			if (!ComputeRawControllerWristPose(
				vr, physicalLeft, eyePosition, nowMs,
				rawM2W, rawWrist, usePhoneOpen, isLeftModelRig, mirrorLocalZ, fwd, left, up))
			{
				return false;
			}
			float alpha = 0.0f;
			ComputeCoupledHeldWrist(fb, rawWrist, visualWrist, alpha);
			if (alpha <= 0.001f)
				return false;
			if (alpha < 0.999f)
			{
				const Vector coupledPos(visualWrist[0][3], visualWrist[1][3], visualWrist[2][3]);
				SlerpOrtho3x4(rawWrist, visualWrist, alpha, coupledPos, visualWrist);
			}
			matrix3x4_t rawWristInv{};
			InvertOrtho3x4(rawWrist, rawWristInv);
			Mul3x4(visualWrist, rawWristInv, mDelta);
		}

		const float posDiff = std::fabs(mDelta[0][3]) + std::fabs(mDelta[1][3]) + std::fabs(mDelta[2][3]);
		const float traceR = mDelta[0][0] + mDelta[1][1] + mDelta[2][2];
		if (posDiff <= 0.002f && traceR >= 2.99995f)
			return false;

		matrix3x4_t rawInputM2W{}, visualM2W{};
		AnglePosToMatrix3x4(rawVmAngles, rawVmOrigin, rawInputM2W);
		Mul3x4(mDelta, rawInputM2W, visualM2W);
		Matrix3x4ToAngles(visualM2W, outVmOrigin, outVmAngles);
		return true;
	}

	bool GetVisualIndexTip(
		VR* vr,
		bool physicalLeftHand,
		const Vector& eyePosition,
		Vector& outVisualTip,
		Vector* outRawTip,
		Vector* outVisualPalm)
	{
		if (!vr || !vr->m_IsVREnabled)
			return false;

		VRHandGripPose hpVis{}, hpRaw{};
		const bool visValid = ComputeHandGripPose(vr, physicalLeftHand, eyePosition, hpVis, true) && hpVis.valid;
		const bool rawValid = ComputeHandGripPose(vr, physicalLeftHand, eyePosition, hpRaw, false) && hpRaw.valid;
		if (!visValid && !rawValid)
			return false;
		if (!visValid)
			hpVis = hpRaw;
		if (!rawValid)
			hpRaw = hpVis;

		const float* curls = physicalLeftHand ? vr->m_LeftFingerCurl : vr->m_RightFingerCurl;
		const float* splays = physicalLeftHand ? vr->m_LeftFingerSplay : vr->m_RightFingerSplay;

		if (outRawTip)
		{
			Vector rawJoints[5]{};
			EvaluateFingerWorldChain(hpRaw, 1, curls[1], splays[0], rawJoints, nullptr);
			*outRawTip = rawJoints[4];
		}

		const int handIdx = physicalLeftHand ? 1 : 0;
		const bool baseLeftModel = hpVis.isLeftModelRig;
		const bool mirrorZ = hpVis.mirrorLocalZ;
		const bool usePhoneOpen = hpVis.usePhoneOpenTable;
		const unsigned long long nowMs = GetTickCount64();

		HandSurfaceFingerPose surfPose{};
		if (ReadSurfaceFingerSlot(handIdx, surfPose, nowMs, 250ULL) && surfPose.blendAlpha > 0.005f)
		{
			const float c1 = ClampF(curls[1], 0.0f, 1.0f);
			const float basePhysSplay = ComputeBaseFingerSplayDeg(0, c1, splays[0], physicalLeftHand);
			float userDeg[4]{};
			EvalBareFingerCurlDeg(0, c1, userDeg);

			float deg[4]{};
			for (int k = 0; k < 4; ++k)
				deg[k] = userDeg[k] + (surfPose.fingerCurlDeg[0][k] - userDeg[k]) * surfPose.blendAlpha;
			const float physSplayDeg = basePhysSplay + (surfPose.fingerSplayDeg[0] - basePhysSplay) * surfPose.blendAlpha;

			const auto& openFingers = baseLeftModel
				? s_OpenCamLeftFingers
				: (usePhoneOpen ? s_OpenPhoneRightFingers : s_OpenCamRightFingers);
			const float (&tipExtents)[5] = baseLeftModel ? kLeftTipExtent : kRightTipExtent;

			Vector visJoints[5]{};
			if (mirrorZ)
			{
				EvalMirroredFingerChainFromWrist(hpVis.wristToWorld, openFingers[0], tipExtents[1], deg, physSplayDeg, visJoints);
			}
			else
			{
				matrix3x4_t wTmp[4]{};
				EvalFingerWorldChainFromWrist(hpVis.wristToWorld, openFingers[0], tipExtents[1], deg, physSplayDeg, wTmp, visJoints);
			}
			outVisualTip = visJoints[4];
		}
		else
		{
			Vector visJoints[5]{};
			EvaluateFingerWorldChain(hpVis, 1, curls[1], splays[0], visJoints, nullptr);
			outVisualTip = visJoints[4];
		}

		if (outVisualPalm)
			*outVisualPalm = hpVis.palmSkinWorldPos;
		return true;
	}

	bool GetExtendedIndexFingerRay(
		VR* vr,
		bool physicalLeftHand,
		const Vector& eyePosition,
		Vector& outOriginMcp,
		Vector& outTipWorld,
		Vector& outDirWorld)
	{
		if (!vr || !vr->m_IsVREnabled)
			return false;

		VRHandGripPose hpRaw{};
		if (!ComputeHandGripPose(vr, physicalLeftHand, eyePosition, hpRaw, false) || !hpRaw.valid)
			return false;

		Vector joints[5]{};
		EvaluateFingerWorldChain(hpRaw, 1, 0.0f, 0.0f, joints, nullptr);
		const Vector dir = NormalizeSafe(joints[4] - joints[1], hpRaw.fingerDistalDir);
		if (!VRMath::IsFiniteVec(joints[1]) || !VRMath::IsFiniteVec(joints[4]) || !VRMath::IsFiniteVec(dir))
			return false;

		outOriginMcp = joints[1];
		outTipWorld  = joints[4];
		outDirWorld  = dir;
		return true;
	}
}
