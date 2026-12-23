#include "vr_session.h"

#include "../engine/game.h"
#include "../sdk/trace.h"
#include "../gameplay/vr_grab.h"
#include "../hands/vr_hands.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

void VR::ResetRealCrouchBaseline()
{
	m_RealCrouchState = {};
	std::lock_guard<std::mutex> lock(m_ConfigMutex);
	if (m_MeasuredEyeHeightCm >= 90.0f && m_MeasuredEyeHeightCm <= 230.0f)
	{
		m_RealCrouchState.standingHeightM = m_MeasuredEyeHeightCm * 0.01f;
		m_RealCrouchState.hasStandingBaseline = true;
	}
}

void VR::GetPoseData(vr::TrackedDevicePose_t& poseRaw, TrackedDevicePoseData& poseOut)
{
	const vr::HmdMatrix34_t& mat = poseRaw.mDeviceToAbsoluteTracking;
	if (poseRaw.bPoseIsValid && IsFiniteHmdMatrix34(mat))
	{
		Vector pos, vel;
		QAngle ang, angvel;
		pos.x = -mat.m[2][3];
		pos.y = -mat.m[0][3];
		pos.z = mat.m[1][3];

		// Direct gimbal-lock-free Source basis from OpenVR tracking matrix columns (sx=-oz, sy=-ox, sz=oy):
		//   OpenVR -Z (forward) -> ( m[2][2],  m[0][2], -m[1][2])
		//   OpenVR +X (right)   -> (-m[2][0], -m[0][0],  m[1][0])
		//   OpenVR +Y (up)      -> (-m[2][1], -m[0][1],  m[1][1])
		Vector basisFwd  = VRMath::NormalizeSafe(Vector( mat.m[2][2],  mat.m[0][2], -mat.m[1][2]), Vector(1.0f, 0.0f, 0.0f));
		Vector basisUp   = VRMath::NormalizeSafe(Vector(-mat.m[2][1], -mat.m[0][1],  mat.m[1][1]), Vector(0.0f, 0.0f, 1.0f));
		Vector basisRight{};
		CrossProduct(basisFwd, basisUp, basisRight);
		if (VectorLength(basisRight) < 1e-4f)
			basisRight = VRMath::NormalizeSafe(Vector(-mat.m[2][0], -mat.m[0][0], mat.m[1][0]), Vector(0.0f, -1.0f, 0.0f));
		else
			VectorNormalize(basisRight);
		CrossProduct(basisRight, basisFwd, basisUp);
		basisUp = VRMath::NormalizeSafe(basisUp, Vector(0.0f, 0.0f, 1.0f));

		const float sinPitch = std::clamp(mat.m[1][2], -1.0f, 1.0f);
		ang.x = std::asin(sinPitch) * VRMath::kRadToDeg;
		if (std::fabs(sinPitch) < 0.9999f)
		{
			ang.y = std::atan2(mat.m[0][2], mat.m[2][2]) * VRMath::kRadToDeg;
			ang.z = std::atan2(-mat.m[1][0], mat.m[1][1]) * VRMath::kRadToDeg;
		}
		else
		{
			// Gimbal-lock pole (looking straight up/down): derive stable yaw from Right column, roll = 0.
			ang.y = std::atan2(-mat.m[2][0], mat.m[0][0]) * VRMath::kRadToDeg;
			ang.z = 0.0f;
		}

		if (std::isfinite(poseRaw.vVelocity.v[0]) &&
		    std::isfinite(poseRaw.vVelocity.v[1]) &&
		    std::isfinite(poseRaw.vVelocity.v[2]))
		{
			vel.x = -poseRaw.vVelocity.v[2];
			vel.y = -poseRaw.vVelocity.v[0];
			vel.z = poseRaw.vVelocity.v[1];
		}
		else
		{
			vel = Vector(0.0f, 0.0f, 0.0f);
		}

		if (std::isfinite(poseRaw.vAngularVelocity.v[0]) &&
		    std::isfinite(poseRaw.vAngularVelocity.v[1]) &&
		    std::isfinite(poseRaw.vAngularVelocity.v[2]))
		{
			angvel.x = -poseRaw.vAngularVelocity.v[2] * VRMath::kRadToDeg;
			angvel.y = -poseRaw.vAngularVelocity.v[0] * VRMath::kRadToDeg;
			angvel.z = poseRaw.vAngularVelocity.v[1] * VRMath::kRadToDeg;
		}
		else
		{
			angvel = QAngle(0.0f, 0.0f, 0.0f);
		}

		if (VRMath::IsFiniteVec(pos) &&
		    std::isfinite(ang.x) && std::isfinite(ang.y) && std::isfinite(ang.z) &&
		    VRMath::IsFiniteVec(basisFwd) && VRMath::IsFiniteVec(basisRight) && VRMath::IsFiniteVec(basisUp))
		{
			poseOut.TrackedDevicePos = pos;
			poseOut.TrackedDeviceVel = vel;
			poseOut.TrackedDeviceAng = ang;
			poseOut.TrackedDeviceAngVel = angvel;
			poseOut.TrackedDeviceFwd = basisFwd;
			poseOut.TrackedDeviceRight = basisRight;
			poseOut.TrackedDeviceUp = basisUp;
			poseOut.HasValidBasis = true;
			return;
		}
	}

	poseOut.TrackedDeviceVel = Vector(0.0f, 0.0f, 0.0f);
	poseOut.TrackedDeviceAngVel = QAngle(0.0f, 0.0f, 0.0f);
}

