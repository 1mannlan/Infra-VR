#pragma once

#include "vr_math.h"
#include "../sdk/vector.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace VRHandMirror
{
	// Shared viewmodel offsets (single source of truth in VRMath).
	using VRMath::kBasePitchOffsetDeg;
	using VRMath::kVm0ShiftFwd;
	using VRMath::kVm0ShiftRight;
	using VRMath::kVm0ShiftUp;
	using VRMath::kVm1ShiftFwd;
	using VRMath::kVm1ShiftRight;
	using VRMath::kVm1ShiftUp;

	// Exact model-space wrist matrices matching hand_pose_tables.h (s_CamRightHand & s_LightLeftHand).
	inline const matrix3x4_t kCamRightHand(
		 0.390161f,  0.110232f, -0.914124f,  18.127191f,
		 0.332921f,  0.908747f,  0.251679f,  -8.362570f,
		 0.858451f, -0.402527f,  0.317859f,  -5.509399f
	);

	inline const matrix3x4_t kLightLeftHand(
		-0.073206f,  0.257670f,  0.963456f,  16.421315f,
		-0.259804f, -0.937620f,  0.231019f,   6.502138f,
		 0.962882f, -0.233398f,  0.135583f,  -3.867408f
	);

	// Kabsch-fitted rigid alignment from chirality-flipped Bip001 R Hand landmarks (MCP/DIP/tips)
	// to Bip001 L Hand landmarks in hand_pose_tables.h (compensates INFRA's baked 6.2 deg / ~8 mm
	// MDL rig asymmetry between v_light.mdl and v_camera.mdl, cutting residual error 10.17 mm -> 2.91 mm).
	// NOTE: Only applies to fallback v_camera.mdl / v_light.mdl rigs; default v_phone.mdl bare hands
	// mirror s_OpenPhoneRight* purely across bone Z (M_rig = Identity).
	inline const matrix3x4_t kRigLeftFromFlippedRight(
		 0.999978f,  0.001246f, -0.006472f,  0.069242f,
		-0.000539f,  0.994144f,  0.108066f, -0.236581f,
		 0.006568f, -0.108060f,  0.994123f,  0.253053f
	);

	// Extended bare-hand index fingertip skin coordinates & pointing axes in wrist-local Source units:
	// 1) Default v_phone.mdl bare hands (derived from s_OpenPhoneRightFingers[0] + kRightTipExtent[1] = 1.065f).
	inline const Vector kPhoneRightIndexTipLocal{ 7.727f, -0.503f,  0.416f };
	inline const Vector kPhoneLeftIndexTipLocal { 7.727f, -0.503f, -0.416f };
	inline const Vector kPhoneRightIndexDirLocal{ 0.995055f, -0.026176f, -0.095814f };
	inline const Vector kPhoneLeftIndexDirLocal { 0.995055f, -0.026176f,  0.095814f };

	// 2) Fallback v_camera.mdl / v_light.mdl bare hands (from hand_pose_tables.h).
	inline const Vector kRightIndexTipLocal{ 7.114f, -1.026f,  0.715f };
	inline const Vector kLeftIndexTipLocal { 7.238f, -1.329f, -0.298f };
	inline const Vector kRightIndexDirLocal{ 0.995055f, -0.026178f, -0.095812f };
	inline const Vector kLeftIndexDirLocal { 0.995055f, -0.026176f,  0.095813f };

	inline const Vector& GetIndexTipLocal(bool isPhysicalLeft, bool usePhoneBareRig = true) noexcept
	{
		if (usePhoneBareRig)
			return isPhysicalLeft ? kPhoneLeftIndexTipLocal : kPhoneRightIndexTipLocal;
		return isPhysicalLeft ? kLeftIndexTipLocal : kRightIndexTipLocal;
	}

	inline const Vector& GetIndexDirLocal(bool isPhysicalLeft, bool usePhoneBareRig = true) noexcept
	{
		if (usePhoneBareRig)
			return isPhysicalLeft ? kPhoneLeftIndexDirLocal : kPhoneRightIndexDirLocal;
		return isPhysicalLeft ? kLeftIndexDirLocal : kRightIndexDirLocal;
	}

	using VRMath::Quat4;
	using VRMath::Mat3ToQuat;
	using VRMath::QuatSlerp;
	using VRMath::QuatToMat3;

	// Builds canonical controller base frame after the -30 deg basePitchOffset around ctrlRight=(0,-1,0).
	inline void GetCanonicalBaseFrame(Vector& outBaseFwd, Vector& outBaseRight, Vector& outBaseUp) noexcept
	{
		const Vector ctrlFwd(1.0f, 0.0f, 0.0f);
		const Vector ctrlRight(0.0f, -1.0f, 0.0f);
		const Vector ctrlUp(0.0f, 0.0f, 1.0f);
		outBaseFwd   = VectorRotate(ctrlFwd, ctrlRight, kBasePitchOffsetDeg);
		outBaseUp    = VectorRotate(ctrlUp,  ctrlRight, kBasePitchOffsetDeg);
		outBaseRight = ctrlRight;
	}

	inline float SafeScale(float vrScale) noexcept
	{
		return (std::isfinite(vrScale) &&
		        vrScale >= VRConfigBounds::kVRScaleMin &&
		        vrScale <= VRConfigBounds::kVRScaleMax)
			? vrScale
			: 43.2f;
	}

	inline matrix3x4_t ComputeBaseModelToWrist(
		bool isRightModel,
		float bareHandPitchDeg = 0.0f,
		float bareHandYawDeg = 0.0f) noexcept
	{
		const matrix3x4_t& base = isRightModel ? kCamRightHand : kLightLeftHand;
		const float safePitch = VRMath::ClampFinite(
			bareHandPitchDeg,
			VRConfigBounds::kBareHandAngleMinDeg,
			VRConfigBounds::kBareHandAngleMaxDeg,
			0.0f);
		const float safeYaw = VRMath::ClampFinite(
			bareHandYawDeg,
			VRConfigBounds::kBareHandAngleMinDeg,
			VRConfigBounds::kBareHandAngleMaxDeg,
			0.0f);
		if (std::fabs(safePitch) <= 0.01f && std::fabs(safeYaw) <= 0.01f)
			return base;
		matrix3x4_t rOff{}, out{};
		VRMath::BuildWristDeltaRotation(safePitch, isRightModel ? safeYaw : -safeYaw, rOff);
		VRMath::MultiplyMatrix3x4(base, rOff, out);
		return out;
	}

	// Computes the exact wrist transform in canonical model controller coordinates (Source units: +X fwd, +Y left, +Z up).
	inline matrix3x4_t ComputeWristPoseInCtrlUnits(
		const Vector& posOffsetCm,
		const QAngle& angOffsetDeg,
		bool isRightHand,
		float vrScale,
		float bareHandPitchDeg = 0.0f,
		float bareHandYawDeg = 0.0f) noexcept
	{
		const float cmToUnits = 0.01f * SafeScale(vrScale);
		Vector bFwd{}, bRight{}, bUp{};
		GetCanonicalBaseFrame(bFwd, bRight, bUp);
		const Vector bLeft = bRight * -1.0f;

		const Vector safePos(
			VRMath::ClampFinite(posOffsetCm.x, VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax, 0.0f),
			VRMath::ClampFinite(posOffsetCm.y, VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax, 0.0f),
			VRMath::ClampFinite(posOffsetCm.z, VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax, 0.0f));
		const QAngle safeAng(
			VRMath::WrapAngle180(angOffsetDeg.x),
			VRMath::WrapAngle180(angOffsetDeg.y),
			VRMath::WrapAngle180(angOffsetDeg.z));

		const Vector ctrlPos =
			(bFwd   * (safePos.x * cmToUnits)) +
			(bRight * (safePos.y * cmToUnits)) +
			(bUp    * (safePos.z * cmToUnits));

		matrix3x4_t rot{};
		VRMath::AngleMatrix(safeAng, rot);

		const Vector outFwd   = (bFwd * rot[0][0]) + (bLeft * rot[1][0]) + (bUp * rot[2][0]);
		const Vector outLeft  = (bFwd * rot[0][1]) + (bLeft * rot[1][1]) + (bUp * rot[2][1]);
		const Vector outRight = outLeft * -1.0f;
		const Vector outUp    = (bFwd * rot[0][2]) + (bLeft * rot[1][2]) + (bUp * rot[2][2]);

		const Vector vmOrigin = isRightHand
			? (ctrlPos + (outFwd * kVm0ShiftFwd) + (outRight * kVm0ShiftRight) + (outUp * kVm0ShiftUp))
			: (ctrlPos + (outFwd * kVm1ShiftFwd) + (outRight * kVm1ShiftRight) + (outUp * kVm1ShiftUp));

		const matrix3x4_t modelToCtrl(outFwd, outLeft, outUp, vmOrigin);
		const matrix3x4_t modelToWrist = ComputeBaseModelToWrist(isRightHand, bareHandPitchDeg, bareHandYawDeg);
		matrix3x4_t wristInCtrl{};
		VRMath::MultiplyMatrix3x4(modelToCtrl, modelToWrist, wristInCtrl);
		return wristInCtrl;
	}

	// Exact inverse of ComputeWristPoseInCtrlUnits: solves back to RightHand* / LeftHand* config offsets.
	inline void SolveOffsetFromWristPoseInCtrlUnits(
		const matrix3x4_t& targetWristInCtrl,
		bool isRightHand,
		float vrScale,
		Vector& outPosOffsetCm,
		QAngle& outAngOffsetDeg,
		float bareHandPitchDeg = 0.0f,
		float bareHandYawDeg = 0.0f) noexcept
	{
		if (!VRMath::IsFiniteMatrix3x4(targetWristInCtrl))
		{
			outPosOffsetCm = Vector(0.0f, 0.0f, 0.0f);
			outAngOffsetDeg = QAngle(0.0f, 0.0f, 0.0f);
			return;
		}
		const float cmToUnits = 0.01f * SafeScale(vrScale);
		const matrix3x4_t modelToWrist = ComputeBaseModelToWrist(isRightHand, bareHandPitchDeg, bareHandYawDeg);
		matrix3x4_t invModelToWrist{};
		VRMath::InvertRigidMatrix3x4(modelToWrist, invModelToWrist);

		matrix3x4_t modelToCtrl{};
		VRMath::MultiplyMatrix3x4(targetWristInCtrl, invModelToWrist, modelToCtrl);

		const Vector outFwd(modelToCtrl[0][0], modelToCtrl[1][0], modelToCtrl[2][0]);
		const Vector outLeft(modelToCtrl[0][1], modelToCtrl[1][1], modelToCtrl[2][1]);
		const Vector outRight = outLeft * -1.0f;
		const Vector outUp(modelToCtrl[0][2], modelToCtrl[1][2], modelToCtrl[2][2]);
		const Vector vmOrigin(modelToCtrl[0][3], modelToCtrl[1][3], modelToCtrl[2][3]);

		const Vector ctrlPos = isRightHand
			? (vmOrigin - (outFwd * kVm0ShiftFwd) - (outRight * kVm0ShiftRight) - (outUp * kVm0ShiftUp))
			: (vmOrigin - (outFwd * kVm1ShiftFwd) - (outRight * kVm1ShiftRight) - (outUp * kVm1ShiftUp));

		Vector bFwd{}, bRight{}, bUp{};
		GetCanonicalBaseFrame(bFwd, bRight, bUp);
		const Vector bLeft = bRight * -1.0f;

		outPosOffsetCm.x = VRMath::ClampFinite(
			VRMath::Dot3(ctrlPos, bFwd) / cmToUnits,
			VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax, 0.0f);
		outPosOffsetCm.y = VRMath::ClampFinite(
			VRMath::Dot3(ctrlPos, bRight) / cmToUnits,
			VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax, 0.0f);
		outPosOffsetCm.z = VRMath::ClampFinite(
			VRMath::Dot3(ctrlPos, bUp) / cmToUnits,
			VRConfigBounds::kCalibrationPosMin, VRConfigBounds::kCalibrationPosMax, 0.0f);

		matrix3x4_t rot{};
		rot[0][0] = VRMath::Dot3(outFwd,  bFwd);
		rot[1][0] = VRMath::Dot3(outFwd,  bLeft);
		rot[2][0] = VRMath::Dot3(outFwd,  bUp);

		rot[0][1] = VRMath::Dot3(outLeft, bFwd);
		rot[1][1] = VRMath::Dot3(outLeft, bLeft);
		rot[2][1] = VRMath::Dot3(outLeft, bUp);

		rot[0][2] = VRMath::Dot3(outUp,   bFwd);
		rot[1][2] = VRMath::Dot3(outUp,   bLeft);
		rot[2][2] = VRMath::Dot3(outUp,   bUp);

		VRMath::MatrixAngles(rot, outAngOffsetDeg);
		outAngOffsetDeg.x = VRMath::WrapAngle180(outAngOffsetDeg.x);
		outAngOffsetDeg.y = VRMath::WrapAngle180(outAngOffsetDeg.y);
		outAngOffsetDeg.z = VRMath::WrapAngle180(outAngOffsetDeg.z);
	}

	// Applies S * M * F where S = diag(1, -1, 1) (mirror controller Y) and F = diag(1, 1, -1) (mirror bone Z chirality).
	inline matrix3x4_t ApplySagittalAndChiralityFlip(const matrix3x4_t& m) noexcept
	{
		return VRMath::MirrorModelWristForLeftHanded(m);
	}

	// Maps a Left-model (vm1) wrist pose (Mw_L) into its exact anatomical Right-model (vm0) equivalent.
	// - Default v_phone.mdl bare hands: M_R_equiv = S * Mw_L * F (exact Z-mirror, M_rig = Identity).
	// - Fallback v_camera.mdl / v_light.mdl rigs: M_R_equiv = S * Mw_L * kRigLeftFromFlippedRight * F.
	inline matrix3x4_t MirrorLeftPoseToRightPose(
		const matrix3x4_t& leftWristInCtrl,
		bool usePhoneBareRig = true) noexcept
	{
		if (usePhoneBareRig)
			return ApplySagittalAndChiralityFlip(leftWristInCtrl);
		matrix3x4_t comp{};
		VRMath::MultiplyMatrix3x4(leftWristInCtrl, kRigLeftFromFlippedRight, comp);
		return ApplySagittalAndChiralityFlip(comp);
	}

	// Exact inverse: maps a Right-model (vm0) wrist pose (Mw_R) into its anatomical Left-model (vm1) equivalent.
	inline matrix3x4_t MirrorRightPoseToLeftPose(
		const matrix3x4_t& rightWristInCtrl,
		bool usePhoneBareRig = true) noexcept
	{
		const matrix3x4_t flipped = ApplySagittalAndChiralityFlip(rightWristInCtrl);
		if (usePhoneBareRig)
			return flipped;
		matrix3x4_t invRig{};
		VRMath::InvertRigidMatrix3x4(kRigLeftFromFlippedRight, invRig);
		matrix3x4_t out{};
		VRMath::MultiplyMatrix3x4(flipped, invRig, out);
		return out;
	}

	struct HandSymmetryMetrics
	{
		// Canonical [Fwd, Outward, Up] wrist positions in cm relative to physical controller.
		Vector rightCtrlCm{};
		Vector leftMirroredCtrlCm{};
		// Physical Right minus Mirrored-Physical-Left position delta in [Fwd, Outward, Up] cm.
		Vector deltaPosCm{};
		float  deltaPosTotalCm = 0.0f;

		// Rotation delta (physical R relative to mirrored physical L) in controller-space degrees.
		float  deltaPitchDeg = 0.0f;
		float  deltaYawDeg = 0.0f;
		float  deltaRollDeg = 0.0f;
		float  deltaAngTotalDeg = 0.0f;

		// 3D poses in physical Right controller Source units (used for symmetry delta & 50/50 midpoint).
		matrix3x4_t rightPoseInCtrlUnits{};
		matrix3x4_t leftMirroredInRightCtrlUnits{};
		matrix3x4_t midpointInRightCtrlUnits{};
	};

	// vm0PosCm/vm0AngDeg = m_RightHand*Offset (always controls vm0).
	// vm1PosCm/vm1AngDeg = m_LeftHand*Offset  (always controls vm1).
	// When leftHanded=true, physical Left wears mirrored vm0 and physical Right wears mirrored vm1;
	// all returned metrics and poses are expressed in the physical Right controller frame.
	inline HandSymmetryMetrics ComputeHandSymmetryMetrics(
		const Vector& vm0PosCm,
		const QAngle& vm0AngDeg,
		const Vector& vm1PosCm,
		const QAngle& vm1AngDeg,
		float vrScale,
		bool usePhoneBareRig = true,
		bool leftHanded = false,
		float bareHandPitchDeg = 0.0f,
		float bareHandYawDeg = 0.0f) noexcept
	{
		HandSymmetryMetrics m{};
		const float unitsToCm = 100.0f / SafeScale(vrScale);

		const matrix3x4_t wVm0 = ComputeWristPoseInCtrlUnits(vm0PosCm, vm0AngDeg, true,  vrScale, bareHandPitchDeg, bareHandYawDeg);
		const matrix3x4_t wVm1 = ComputeWristPoseInCtrlUnits(vm1PosCm, vm1AngDeg, false, vrScale, bareHandPitchDeg, bareHandYawDeg);

		if (!leftHanded)
		{
			m.rightPoseInCtrlUnits         = wVm0;
			m.leftMirroredInRightCtrlUnits = MirrorLeftPoseToRightPose(wVm1, usePhoneBareRig);
		}
		else
		{
			// LeftHanded=true: physical Right renders mirrored vm1, physical Left renders mirrored vm0.
			m.rightPoseInCtrlUnits         = ApplySagittalAndChiralityFlip(wVm1);
			m.leftMirroredInRightCtrlUnits = ApplySagittalAndChiralityFlip(MirrorRightPoseToLeftPose(wVm0, usePhoneBareRig));
		}

		// Convert controller-space (+X fwd, +Y left, +Z up) into canonical (+X fwd, +Y outward, +Z up) cm.
		// On physical Right hand, outward is -Y (right). Physical Left mirrored to Right side also has outward = -Y.
		m.rightCtrlCm = Vector(
			 m.rightPoseInCtrlUnits[0][3] * unitsToCm,
			-m.rightPoseInCtrlUnits[1][3] * unitsToCm,
			 m.rightPoseInCtrlUnits[2][3] * unitsToCm);
		m.leftMirroredCtrlCm = Vector(
			 m.leftMirroredInRightCtrlUnits[0][3] * unitsToCm,
			-m.leftMirroredInRightCtrlUnits[1][3] * unitsToCm,
			 m.leftMirroredInRightCtrlUnits[2][3] * unitsToCm);

		m.deltaPosCm = m.rightCtrlCm - m.leftMirroredCtrlCm;
		m.deltaPosTotalCm = VRMath::Len3(m.deltaPosCm);

		// Relative rotation in controller coordinates: R_err_ctrl = R_R * R_L_mir^T
		// (so Pitch/Yaw/Roll correspond to controller axes instead of rotated wrist bone axes).
		matrix3x4_t relCtrl{};
		for (int i = 0; i < 3; ++i)
		{
			for (int j = 0; j < 3; ++j)
			{
				relCtrl[i][j] =
					m.rightPoseInCtrlUnits[i][0] * m.leftMirroredInRightCtrlUnits[j][0] +
					m.rightPoseInCtrlUnits[i][1] * m.leftMirroredInRightCtrlUnits[j][1] +
					m.rightPoseInCtrlUnits[i][2] * m.leftMirroredInRightCtrlUnits[j][2];
			}
			relCtrl[i][3] = 0.0f;
		}

		const float tr = relCtrl[0][0] + relCtrl[1][1] + relCtrl[2][2];
		const float cosTheta = VRMath::ClampFinite((tr - 1.0f) * 0.5f, -1.0f, 1.0f, 1.0f);
		const float sx = 0.5f * (relCtrl[2][1] - relCtrl[1][2]);
		const float sy = 0.5f * (relCtrl[0][2] - relCtrl[2][0]);
		const float sz = 0.5f * (relCtrl[1][0] - relCtrl[0][1]);
		const float sinTheta = std::sqrt(sx * sx + sy * sy + sz * sz);
		const float angleRad = (std::isfinite(sinTheta) && std::isfinite(cosTheta))
			? std::atan2(sinTheta, cosTheta)
			: 0.0f;
		m.deltaAngTotalDeg = VRMath::ClampFinite(angleRad * VRMath::kRadToDeg, 0.0f, 180.0f, 0.0f);

		QAngle relAng{};
		VRMath::MatrixAngles(relCtrl, relAng);
		m.deltaPitchDeg = VRMath::WrapAngle180(relAng.x);
		m.deltaYawDeg   = VRMath::WrapAngle180(relAng.y);
		m.deltaRollDeg  = VRMath::WrapAngle180(relAng.z);

		// Exact 50/50 midpoint in physical Right controller space (linear pos + quaternion SLERP 0.5)
		const Quat4 qR = Mat3ToQuat(m.rightPoseInCtrlUnits);
		const Quat4 qL = Mat3ToQuat(m.leftMirroredInRightCtrlUnits);
		const Quat4 qMid = QuatSlerp(qR, qL, 0.5f);
		QuatToMat3(qMid, m.midpointInRightCtrlUnits);
		m.midpointInRightCtrlUnits[0][3] = 0.5f * (m.rightPoseInCtrlUnits[0][3] + m.leftMirroredInRightCtrlUnits[0][3]);
		m.midpointInRightCtrlUnits[1][3] = 0.5f * (m.rightPoseInCtrlUnits[1][3] + m.leftMirroredInRightCtrlUnits[1][3]);
		m.midpointInRightCtrlUnits[2][3] = 0.5f * (m.rightPoseInCtrlUnits[2][3] + m.leftMirroredInRightCtrlUnits[2][3]);

		return m;
	}

	inline void MirrorLeftToRight(
		const Vector& leftPosCm,
		const QAngle& leftAngDeg,
		float vrScale,
		Vector& outRightPosCm,
		QAngle& outRightAngDeg,
		bool usePhoneBareRig = true,
		float bareHandPitchDeg = 0.0f,
		float bareHandYawDeg = 0.0f) noexcept
	{
		const matrix3x4_t mwL = ComputeWristPoseInCtrlUnits(leftPosCm, leftAngDeg, false, vrScale, bareHandPitchDeg, bareHandYawDeg);
		const matrix3x4_t mwRTarget = MirrorLeftPoseToRightPose(mwL, usePhoneBareRig);
		SolveOffsetFromWristPoseInCtrlUnits(mwRTarget, true, vrScale, outRightPosCm, outRightAngDeg, bareHandPitchDeg, bareHandYawDeg);
	}

	inline void MirrorRightToLeft(
		const Vector& rightPosCm,
		const QAngle& rightAngDeg,
		float vrScale,
		Vector& outLeftPosCm,
		QAngle& outLeftAngDeg,
		bool usePhoneBareRig = true,
		float bareHandPitchDeg = 0.0f,
		float bareHandYawDeg = 0.0f) noexcept
	{
		const matrix3x4_t mwR = ComputeWristPoseInCtrlUnits(rightPosCm, rightAngDeg, true, vrScale, bareHandPitchDeg, bareHandYawDeg);
		const matrix3x4_t mwLTarget = MirrorRightPoseToLeftPose(mwR, usePhoneBareRig);
		SolveOffsetFromWristPoseInCtrlUnits(mwLTarget, false, vrScale, outLeftPosCm, outLeftAngDeg, bareHandPitchDeg, bareHandYawDeg);
	}

	inline void SymmetrizeAverage5050(
		const Vector& rightPosCm,
		const QAngle& rightAngDeg,
		const Vector& leftPosCm,
		const QAngle& leftAngDeg,
		float vrScale,
		Vector& outRightPosCm,
		QAngle& outRightAngDeg,
		Vector& outLeftPosCm,
		QAngle& outLeftAngDeg,
		bool usePhoneBareRig = true,
		float bareHandPitchDeg = 0.0f,
		float bareHandYawDeg = 0.0f) noexcept
	{
		const HandSymmetryMetrics m = ComputeHandSymmetryMetrics(
			rightPosCm, rightAngDeg, leftPosCm, leftAngDeg, vrScale,
			usePhoneBareRig, false, bareHandPitchDeg, bareHandYawDeg);
		const matrix3x4_t& midR = m.midpointInRightCtrlUnits;
		const matrix3x4_t  midL = MirrorRightPoseToLeftPose(midR, usePhoneBareRig);
		SolveOffsetFromWristPoseInCtrlUnits(midR, true,  vrScale, outRightPosCm, outRightAngDeg, bareHandPitchDeg, bareHandYawDeg);
		SolveOffsetFromWristPoseInCtrlUnits(midL, false, vrScale, outLeftPosCm,  outLeftAngDeg,  bareHandPitchDeg, bareHandYawDeg);
	}

	inline std::string FormatCm(float cm, bool showSign = false)
	{
		const float safe = std::isfinite(cm) ? cm : 0.0f;
		char buf[32]{};
		std::snprintf(buf, sizeof(buf), showSign ? "%+.2f cm" : "%.2f cm", safe);
		return std::string(buf);
	}

	inline std::string FormatDegrees(float deg, bool showSign = false)
	{
		const float safe = std::isfinite(deg) ? deg : 0.0f;
		char buf[32]{};
		std::snprintf(buf, sizeof(buf), showSign ? "%+.1f\xC2\xB0" : "%.1f\xC2\xB0", safe);
		return std::string(buf);
	}

	// Interactive Studio UI button geometry (shared between GDI+ renderer, OpenVR ray hit-tester & unit tests).
	enum class StudioAction : uint8_t
	{
		None = 0,
		MirrorLToR,
		Symmetrize5050,
		MirrorRToL,
		ToggleControllers,
		Undo,
		ResetTarget,
		SaveAndClose
	};

	struct StudioButton
	{
		StudioAction action;
		float u0; // Normalized left   [0..1]
		float v0; // Normalized top    [0..1] (top-down canvas coordinates)
		float u1; // Normalized right  [0..1]
		float v1; // Normalized bottom [0..1]
		const char* label;
	};

	inline constexpr std::array<StudioButton, 7> kStudioButtons = {{
		{ StudioAction::MirrorLToR,        0.04f, 0.65f, 0.34f, 0.77f, "Mirror L -> R"    },
		{ StudioAction::Symmetrize5050,    0.36f, 0.65f, 0.64f, 0.77f, "Symmetrize 50/50" },
		{ StudioAction::MirrorRToL,        0.66f, 0.65f, 0.96f, 0.77f, "Mirror R -> L"    },
		{ StudioAction::ToggleControllers, 0.04f, 0.80f, 0.31f, 0.93f, "Controllers: ON"  },
		{ StudioAction::Undo,              0.33f, 0.80f, 0.50f, 0.93f, "Undo"             },
		{ StudioAction::ResetTarget,       0.52f, 0.80f, 0.69f, 0.93f, "Reset"            },
		{ StudioAction::SaveAndClose,      0.71f, 0.80f, 0.96f, 0.93f, "Save & Close"     },
	}};

	struct OverlayQuadHit
	{
		Vector hitPoint{};
		float  distance = 0.0f;
		float  u = 0.5f;         // [0..1] left -> right
		float  vTopDown = 0.5f;  // [0..1] top  -> bottom
	};

	// Exact analytic front-face ray-quad intersection in OpenVR tracking space (meters).
	// quadRight = +X (left->right), quadUp = +Y (bottom->top), quadNormal = +Z (facing user).
	inline bool IntersectRayWithOverlayQuad(
		const Vector& rayOrig,
		const Vector& rayDir,
		const Vector& quadCenter,
		const Vector& quadRight,
		const Vector& quadUp,
		const Vector& quadNormal,
		float widthM,
		float heightM,
		OverlayQuadHit& outHit) noexcept
	{
		if (!VRMath::IsFiniteVec(rayOrig) || !VRMath::IsFiniteVec(rayDir) ||
		    !VRMath::IsFiniteVec(quadCenter) || !VRMath::IsFiniteVec(quadRight) ||
		    !VRMath::IsFiniteVec(quadUp) || !VRMath::IsFiniteVec(quadNormal) ||
		    !std::isfinite(widthM) || !std::isfinite(heightM) ||
		    widthM <= 1e-4f || heightM <= 1e-4f)
		{
			return false;
		}
		const float dirLenSq = VRMath::LenSq3(rayDir);
		if (!std::isfinite(dirLenSq) || dirLenSq <= 1e-8f)
			return false;
		const Vector unitDir = rayDir * (1.0f / std::sqrt(dirLenSq));
		const float denom = VRMath::Dot3(unitDir, quadNormal);
		// Ray must travel toward the front face (opposite to quadNormal facing the user).
		if (!std::isfinite(denom) || denom > -1e-4f)
			return false;

		const float t = VRMath::Dot3(quadCenter - rayOrig, quadNormal) / denom;
		if (!std::isfinite(t) || t < 0.02f || t > 5.0f)
			return false;

		const Vector hitPt = rayOrig + (unitDir * t);
		const Vector rel = hitPt - quadCenter;
		const float u = 0.5f + (VRMath::Dot3(rel, quadRight) / widthM);
		const float vTopDown = 0.5f - (VRMath::Dot3(rel, quadUp) / heightM);
		if (!std::isfinite(u) || !std::isfinite(vTopDown) ||
		    u < 0.0f || u > 1.0f || vTopDown < 0.0f || vTopDown > 1.0f)
		{
			return false;
		}

		outHit.hitPoint = hitPt;
		outHit.distance = t;
		outHit.u = u;
		outHit.vTopDown = vTopDown;
		return true;
	}

	inline StudioAction HitTestStudioButton(float uTopDown, float vTopDown) noexcept
	{
		if (!std::isfinite(uTopDown) || !std::isfinite(vTopDown))
			return StudioAction::None;
		for (const StudioButton& b : kStudioButtons)
		{
			if (uTopDown >= b.u0 && uTopDown <= b.u1 && vTopDown >= b.v0 && vTopDown <= b.v1)
				return b.action;
		}
		return StudioAction::None;
	}
}