void VR::GetPoses()
{
	vr::TrackedDevicePose_t hmdPose = m_Poses[vr::k_unTrackedDeviceIndex_Hmd];
	GetPoseData(hmdPose, m_HmdPose);

	if (m_LeftControllerIndex < vr::k_unMaxTrackedDeviceCount)
		GetPoseData(m_Poses[m_LeftControllerIndex], m_LeftControllerPose);

	if (m_RightControllerIndex < vr::k_unMaxTrackedDeviceCount)
		GetPoseData(m_Poses[m_RightControllerIndex], m_RightControllerPose);
}

void VR::UpdatePredictedPoses()
{
	if (!m_System)
		return;

	static float s_FrameDuration = 1.0f / 90.0f;
	static float s_VsyncToPhotons = 0.0f;
	static bool  s_HasTimingQuery = false;
	static auto  s_LastTimingQuery = std::chrono::steady_clock::time_point{};
	const auto now = std::chrono::steady_clock::now();
	if (!s_HasTimingQuery || std::chrono::duration<float>(now - s_LastTimingQuery).count() > 5.0f)
	{
		s_HasTimingQuery = true;
		s_LastTimingQuery = now;
		const float freq = m_System->GetFloatTrackedDeviceProperty(
			vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_DisplayFrequency_Float);
		if (freq > 20.0f && freq < 1000.0f)
			s_FrameDuration = 1.0f / freq;
		const float v2p = m_System->GetFloatTrackedDeviceProperty(
			vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_SecondsFromVsyncToPhotons_Float);
		if (v2p >= 0.0f && v2p < 0.1f)
			s_VsyncToPhotons = v2p;
	}

	const float predicted = VRMath::ComputeSmoothPosePredictionSec(s_FrameDuration, s_VsyncToPhotons);

	vr::ETrackingUniverseOrigin origin = vr::TrackingUniverseStanding;
	if (vr::IVRCompositor* comp = vr::VRCompositor())
		origin = comp->GetTrackingSpace();
	m_System->GetDeviceToAbsoluteTrackingPose(origin, predicted, m_Poses, vr::k_unMaxTrackedDeviceCount);
}

void VR::GetViewParameters()
{
	if (!m_System)
		return;

	const vr::HmdMatrix34_t eyeToHeadLeft = m_System->GetEyeToHeadTransform(vr::Eye_Left);
	const vr::HmdMatrix34_t eyeToHeadRight = m_System->GetEyeToHeadTransform(vr::Eye_Right);
	if (!IsFiniteHmdMatrix34(eyeToHeadLeft) || !IsFiniteHmdMatrix34(eyeToHeadRight))
		return;

	m_EyeToHeadTransformPosLeft.x = eyeToHeadLeft.m[0][3];
	m_EyeToHeadTransformPosLeft.y = eyeToHeadLeft.m[1][3];
	m_EyeToHeadTransformPosLeft.z = eyeToHeadLeft.m[2][3];

	m_EyeToHeadTransformPosRight.x = eyeToHeadRight.m[0][3];
	m_EyeToHeadTransformPosRight.y = eyeToHeadRight.m[1][3];
	m_EyeToHeadTransformPosRight.z = eyeToHeadRight.m[2][3];
}

void VR::UpdateHMDAngles()
{
	QAngle hmdAngLocal = m_HmdPose.TrackedDeviceAng;
	hmdAngLocal.x += m_RotationOffset.x;
	hmdAngLocal.y += m_RotationOffset.y;
	hmdAngLocal.z += m_RotationOffset.z;

	QAngle::AngleVectors(hmdAngLocal, &m_HmdForward, &m_HmdRight, &m_HmdUp);
	hmdAngLocal.Normalize();
	m_HmdAngAbs = hmdAngLocal;
}

void VR::ResetPosition()
{
	m_Center = m_HmdPose.TrackedDevicePos;
	m_RoomscaleCmdActive = false;
	m_BeltAnchorRef = {};
	if (m_In3DViewControlMenu)
		m_RotationOffset.y = VRMath::WrapAngle180(m_MenuAnchorYaw - m_HmdPose.TrackedDeviceAng.y);
	UpdateTracking();
}

void VR::ApplyAutoRecenter(bool setYaw, float targetYaw)
{
	m_Center = m_HmdPose.TrackedDevicePos;
	m_BeltAnchorRef = {};
	if (setYaw)
		m_RotationOffset.y = VRMath::WrapAngle180(targetYaw - m_HmdPose.TrackedDeviceAng.y);
	UpdateTracking();
}

void VR::UpdateTracking()
{
	GetPoses();

	auto computeControllerSpeedMps = [&](vr::TrackedDeviceIndex_t devIdx, int slot) -> float {
		struct SpeedFallbackState
		{
			bool hasPrev = false;
			Vector prevPosMeters{ 0.0f, 0.0f, 0.0f };
			std::chrono::steady_clock::time_point prevTime{};
			float cachedFallbackSpeed = 0.0f;
		};
		static SpeedFallbackState s_Fallback[2]{};
		SpeedFallbackState& st = s_Fallback[slot];

		if (devIdx >= vr::k_unMaxTrackedDeviceCount)
		{
			st.hasPrev = false;
			st.cachedFallbackSpeed = 0.0f;
			return 0.0f;
		}

		const vr::TrackedDevicePose_t& rawPose = m_Poses[devIdx];
		if (!rawPose.bPoseIsValid)
		{
			st.hasPrev = false;
			st.cachedFallbackSpeed = 0.0f;
			return 0.0f;
		}

		const auto now = std::chrono::steady_clock::now();
		const Vector curPosMeters(
			rawPose.mDeviceToAbsoluteTracking.m[0][3],
			rawPose.mDeviceToAbsoluteTracking.m[1][3],
			rawPose.mDeviceToAbsoluteTracking.m[2][3]);

		float fallbackSpeed = st.cachedFallbackSpeed;
		if (st.hasPrev)
		{
			const float dt = std::chrono::duration<float>(now - st.prevTime).count();
			if (dt >= 0.002f)
			{
				if (dt <= 0.25f &&
					std::isfinite(curPosMeters.x) && std::isfinite(curPosMeters.y) && std::isfinite(curPosMeters.z))
				{
					const float dx = curPosMeters.x - st.prevPosMeters.x;
					const float dy = curPosMeters.y - st.prevPosMeters.y;
					const float dz = curPosMeters.z - st.prevPosMeters.z;
					const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
					fallbackSpeed = (dist <= 1.0f) ? (dist / dt) : 0.0f;
				}
				else
				{
					fallbackSpeed = 0.0f;
				}
				st.prevPosMeters = curPosMeters;
				st.prevTime = now;
				st.cachedFallbackSpeed = fallbackSpeed;
			}
		}
		else if (std::isfinite(curPosMeters.x) && std::isfinite(curPosMeters.y) && std::isfinite(curPosMeters.z))
		{
			st.prevPosMeters = curPosMeters;
			st.prevTime = now;
			st.cachedFallbackSpeed = 0.0f;
			st.hasPrev = true;
			fallbackSpeed = 0.0f;
		}

		const float vx = rawPose.vVelocity.v[0];
		const float vy = rawPose.vVelocity.v[1];
		const float vz = rawPose.vVelocity.v[2];
		if (std::isfinite(vx) && std::isfinite(vy) && std::isfinite(vz))
		{
			const float velSpeed = std::sqrt(vx * vx + vy * vy + vz * vz);
			if (velSpeed > 1e-4f)
				return std::clamp(velSpeed, 0.0f, 25.0f);
		}
		return std::clamp(fallbackSpeed, 0.0f, 25.0f);
	};

	m_LeftHandSpeedMps = computeControllerSpeedMps(m_LeftControllerIndex, 0);
	m_RightHandSpeedMps = computeControllerSpeedMps(m_RightControllerIndex, 1);

	const Vector hmdPosLocal = m_HmdPose.TrackedDevicePos;
	const Vector hmdPosCentered = hmdPosLocal - m_Center;

	Vector hmdPosCorrected = hmdPosCentered;
	VectorPivotXY(hmdPosCorrected, { 0, 0, 0 }, m_RotationOffset.y);

	UpdateHMDAngles();
	m_HmdPosRelative = hmdPosCorrected * m_VRScale;

	if (!m_IsCalibrating)
	{
		const float beltCmUnits = 0.01f * GetSafeVRScale();
		(void)VRCalibration::ComputeBeltReferenceWorldZ(
			m_BeltAnchorRef,
			m_SetupOrigin.z,
			m_SetupOrigin + m_HmdPosRelative,
			m_HmdForward,
			m_HmdUp,
			VRMath::WrapAngle180(m_HmdAngAbs.x),
			beltCmUnits,
			true);
	}

	// F3: Update physical crouch detector from HMD height above floor.
	const bool hmdValid = m_Poses[vr::k_unTrackedDeviceIndex_Hmd].bPoseIsValid &&
	                      IsFiniteHmdMatrix34(m_Poses[vr::k_unTrackedDeviceIndex_Hmd].mDeviceToAbsoluteTracking);
	VRMath::UpdateRealCrouch(
		m_RealCrouchState,
		hmdPosLocal.z,
		hmdValid,
		m_RealCrouchDropCm,
		m_RealCrouchHysteresisCm,
		m_RealCrouch && !m_In3DViewControlMenu && !m_InGameViewEntity && !m_InGameComputerActive);

	static bool s_HasViewParams = false;
	static unsigned long long s_LastViewParamsMs = 0ULL;
	const unsigned long long viewParamsNowMs = GetTickCount64();
	if (!s_HasViewParams || (viewParamsNowMs - s_LastViewParamsMs) >= 250ULL)
	{
		GetViewParameters();
		s_HasViewParams = true;
		s_LastViewParamsMs = viewParamsNowMs;
	}
	m_Ipd  = VRMath::ClampFinite(m_EyeToHeadTransformPosRight.x - m_EyeToHeadTransformPosLeft.x, 0.045f, 0.085f, 0.064f);
	m_EyeZ = VRMath::ClampFinite(m_EyeToHeadTransformPosRight.z, -0.05f, 0.05f, 0.0f);

	const Vector leftControllerPosLocal = m_LeftControllerPose.TrackedDevicePos;
	const Vector rightControllerPosLocal = m_RightControllerPose.TrackedDevicePos;

	Vector hmdToLeftController = leftControllerPosLocal - hmdPosLocal;
	VectorPivotXY(hmdToLeftController, { 0, 0, 0 }, m_RotationOffset.y);
	const Vector rawLeftPosRel = hmdToLeftController * m_VRScale;

	Vector hmdToController = rightControllerPosLocal - hmdPosLocal;
	VectorPivotXY(hmdToController, { 0, 0, 0 }, m_RotationOffset.y);
	const Vector rawRightPosRel = hmdToController * m_VRScale;

	auto buildControllerBasis = [&](const TrackedDevicePoseData& pose, Vector& outFwd, Vector& outRight, Vector& outUp) {
		if (pose.HasValidBasis && std::fabs(m_RotationOffset.x) < 1e-4f && std::fabs(m_RotationOffset.z) < 1e-4f)
		{
			outFwd   = pose.TrackedDeviceFwd;
			outRight = pose.TrackedDeviceRight;
			outUp    = pose.TrackedDeviceUp;
			VectorPivotXY(outFwd,   { 0.0f, 0.0f, 0.0f }, m_RotationOffset.y);
			VectorPivotXY(outRight, { 0.0f, 0.0f, 0.0f }, m_RotationOffset.y);
			VectorPivotXY(outUp,    { 0.0f, 0.0f, 0.0f }, m_RotationOffset.y);
		}
		else
		{
			QAngle ang = pose.TrackedDeviceAng;
			ang.x += m_RotationOffset.x;
			ang.y += m_RotationOffset.y;
			ang.z += m_RotationOffset.z;
			QAngle::AngleVectors(ang, &outFwd, &outRight, &outUp);
		}
	};
	buildControllerBasis(m_LeftControllerPose,  m_LeftControllerForward,  m_LeftControllerRight,  m_LeftControllerUp);
	buildControllerBasis(m_RightControllerPose, m_RightControllerForward, m_RightControllerRight, m_RightControllerUp);

	constexpr float basePitchOffset = VRMath::kBasePitchOffsetDeg;

	const Vector baseLeftFwd   = VectorRotate(m_LeftControllerForward, m_LeftControllerRight, basePitchOffset);
	const Vector baseLeftUp    = VectorRotate(m_LeftControllerUp, m_LeftControllerRight, basePitchOffset);
	const Vector baseLeftRight = m_LeftControllerRight;

	const Vector baseRightFwd   = VectorRotate(m_RightControllerForward, m_RightControllerRight, basePitchOffset);
	const Vector baseRightUp    = VectorRotate(m_RightControllerUp, m_RightControllerRight, basePitchOffset);
	const Vector baseRightRight = m_RightControllerRight;

	m_LeftPointerPosRel  = rawLeftPosRel;
	m_RightPointerPosRel = rawRightPosRel;
	m_LeftPointerFwd     = baseLeftFwd;
	m_LeftPointerRight   = baseLeftRight;
	m_LeftPointerUp      = baseLeftUp;
	m_RightPointerFwd    = baseRightFwd;
	m_RightPointerRight  = baseRightRight;
	m_RightPointerUp     = baseRightUp;

	const float cmToUnits = 0.01f * m_VRScale;

	auto applyHandOffset = [&](const Vector& rawPosRel, const Vector& bFwd, const Vector& bRight, const Vector& bUp,
	                           const Vector& posOffsetCm, const QAngle& angOffsetDeg, bool mirrorSagittal,
	                           Vector& outPosRel, Vector& outFwd, Vector& outRight, Vector& outUp) {
		const Vector effPosCm = mirrorSagittal
			? Vector(posOffsetCm.x, -posOffsetCm.y, posOffsetCm.z)
			: posOffsetCm;
		const QAngle effAngDeg = mirrorSagittal
			? QAngle(angOffsetDeg.x, -angOffsetDeg.y, -angOffsetDeg.z)
			: angOffsetDeg;

		outPosRel = rawPosRel + (bFwd   * (effPosCm.x * cmToUnits))
		                      + (bRight * (effPosCm.y * cmToUnits))
		                      + (bUp    * (effPosCm.z * cmToUnits));

		matrix3x4_t rot;
		VRMath::AngleMatrix(effAngDeg, rot);

		const Vector bLeft = bRight * -1.0f;
		outFwd            = (bFwd * rot[0][0]) + (bLeft * rot[1][0]) + (bUp * rot[2][0]);
		const Vector outL = (bFwd * rot[0][1]) + (bLeft * rot[1][1]) + (bUp * rot[2][1]);
		outRight          = outL * -1.0f;
		outUp             = (bFwd * rot[0][2]) + (bLeft * rot[1][2]) + (bUp * rot[2][2]);
	};

	auto extractHandOffset = [&](const Vector& rawPosRel, const Vector& bFwd, const Vector& bRight, const Vector& bUp,
	                             const Vector& lockedPosRel, const Vector& lockedFwd, const Vector& lockedRight, const Vector& lockedUp,
	                             bool mirrorSagittal, Vector& outPosOffsetCm, QAngle& outAngOffsetDeg) {
		const Vector deltaPos = lockedPosRel - rawPosRel;
		outPosOffsetCm.x = DotProduct(deltaPos, bFwd) / cmToUnits;
		outPosOffsetCm.y = DotProduct(deltaPos, bRight) / cmToUnits;
		outPosOffsetCm.z = DotProduct(deltaPos, bUp) / cmToUnits;

		const Vector bLeft      = bRight * -1.0f;
		const Vector lockedLeft = lockedRight * -1.0f;

		matrix3x4_t rot{};
		rot[0][0] = DotProduct(lockedFwd,  bFwd);
		rot[1][0] = DotProduct(lockedFwd,  bLeft);
		rot[2][0] = DotProduct(lockedFwd,  bUp);

		rot[0][1] = DotProduct(lockedLeft, bFwd);
		rot[1][1] = DotProduct(lockedLeft, bLeft);
		rot[2][1] = DotProduct(lockedLeft, bUp);

		rot[0][2] = DotProduct(lockedUp,   bFwd);
		rot[1][2] = DotProduct(lockedUp,   bLeft);
		rot[2][2] = DotProduct(lockedUp,   bUp);

		VRMath::MatrixAngles(rot, &outAngOffsetDeg.x);
		if (mirrorSagittal)
		{
			outPosOffsetCm.y  = -outPosOffsetCm.y;
			outAngOffsetDeg.y = -outAngOffsetDeg.y;
			outAngOffsetDeg.z = -outAngOffsetDeg.z;
		}
	};

	{
		std::lock_guard<std::mutex> configLock(m_ConfigMutex);

		const bool mirrorLeftHanded = m_LeftHanded;
		Vector& leftBasePosOff  = m_LeftHanded ? m_RightHandPosOffset : m_LeftHandPosOffset;
		QAngle& leftBaseAngOff  = m_LeftHanded ? m_RightHandAngOffset : m_LeftHandAngOffset;
		bool&   leftHasBasePos  = m_LeftHanded ? m_HasRightHandPosCalibration : m_HasLeftHandPosCalibration;
		bool&   leftHasBaseAng  = m_LeftHanded ? m_HasRightHandAngCalibration : m_HasLeftHandAngCalibration;

		Vector& rightBasePosOff = m_LeftHanded ? m_LeftHandPosOffset  : m_RightHandPosOffset;
		QAngle& rightBaseAngOff = m_LeftHanded ? m_LeftHandAngOffset  : m_RightHandAngOffset;
		bool&   rightHasBasePos = m_LeftHanded ? m_HasLeftHandPosCalibration : m_HasRightHandPosCalibration;
		bool&   rightHasBaseAng = m_LeftHanded ? m_HasLeftHandAngCalibration : m_HasRightHandAngCalibration;

		auto getActiveTarget = [&](bool isPhysicalLeft) -> HandCalibrationTarget {
			const bool isPrimary = m_LeftHanded ? isPhysicalLeft : !isPhysicalLeft;
			if (isPrimary)
			{
				if (m_PhoneEquipped)
					return HandCalibrationTarget::Phone;
				if (!m_RightHandEmpty)
					return HandCalibrationTarget::Camera;
				return HandCalibrationTarget::BareHand;
			}
			if (m_FlashlightEquipped)
				return m_FlashlightOverhandGrip
					? HandCalibrationTarget::FlashlightOverhand
					: HandCalibrationTarget::Flashlight;
			return HandCalibrationTarget::BareHand;
		};

		struct ToolOffsetSlot
		{
			Vector* pos = nullptr;
			QAngle* ang = nullptr;
			bool*   hasPos = nullptr;
			bool*   hasAng = nullptr;
		};

		auto getToolSlot = [&](HandCalibrationTarget target) -> ToolOffsetSlot {
			switch (target)
			{
			case HandCalibrationTarget::Camera:
				return { &m_CameraPosOffset, &m_CameraAngOffset, &m_HasCameraPosCalibration, &m_HasCameraAngCalibration };
			case HandCalibrationTarget::Flashlight:
				return { &m_FlashlightPosOffset, &m_FlashlightAngOffset, &m_HasFlashlightPosCalibration, &m_HasFlashlightAngCalibration };
			case HandCalibrationTarget::FlashlightOverhand:
				return { &m_FlashlightOverhandPosOffset, &m_FlashlightOverhandAngOffset, &m_HasFlashlightOverhandPosCalibration, &m_HasFlashlightOverhandAngCalibration };
			case HandCalibrationTarget::Phone:
				return { &m_PhonePosOffset, &m_PhoneAngOffset, &m_HasPhonePosCalibration, &m_HasPhoneAngCalibration };
			case HandCalibrationTarget::BareHand:
			default:
				return {};
			}
		};

		auto updateHandTransform = [&](bool isPhysicalLeft,
		                               const Vector& rawPosRel, const Vector& baseFwd, const Vector& baseRight, const Vector& baseUp,
		                               Vector& basePosOff, QAngle& baseAngOff, bool& hasBasePos, bool& hasBaseAng,
		                               bool isCalibrating, bool calModeActive, bool& calPoseLocked, HandCalibrationTarget& calTarget,
		                               Vector& lockedPosRel, Vector& lockedFwd, Vector& lockedRight, Vector& lockedUp,
		                               Vector& outPosRel, Vector& outFwd, Vector& outRight, Vector& outUp) {
			const HandCalibrationTarget liveTarget = getActiveTarget(isPhysicalLeft);

			if (isCalibrating)
			{
				if (!calPoseLocked)
				{
					calTarget = liveTarget;
					Vector handPos{}, handFwd{}, handRight{}, handUp{};
					applyHandOffset(rawPosRel, baseFwd, baseRight, baseUp,
						basePosOff, baseAngOff, mirrorLeftHanded,
						handPos, handFwd, handRight, handUp);
					const ToolOffsetSlot slot = getToolSlot(calTarget);
					if (slot.pos && slot.ang)
					{
						applyHandOffset(handPos, handFwd, handRight, handUp,
							*slot.pos, *slot.ang, mirrorLeftHanded,
							lockedPosRel, lockedFwd, lockedRight, lockedUp);
					}
					else
					{
						lockedPosRel = handPos;
						lockedFwd    = handFwd;
						lockedRight  = handRight;
						lockedUp     = handUp;
					}
					calPoseLocked = true;
				}

				const ToolOffsetSlot slot = getToolSlot(calTarget);
				if (slot.pos && slot.ang)
				{
					// Extract relative tool delta in the calibrated base-hand frame (T_eff = T_baseHand * T_toolDelta).
					Vector handPos{}, handFwd{}, handRight{}, handUp{};
					applyHandOffset(rawPosRel, baseFwd, baseRight, baseUp,
						basePosOff, baseAngOff, mirrorLeftHanded,
						handPos, handFwd, handRight, handUp);
					extractHandOffset(handPos, handFwd, handRight, handUp,
						lockedPosRel, lockedFwd, lockedRight, lockedUp,
						mirrorLeftHanded, *slot.pos, *slot.ang);
					*slot.hasPos = true;
					*slot.hasAng = true;
				}
				else
				{
					extractHandOffset(rawPosRel, baseFwd, baseRight, baseUp,
						lockedPosRel, lockedFwd, lockedRight, lockedUp,
						mirrorLeftHanded, basePosOff, baseAngOff);
					hasBasePos = true;
					hasBaseAng = true;
				}

				outPosRel = lockedPosRel;
				outFwd    = lockedFwd;
				outRight  = lockedRight;
				outUp     = lockedUp;
			}
			else
			{
				calPoseLocked = false;
				if (!calModeActive)
					calTarget = HandCalibrationTarget::BareHand;

				Vector handPos{}, handFwd{}, handRight{}, handUp{};
				applyHandOffset(rawPosRel, baseFwd, baseRight, baseUp,
					basePosOff, baseAngOff, mirrorLeftHanded,
					handPos, handFwd, handRight, handUp);

				const ToolOffsetSlot slot = getToolSlot(liveTarget);
				if (slot.pos && slot.ang)
				{
					applyHandOffset(handPos, handFwd, handRight, handUp,
						*slot.pos, *slot.ang, mirrorLeftHanded,
						outPosRel, outFwd, outRight, outUp);
				}
				else
				{
					outPosRel = handPos;
					outFwd    = handFwd;
					outRight  = handRight;
					outUp     = handUp;
				}
			}
		};

		updateHandTransform(true,
			rawLeftPosRel, baseLeftFwd, baseLeftRight, baseLeftUp,
			leftBasePosOff, leftBaseAngOff, leftHasBasePos, leftHasBaseAng,
			m_CalibratingLeft, m_CalibrationInput.calModeLeft, m_CalLeftPoseLocked, m_CalLeftTarget,
			m_CalLeftLockedPosRel, m_CalLeftLockedFwd, m_CalLeftLockedRight, m_CalLeftLockedUp,
			m_LeftControllerPosRel, m_LeftControllerForward, m_LeftControllerRight, m_LeftControllerUp);

		updateHandTransform(false,
			rawRightPosRel, baseRightFwd, baseRightRight, baseRightUp,
			rightBasePosOff, rightBaseAngOff, rightHasBasePos, rightHasBaseAng,
			m_CalibratingRight, m_CalibrationInput.calModeRight, m_CalRightPoseLocked, m_CalRightTarget,
			m_CalRightLockedPosRel, m_CalRightLockedFwd, m_CalRightLockedRight, m_CalRightLockedUp,
			m_RightControllerPosRel, m_RightControllerForward, m_RightControllerRight, m_RightControllerUp);

		QAngle::VectorAngles(m_LeftControllerForward, m_LeftControllerUp, m_LeftControllerAngAbs);
		m_LeftControllerAngAbs.Normalize();
		QAngle::VectorAngles(m_RightControllerForward, m_RightControllerUp, m_RightControllerAngAbs);
		m_RightControllerAngAbs.Normalize();
	}

	VRGrab::RecordHandTrackingVelocity(this);
}

QAngle VR::GetLeftControllerAbsAngle()
{
	return m_LeftControllerAngAbs;
}

QAngle& VR::GetLeftControllerAbsAngleConst()
{
	return m_LeftControllerAngAbs;
}

Vector VR::GetLeftControllerAbsPos(Vector /*eyePosition*/)
{
	return m_SetupOrigin + m_LeftControllerPosRel + m_HmdPosRelative;
}

QAngle VR::GetRightControllerAbsAngle()
{
	return m_RightControllerAngAbs;
}

QAngle& VR::GetRightControllerAbsAngleConst()
{
	return m_RightControllerAngAbs;
}

Vector VR::GetRightControllerAbsPos(Vector /*eyePosition*/)
{
	return m_SetupOrigin + m_RightControllerPosRel + m_HmdPosRelative;
}

Vector VR::GetLeftPointerAbsPos()
{
	return m_SetupOrigin + m_LeftPointerPosRel + m_HmdPosRelative;
}

Vector VR::GetRightPointerAbsPos()
{
	return m_SetupOrigin + m_RightPointerPosRel + m_HmdPosRelative;
}

Vector VR::GetViewAngle()
{
	return Vector(m_HmdAngAbs.x, m_HmdAngAbs.y, m_HmdAngAbs.z);
}

Vector VR::GetViewOrigin(Vector setupOrigin)
{
	const Vector center = setupOrigin + m_HmdPosRelative;
	return center + (m_HmdForward * -(m_EyeZ * m_VRScale));
}

Vector VR::GetViewOriginLeft(Vector setupOrigin)
{
	Vector viewOriginLeft = GetViewOrigin(setupOrigin);
	viewOriginLeft -= m_HmdRight * ((m_Ipd * m_IpdScale * m_VRScale) / 2.0f);
	return viewOriginLeft;
}

Vector VR::GetViewOriginRight(Vector setupOrigin)
{
	Vector viewOriginRight = GetViewOrigin(setupOrigin);
	viewOriginRight += m_HmdRight * ((m_Ipd * m_IpdScale * m_VRScale) / 2.0f);
	return viewOriginRight;
}

void VR::RecomputeEffectiveBeltHeight()
{
	constexpr float kDefaultBeltDropCm   = 82.0f;
	constexpr float kEyeHeightRatio      = 0.936f;
	constexpr float kBeltAboveInseamCm   = 1.5f;
	constexpr float kBeltDropHeightRatio = 0.480f;

	float eff = kDefaultBeltDropCm;
	if (!m_BeltHeightOffsetAuto && m_BeltHeightOffsetCm > 0.0f)
	{
		eff = m_BeltHeightOffsetCm;
	}
	else if (m_PlayerHeightCm > 0.0f && m_PlayerInseamCm > 0.0f)
	{
		const float eyeCm = (m_MeasuredEyeHeightCm > 80.0f &&
		                     std::fabs((m_MeasuredEyeHeightCm / kEyeHeightRatio) - m_PlayerHeightCm) < 1.5f)
			? m_MeasuredEyeHeightCm
			: (m_PlayerHeightCm * kEyeHeightRatio);
		eff = eyeCm - (m_PlayerInseamCm + kBeltAboveInseamCm);
	}
	else if (m_PlayerHeightCm > 0.0f)
	{
		eff = m_PlayerHeightCm * kBeltDropHeightRatio;
	}
	else if (m_PlayerInseamCm > 0.0f)
	{
		const float estEyeCm = (m_MeasuredEyeHeightCm >= 90.0f && m_MeasuredEyeHeightCm <= 230.0f)
			? m_MeasuredEyeHeightCm
			: (m_PlayerInseamCm * 1.99f);
		eff = estEyeCm - (m_PlayerInseamCm + kBeltAboveInseamCm);
	}

	eff = std::clamp(eff, 10.0f, 130.0f);
	m_EffectiveBeltHeightOffsetCm.store(eff, std::memory_order_release);
}

bool VR::MeasureStandingPlayerHeight()
{
	vr::TrackedDevicePose_t standingPose = m_Poses[vr::k_unTrackedDeviceIndex_Hmd];
	if (m_System)
	{
		vr::TrackedDevicePose_t queried{};
		m_System->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0.0f, &queried, 1);
		if (queried.bPoseIsValid)
			standingPose = queried;
	}
	if (!standingPose.bPoseIsValid)
		return false;

	const float eyeHeightM = standingPose.mDeviceToAbsoluteTracking.m[1][3];
	if (!std::isfinite(eyeHeightM) || eyeHeightM < 0.90f || eyeHeightM > 2.30f)
		return false;

	const float measuredEyeCm = eyeHeightM * 100.0f;
	const float estimatedHeightCm = std::clamp(std::round((measuredEyeCm / 0.936f) * 2.0f) * 0.5f, 100.0f, 240.0f);

	{
		std::lock_guard<std::mutex> lock(m_ConfigMutex);
		m_MeasuredEyeHeightCm = measuredEyeCm;
		m_PlayerHeightCm = estimatedHeightCm;
		m_BeltHeightOffsetAuto = true;
		m_BeltHeightOffsetCm = 0.0f;
		m_RealCrouchState.standingHeightM = eyeHeightM;
		m_RealCrouchState.hasStandingBaseline = true;
		RecomputeEffectiveBeltHeight();
	}

	m_MeasureHeightRequested.store(false, std::memory_order_release);
	const bool saved = SaveConfigFile();
	if (saved)
	{
		TriggerHapticPulseOnHand(true, 3000, 0.85f);
		TriggerHapticPulseOnHand(false, 3000, 0.85f);
	}
	return saved;
}

bool VR::CalibrateBeltHeightFromControllers()
{
	bool haveBeltDrop = false;
	float beltDropCm = 0.0f;
	const float cmUnits = 0.01f * GetSafeVRScale();
	if (cmUnits > 1e-4f)
	{
		const Vector hmdCenter = m_SetupOrigin + m_HmdPosRelative;
		const float beltRefWorldZ = VRCalibration::ComputeBeltReferenceWorldZ(
			m_BeltAnchorRef,
			m_SetupOrigin.z,
			hmdCenter,
			m_HmdForward,
			m_HmdUp,
			VRMath::WrapAngle180(m_HmdAngAbs.x),
			cmUnits,
			false);

		auto isControllerPoseLive = [&](bool isLeft) -> bool {
			vr::TrackedDeviceIndex_t ctrlIdx = isLeft ? m_LeftControllerIndex : m_RightControllerIndex;
			if (ctrlIdx >= vr::k_unMaxTrackedDeviceCount && m_System)
			{
				const vr::TrackedDeviceIndex_t roleIdx = m_System->GetTrackedDeviceIndexForControllerRole(
					isLeft ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
				if (roleIdx < vr::k_unMaxTrackedDeviceCount)
					ctrlIdx = roleIdx;
			}
			if (ctrlIdx >= vr::k_unMaxTrackedDeviceCount)
				return false;
			const vr::TrackedDevicePose_t& pose = m_Poses[ctrlIdx];
			return pose.bPoseIsValid && IsFiniteHmdMatrix34(pose.mDeviceToAbsoluteTracking);
		};

		VRHandGripPose leftGrip{};
		VRHandGripPose rightGrip{};
		const bool hasLeft =
			isControllerPoseLive(true) &&
			VRHands::ComputeHandGripPose(this, true, m_SetupOrigin, leftGrip, false) && leftGrip.valid;
		const bool hasRight =
			isControllerPoseLive(false) &&
			VRHands::ComputeHandGripPose(this, false, m_SetupOrigin, rightGrip, false) && rightGrip.valid;

		const float leftGrabZ  = hasLeft  ? (0.5f * (leftGrip.palmSkinWorldPos.z  + leftGrip.pinchWorldPos.z))  : 0.0f;
		const float rightGrabZ = hasRight ? (0.5f * (rightGrip.palmSkinWorldPos.z + rightGrip.pinchWorldPos.z)) : 0.0f;

		haveBeltDrop = VRCalibration::ComputeCalibratedBeltDropCm(
			beltRefWorldZ, hasLeft, leftGrabZ, hasRight, rightGrabZ, cmUnits, beltDropCm);
	}

	if (!haveBeltDrop)
	{
		vr::TrackedDevicePose_t standingPoses[vr::k_unMaxTrackedDeviceCount]{};
		bool haveStandingQuery = false;
		if (m_System)
		{
			m_System->GetDeviceToAbsoluteTrackingPose(
				vr::TrackingUniverseStanding, 0.0f, standingPoses, vr::k_unMaxTrackedDeviceCount);
			haveStandingQuery = standingPoses[vr::k_unTrackedDeviceIndex_Hmd].bPoseIsValid;
		}

		const vr::TrackedDevicePose_t& hmdPose = haveStandingQuery
			? standingPoses[vr::k_unTrackedDeviceIndex_Hmd]
			: m_Poses[vr::k_unTrackedDeviceIndex_Hmd];

		if (hmdPose.bPoseIsValid)
		{
			auto queryRawCtrlY = [&](bool isLeft, float& outY) -> bool {
				vr::TrackedDeviceIndex_t ctrlIdx = isLeft ? m_LeftControllerIndex : m_RightControllerIndex;
				if (m_System)
				{
					const vr::TrackedDeviceIndex_t roleIdx = m_System->GetTrackedDeviceIndexForControllerRole(
						isLeft ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
					if (roleIdx < vr::k_unMaxTrackedDeviceCount)
						ctrlIdx = roleIdx;
				}
				if (ctrlIdx >= vr::k_unMaxTrackedDeviceCount)
					return false;
				const vr::TrackedDevicePose_t& ctrlPose = haveStandingQuery
					? standingPoses[ctrlIdx]
					: m_Poses[ctrlIdx];
				if (!ctrlPose.bPoseIsValid)
					return false;
				outY = ctrlPose.mDeviceToAbsoluteTracking.m[1][3];
				return std::isfinite(outY);
			};

			const float hmdY = hmdPose.mDeviceToAbsoluteTracking.m[1][3];
			float leftRawY = 0.0f;
			float rightRawY = 0.0f;
			const bool hasLeftRaw  = queryRawCtrlY(true, leftRawY);
			const bool hasRightRaw = queryRawCtrlY(false, rightRawY);

			haveBeltDrop = VRCalibration::ComputeCalibratedBeltDropCm(
				hmdY, hasLeftRaw, leftRawY, hasRightRaw, rightRawY, 0.01f, beltDropCm);
		}
	}

	if (!haveBeltDrop)
		return false;

	{
		std::lock_guard<std::mutex> lock(m_ConfigMutex);
		m_BeltHeightOffsetAuto = false;
		m_BeltHeightOffsetCm = beltDropCm;
		RecomputeEffectiveBeltHeight();
	}
	const bool saved = SaveConfigFile();
	if (saved)
	{
		TriggerHapticPulseOnHand(true, 3500, 0.85f);
		TriggerHapticPulseOnHand(false, 3500, 0.85f);
	}
	return saved;
}
