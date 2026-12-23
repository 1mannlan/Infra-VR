#include "vr_session.h"

#include "../core/config.h"
#include "../core/log.h"
#include "../engine/game.h"
#include "../hands/vr_hands.h"
#include "../render/calibration_overlay.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <unordered_map>

namespace VRInputInternal
{
	void ReleaseAllHeldCommands(VR* vr);
	void ResetCalibrationRuntimeState(VR* vr, bool saveIfDirty);
	bool IsCachedViveController(const VR* vr);
	bool IsCachedWmrController(const VR* vr);
	const std::string& GetCachedControllerType(const VR* vr);
}

namespace
{
	vr::HmdMatrix34_t BuildOverlayTransformInFrontOfHmd(
		const vr::TrackedDevicePose_t& hmdPose,
		float forwardMeters,
		float verticalOffsetMeters) noexcept
	{
		const bool valid = hmdPose.bPoseIsValid && VR::IsFiniteHmdMatrix34(hmdPose.mDeviceToAbsoluteTracking);
		const vr::HmdMatrix34_t& m = hmdPose.mDeviceToAbsoluteTracking;
		const Vector hmdPos = valid ? Vector(m.m[0][3], m.m[1][3], m.m[2][3]) : Vector(0.0f, 1.5f, 0.0f);
		Vector horizFwd = valid ? Vector(-m.m[0][2], 0.0f, -m.m[2][2]) : Vector(0.0f, 0.0f, -1.0f);
		if (!VRMath::IsFiniteVec(horizFwd) || VectorLength(horizFwd) < 0.001f)
			horizFwd = Vector(0.0f, 0.0f, -1.0f);
		else
			VectorNormalize(horizFwd);

		const Vector pos = hmdPos + (horizFwd * forwardMeters) + Vector(0.0f, verticalOffsetMeters, 0.0f);
		return VR::BuildOverlayBillboardTransform(pos, horizFwd);
	}

	bool ComputeHandFingertipRayInOpenVR(
		const vr::TrackedDevicePose_t& ctrlPose,
		const Vector& handPosOffsetCm,
		const QAngle& handAngOffsetDeg,
		bool isRightHandModel,
		bool mirrorLeftHanded,
		float vrScale,
		bool usePhoneBareRig,
		float bareHandPitchDeg,
		float bareHandYawDeg,
		Vector& outRayOrigOv,
		Vector& outRayDirOv) noexcept
	{
		if (!ctrlPose.bPoseIsValid || !VR::IsFiniteHmdMatrix34(ctrlPose.mDeviceToAbsoluteTracking))
			return false;

		const float safeScale = VRHandMirror::SafeScale(vrScale);
		const float invScale = 1.0f / safeScale;
		const matrix3x4_t wristCtrl = VRHandMirror::ComputeWristPoseInCtrlUnits(
			handPosOffsetCm, handAngOffsetDeg, isRightHandModel, safeScale, bareHandPitchDeg, bareHandYawDeg);
		Vector tipCtrl = VRMath::TransformPoint(wristCtrl, VRHandMirror::GetIndexTipLocal(!isRightHandModel, usePhoneBareRig));
		Vector dirCtrl = VRMath::NormalizeSafe(
			VRMath::RotateVector(wristCtrl, VRHandMirror::GetIndexDirLocal(!isRightHandModel, usePhoneBareRig)),
			Vector(1.0f, 0.0f, 0.0f));
		if (mirrorLeftHanded)
		{
			tipCtrl.y = -tipCtrl.y;
			dirCtrl.y = -dirCtrl.y;
		}

		const vr::HmdMatrix34_t& m = ctrlPose.mDeviceToAbsoluteTracking;
		const Vector ovX(m.m[0][0], m.m[1][0], m.m[2][0]);
		const Vector ovY(m.m[0][1], m.m[1][1], m.m[2][1]);
		const Vector ovZ(m.m[0][2], m.m[1][2], m.m[2][2]);
		const Vector ovOrg(m.m[0][3], m.m[1][3], m.m[2][3]);

		outRayOrigOv = ovOrg + (ovX * (-tipCtrl.y * invScale)) + (ovY * (tipCtrl.z * invScale)) + (ovZ * (-tipCtrl.x * invScale));
		outRayDirOv = VRMath::NormalizeSafe((ovX * (-dirCtrl.y)) + (ovY * dirCtrl.z) + (ovZ * (-dirCtrl.x)), Vector(0.0f, 0.0f, -1.0f));
		return VRMath::IsFiniteVec(outRayOrigOv) && VRMath::IsFiniteVec(outRayDirOv);
	}

	Vector OpenVrPointToSourceRel(const VR* vr, const Vector& ovPt) noexcept
	{
		Vector src(-ovPt.z, -ovPt.x, ovPt.y);
		src = (src - vr->m_Center) * vr->GetSafeVRScale();
		VectorPivotXY(src, { 0.0f, 0.0f, 0.0f }, vr->m_RotationOffset.y);
		return src;
	}
}

void VR::CaptureCalibrationUndoSnapshot()
{
	std::lock_guard<std::mutex> lock(m_ConfigMutex);
	m_CalStudioUndo.valid       = true;
	m_CalStudioUndo.rightPos    = m_RightHandPosOffset; m_CalStudioUndo.rightAng    = m_RightHandAngOffset;
	m_CalStudioUndo.leftPos     = m_LeftHandPosOffset;  m_CalStudioUndo.leftAng     = m_LeftHandAngOffset;
	m_CalStudioUndo.hasRightPos = m_HasRightHandPosCalibration;
	m_CalStudioUndo.hasRightAng = m_HasRightHandAngCalibration;
	m_CalStudioUndo.hasLeftPos  = m_HasLeftHandPosCalibration;
	m_CalStudioUndo.hasLeftAng  = m_HasLeftHandAngCalibration;
}

bool VR::RestoreCalibrationUndoSnapshot()
{
	if (!m_CalStudioUndo.valid)
		return false;
	{
		std::lock_guard<std::mutex> lock(m_ConfigMutex);
		m_RightHandPosOffset         = m_CalStudioUndo.rightPos;
		m_RightHandAngOffset         = m_CalStudioUndo.rightAng;
		m_LeftHandPosOffset          = m_CalStudioUndo.leftPos;
		m_LeftHandAngOffset          = m_CalStudioUndo.leftAng;
		m_HasRightHandPosCalibration = m_CalStudioUndo.hasRightPos;
		m_HasRightHandAngCalibration = m_CalStudioUndo.hasRightAng;
		m_HasLeftHandPosCalibration  = m_CalStudioUndo.hasLeftPos;
		m_HasLeftHandAngCalibration  = m_CalStudioUndo.hasLeftAng;
	}
	m_CalStudioUndo.valid = false;
	m_CalibrationDirty = true;
	UpdateTracking();
	m_CalStudioStatusMsg = "Restored previous hand offsets (Undo)";
	m_CalStudioStatusUntil = std::chrono::steady_clock::now() + std::chrono::seconds(4);
	m_CalStudioForceRedraw = true;
	TriggerHapticVibrationOnHand(true,  0.040f, 160.0f, 0.70f);
	TriggerHapticVibrationOnHand(false, 0.040f, 160.0f, 0.70f);
	return true;
}

void VR::OpenCalibrationStudio()
{
	VRInputInternal::ReleaseAllHeldCommands(this);

	// If controllers woke up after startup and PollConfigReload hasn't switched off "default" yet,
	// load the real controller's saved profile before pinning the Studio so existing offsets are never lost.
	if (m_LoadedControllerType == "default" && !m_CalibrationDirty)
	{
		const std::string liveType = QueryControllerType();
		if (liveType != "default")
		{
			const VRConfig newCfg = VRConfigUtil::LoadFromGameDirectory(liveType);
			m_LoadedControllerType = liveType;
			ApplyConfigOnMainThread(newCfg);
			VRConfigUtil::SetGlobalConfigSnapshot(newCfg);
		}
	}

	m_CalStudioPinned = true;
	if (!Is2DSubMenuVisible() && !m_InGameComputerActive &&
		m_Game && m_Game->m_EngineClient &&
		(m_PhoneEquipped || m_PauseOpenRequested || m_Game->m_EngineClient->IsPaused()))
	{
		ClosePhonePauseMenu();
	}
	const vr::TrackedDevicePose_t& hmdPose = m_Poses[vr::k_unTrackedDeviceIndex_Hmd];
	const bool hmdValid = hmdPose.bPoseIsValid && VR::IsFiniteHmdMatrix34(hmdPose.mDeviceToAbsoluteTracking);
	m_CalStudioTransform = BuildOverlayTransformInFrontOfHmd(hmdPose, 0.92f, -0.04f);
	m_CalStudioHasTransform = true;
	m_CalStudioTransformNeedsValidHmd = !hmdValid;
	m_CalStudioHasRayBeam = false;
	m_CalStudioHasRayHit = false;
	m_CalStudioActiveHandLeft = m_LeftHanded;
	m_CalStudioHovered = VRHandMirror::StudioAction::None;
	m_CalStudioPrevClickR = true;
	m_CalStudioPrevClickL = true;
	m_CalStudioAnalogTrigR = true;
	m_CalStudioAnalogTrigL = true;
	m_CalStudioPrevCloseDown = true;
	m_CalStudioForceRedraw = true;
}

void VR::CloseCalibrationStudio(bool saveConfig, bool keepOpenOnSaveError)
{
	if (saveConfig || m_CalibrationDirty)
	{
		if (SaveConfigFile())
		{
			m_CalibrationDirty = false;
			TriggerDoubleHapticPulseOnHand(true,  0.065f, 0.085f, 160.0f, 0.90f);
			TriggerDoubleHapticPulseOnHand(false, 0.065f, 0.085f, 160.0f, 0.90f);
		}
		else if (keepOpenOnSaveError)
		{
			m_CalibrationDirty = true;
			m_CalStudioStatusMsg = "ERROR: Could not save VR\\config.txt!";
			m_CalStudioStatusUntil = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			m_CalStudioForceRedraw = true;
			return;
		}
	}

	m_CalStudioClosedThisFrame = true;
	m_CalStudioPinned = false;
	m_CalStudioHasTransform = false;
	m_CalStudioTransformNeedsValidHmd = false;
	m_CalStudioHasRayBeam = false;
	m_CalStudioHasRayHit = false;
	m_CalStudioHovered = VRHandMirror::StudioAction::None;
	m_CalStudioUndo.valid = false;
	m_CalStudioStatusMsg.clear();
	m_CalStudioForceRedraw = true;

	// Suppress held triggers/buttons until released so closing never leaks clicks into gameplay.
	const float rawTrigR = m_HasRightControllerState ? m_RightControllerState.rAxis[1].x : 0.0f;
	const float rawTrigL = m_HasLeftControllerState  ? m_LeftControllerState.rAxis[1].x  : 0.0f;
	const bool rightTrigHeld = m_CalStudioAnalogTrigR || (rawTrigR >= 0.25f) || PressedDigitalAction(m_ActionRightTrigger);
	const bool leftTrigHeld  = m_CalStudioAnalogTrigL || (rawTrigL >= 0.25f) || PressedDigitalAction(m_ActionLeftTrigger);
	if (PressedDigitalAction(m_MenuSetSelect) || rightTrigHeld || leftTrigHeld)
		m_SuppressMenuSelectUntilRelease = true;
	if (IsMenuConfirmActionDown())
		m_SuppressMenuConfirmUntilRelease = true;
	if (IsMenuBackActionDown())
		m_SuppressMenuBackUntilRelease = true;
	if (m_LeftHanded ? leftTrigHeld : rightTrigHeld)
		m_SuppressPrimaryAttackUntilRelease = true;
	if (m_LeftHanded ? rightTrigHeld : leftTrigHeld)
		m_SuppressFlashlightTriggerUntilRelease = true;
	if (IsPauseActionDown() || IsMenuBackActionDown())
		m_SuppressPauseUntilRelease = true;
	if (IsCameraZoomActionDown())
		m_SuppressAltFireUntilRelease = true;

	InfraRender::CalibrationOverlay::Hide(vr::VROverlay(), m_CalibrationOverlayHandle);
}

void VR::ResetCalibrationOnLevelTransition()
{
	VRInputInternal::ResetCalibrationRuntimeState(this, m_CalibrationDirty);
	if (m_CalStudioPinned)
		CloseCalibrationStudio(false, false);
	else
		InfraRender::CalibrationOverlay::Hide(vr::VROverlay(), m_CalibrationOverlayHandle);
	VRInputInternal::ReleaseAllHeldCommands(this);
}

void VR::ExecuteCalibrationStudioAction(VRHandMirror::StudioAction action)
{
	if (action == VRHandMirror::StudioAction::None)
		return;

	auto setStatus = [&](const std::string& msg) {
		m_CalStudioStatusMsg = msg;
		m_CalStudioStatusUntil = std::chrono::steady_clock::now() + std::chrono::seconds(4);
		m_CalStudioForceRedraw = true;
	};

	const bool usePhoneBareRig = VRHands::IsUsingPhoneBareHandRig(m_Game);
	const bool anyToolEquipped = !m_RightHandEmpty || m_PhoneEquipped || m_FlashlightEquipped;
	switch (action)
	{
	case VRHandMirror::StudioAction::MirrorLToR:
	case VRHandMirror::StudioAction::MirrorRToL:
	{
		if (anyToolEquipped)
		{
			setStatus("Holster tools to mirror bare hands");
			return;
		}
		const bool copyLeftToRight = (action == VRHandMirror::StudioAction::MirrorLToR);
		const bool mirrorToRightVar = m_LeftHanded ? !copyLeftToRight : copyLeftToRight;
		CaptureCalibrationUndoSnapshot();
		{
			std::lock_guard<std::mutex> lock(m_ConfigMutex);
			if (mirrorToRightVar)
			{
				VRHandMirror::MirrorLeftToRight(
					m_LeftHandPosOffset, m_LeftHandAngOffset, GetSafeVRScale(),
					m_RightHandPosOffset, m_RightHandAngOffset,
					usePhoneBareRig, m_BareHandPitchOffsetDeg, m_BareHandYawOffsetDeg);
				m_HasRightHandPosCalibration = m_HasRightHandAngCalibration = true;
			}
			else
			{
				VRHandMirror::MirrorRightToLeft(
					m_RightHandPosOffset, m_RightHandAngOffset, GetSafeVRScale(),
					m_LeftHandPosOffset, m_LeftHandAngOffset,
					usePhoneBareRig, m_BareHandPitchOffsetDeg, m_BareHandYawOffsetDeg);
				m_HasLeftHandPosCalibration = m_HasLeftHandAngCalibration = true;
			}
		}
		m_CalibrationDirty = true;
		UpdateTracking();
		TriggerHapticVibrationOnHand(!copyLeftToRight, 0.085f, 160.0f, 1.0f);
		setStatus(copyLeftToRight ? "Mirrored Left -> Right" : "Mirrored Right -> Left");
		return;
	}
	case VRHandMirror::StudioAction::Symmetrize5050:
	{
		if (anyToolEquipped)
		{
			setStatus("Holster tools to symmetrize bare hands");
			return;
		}
		CaptureCalibrationUndoSnapshot();
		{
			std::lock_guard<std::mutex> lock(m_ConfigMutex);
			Vector newRPos{}, newLPos{};
			QAngle newRAng{}, newLAng{};
			VRHandMirror::SymmetrizeAverage5050(
				m_RightHandPosOffset, m_RightHandAngOffset,
				m_LeftHandPosOffset,  m_LeftHandAngOffset,
				GetSafeVRScale(),
				newRPos, newRAng, newLPos, newLAng,
				usePhoneBareRig, m_BareHandPitchOffsetDeg, m_BareHandYawOffsetDeg);
			m_RightHandPosOffset = newRPos; m_RightHandAngOffset = newRAng;
			m_LeftHandPosOffset  = newLPos; m_LeftHandAngOffset  = newLAng;
			m_HasRightHandPosCalibration = m_HasRightHandAngCalibration = true;
			m_HasLeftHandPosCalibration  = m_HasLeftHandAngCalibration  = true;
		}
		m_CalibrationDirty = true;
		UpdateTracking();
		TriggerHapticVibrationOnHand(true,  0.085f, 160.0f, 1.0f);
		TriggerHapticVibrationOnHand(false, 0.085f, 160.0f, 1.0f);
		setStatus("Symmetrized 50/50 — both hands now match");
		return;
	}
	case VRHandMirror::StudioAction::ToggleControllers:
		m_CalStudioShowControllers = !m_CalStudioShowControllers;
		TriggerHapticVibrationOnHand(m_CalStudioActiveHandLeft, 0.030f, 160.0f, 0.65f);
		setStatus(m_CalStudioShowControllers ? "Controller models: ON" : "Controller models: OFF");
		return;
	case VRHandMirror::StudioAction::Undo:
		if (!RestoreCalibrationUndoSnapshot())
			setStatus("Nothing to undo");
		return;
	case VRHandMirror::StudioAction::ResetTarget:
	{
		if (anyToolEquipped)
		{
			setStatus("Holster tools to reset bare hands");
			return;
		}
		CaptureCalibrationUndoSnapshot();
		std::string activeType = QueryControllerType();
		if (activeType == "default")
			activeType = m_LoadedControllerType;
		activeType = VRConfigUtil::NormalizeControllerType(activeType);
		if (activeType != "default")
			m_LoadedControllerType = activeType;

		VRConfig defaults{};
		bool hasProjectPreset = false;
		const std::filesystem::path profPath = VRLog::ResolveGameRelativePathW(L"VR\\controller_profiles.txt");
		{
			std::ifstream checkIn(profPath);
			if (checkIn.is_open())
				hasProjectPreset = VRConfigUtil::HasControllerProfileSection(checkIn, activeType);
		}
		{
			std::ifstream profIn(profPath);
			if (profIn.is_open())
			{
				std::unordered_map<std::string, std::string> profMap;
				VRConfigUtil::MergeControllerProfilesStream(profIn, activeType, profMap);
				VRConfigUtil::ApplyConfigMap(profMap, defaults);
			}
		}
		{
			std::lock_guard<std::mutex> lock(m_ConfigMutex);
			m_RightHandPosOffset = defaults.rightHandPosOffset; m_RightHandAngOffset = defaults.rightHandAngOffset;
			m_LeftHandPosOffset  = defaults.leftHandPosOffset;  m_LeftHandAngOffset  = defaults.leftHandAngOffset;
			m_HasRightHandPosCalibration = m_HasRightHandAngCalibration = false;
			m_HasLeftHandPosCalibration  = m_HasLeftHandAngCalibration  = false;
		}
		m_CalibrationDirty = true;
		UpdateTracking();
		TriggerHapticVibrationOnHand(true,  0.045f, 160.0f, 0.75f);
		TriggerHapticVibrationOnHand(false, 0.045f, 160.0f, 0.75f);
		if (hasProjectPreset)
			setStatus("Reset [" + activeType + "] hands to project defaults");
		else
			setStatus("No project preset for [" + activeType + "] yet (reset to 0; Undo restores)");
		return;
	}
	case VRHandMirror::StudioAction::SaveAndClose:
		CloseCalibrationStudio(true, true);
		return;
	default:
		return;
	}
}

void VR::UpdateCalibrationStudio(float deltaTimeMs, bool inMenuInput, bool allowStudio)
{
	vr::IVROverlay* pOverlay = vr::VROverlay();
	if (!allowStudio || !pOverlay || m_CalibrationOverlayHandle == vr::k_ulOverlayHandleInvalid)
	{
		if (m_CalStudioPinned)
			CloseCalibrationStudio(m_CalibrationDirty);
		else
			InfraRender::CalibrationOverlay::Hide(pOverlay, m_CalibrationOverlayHandle);
		m_CalStudioPauseHoldMs = 0.0f;
		m_CalStudioPauseChordHandled = false;
		m_CalStudioHasRayBeam = false;
		m_CalStudioHasRayHit = false;
		return;
	}

	// 1. Desktop F9 toggle
	const bool f9Down = IsGameForeground() && ((GetAsyncKeyState(VK_F9) & 0x8000) != 0);
	if (f9Down && !m_CalStudioPrevF9Down)
	{
		if (m_CalStudioPinned)
			CloseCalibrationStudio(m_CalibrationDirty, false);
		else
		{
			OpenCalibrationStudio();
		}
	}
	m_CalStudioPrevF9Down = f9Down;

	// 2. Left Grip + Right Grip (1.0s) in Pause Menu (or while panel is open)
	const bool leftGripDown  = PressedDigitalAction(m_ActionLeftGrip);
	const bool rightGripDown = PressedDigitalAction(m_ActionRightGrip);
	if ((inMenuInput || m_CalStudioPinned) && !m_IsCalibrating && !m_HoldingCalChordLeft && !m_HoldingCalChordRight &&
	    leftGripDown && rightGripDown)
	{
		m_CalStudioPauseHoldMs += std::max(0.0f, deltaTimeMs);
		if (!m_CalStudioPauseChordHandled && m_CalStudioPauseHoldMs >= 1000.0f)
		{
			m_CalStudioPauseChordHandled = true;
			if (m_CalStudioPinned)
				CloseCalibrationStudio(m_CalibrationDirty, false);
			else
			{
				OpenCalibrationStudio();
				TriggerHapticVibrationOnHand(true,  0.075f, 160.0f, 0.90f);
				TriggerHapticVibrationOnHand(false, 0.075f, 160.0f, 0.90f);
			}
		}
	}
	else
	{
		m_CalStudioPauseHoldMs = 0.0f;
		if (!leftGripDown || !rightGripDown)
			m_CalStudioPauseChordHandled = false;
	}

	// 3. Tap B while calibrating bare hands to pin the mirror buttons open
	const bool calBareHands = m_IsCalibrating &&
		(((m_CalibratingRight || m_CalibrationInput.calModeRight) && m_CalRightTarget == HandCalibrationTarget::BareHand) ||
		 ((m_CalibratingLeft  || m_CalibrationInput.calModeLeft)  && m_CalLeftTarget  == HandCalibrationTarget::BareHand));
	const bool isViveOrWmr = VRInputInternal::IsCachedViveController(this) || VRInputInternal::IsCachedWmrController(this);
	const bool pinBtnDown = isViveOrWmr
		? (PressedDigitalAction(m_ActionLeftStickClick) || PressedDigitalAction(m_ActionRightStickClick) || PressedDigitalAction(m_MenuSetConfirm))
		: (PressedDigitalAction(m_ActionPause) || PressedDigitalAction(m_ActionEquipFlashlight) || PressedDigitalAction(m_MenuSetBack));
	if (calBareHands && !m_CalStudioPinned && pinBtnDown && !m_CalStudioPrevPinBtnDown)
	{
		OpenCalibrationStudio();
		TriggerHapticVibrationOnHand(true,  0.055f, 160.0f, 0.85f);
		TriggerHapticVibrationOnHand(false, 0.055f, 160.0f, 0.85f);
	}
	m_CalStudioPrevPinBtnDown = pinBtnDown;

	if (!m_CalStudioPinned && !calBareHands)
	{
		m_CalStudioHasTransform = false;
		m_CalStudioHasRayBeam = false;
		m_CalStudioHasRayHit = false;
		m_CalStudioHovered = VRHandMirror::StudioAction::None;
		InfraRender::CalibrationOverlay::Hide(pOverlay, m_CalibrationOverlayHandle);
		return;
	}

	const vr::TrackedDevicePose_t& hmdPose = m_Poses[vr::k_unTrackedDeviceIndex_Hmd];
	const bool hmdValid = hmdPose.bPoseIsValid && VR::IsFiniteHmdMatrix34(hmdPose.mDeviceToAbsoluteTracking);
	if (!m_CalStudioHasTransform || (m_CalStudioTransformNeedsValidHmd && hmdValid))
	{
		m_CalStudioTransform = BuildOverlayTransformInFrontOfHmd(hmdPose, m_CalStudioPinned ? 0.92f : 1.05f, m_CalStudioPinned ? -0.04f : 0.14f);
		m_CalStudioHasTransform = true;
		m_CalStudioTransformNeedsValidHmd = !hmdValid;
		m_CalStudioForceRedraw = true;
	}

	const bool usePhoneBareRig = VRHands::IsUsingPhoneBareHandRig(m_Game);
	Vector rPos{}, lPos{};
	QAngle rAng{}, lAng{};
	auto snapshotOffsets = [&]() {
		std::lock_guard<std::mutex> lock(m_ConfigMutex);
		rPos = m_RightHandPosOffset; rAng = m_RightHandAngOffset;
		lPos = m_LeftHandPosOffset;  lAng = m_LeftHandAngOffset;
	};
	snapshotOffsets();

	// 4. Fingertip laser pointer + Trigger when pinned
	m_CalStudioHasRayBeam = false;
	m_CalStudioHasRayHit = false;
	if (m_CalStudioPinned && !m_IsCalibrating)
	{
		constexpr float kWidthM = 0.72f;
		constexpr float kHeightM = kWidthM * (static_cast<float>(InfraRender::CalibrationOverlay::kHeight) /
		                                      static_cast<float>(InfraRender::CalibrationOverlay::kWidth));
		const Vector quadRight(m_CalStudioTransform.m[0][0], m_CalStudioTransform.m[1][0], m_CalStudioTransform.m[2][0]);
		const Vector quadUp(m_CalStudioTransform.m[0][1], m_CalStudioTransform.m[1][1], m_CalStudioTransform.m[2][1]);
		const Vector quadNormal(m_CalStudioTransform.m[0][2], m_CalStudioTransform.m[1][2], m_CalStudioTransform.m[2][2]);
		const Vector quadCenter(m_CalStudioTransform.m[0][3], m_CalStudioTransform.m[1][3], m_CalStudioTransform.m[2][3]);

		auto evalRay = [&](bool physLeft, Vector& outOrig, VRHandMirror::OverlayQuadHit& outHit) -> bool {
			const vr::TrackedDeviceIndex_t devIdx = physLeft ? m_LeftControllerIndex : m_RightControllerIndex;
			if (devIdx >= vr::k_unMaxTrackedDeviceCount)
				return false;
			const bool useRightModel = m_LeftHanded ? physLeft : !physLeft;
			Vector dir{};
			if (!ComputeHandFingertipRayInOpenVR(
				    m_Poses[devIdx], useRightModel ? rPos : lPos, useRightModel ? rAng : lAng,
				    useRightModel, m_LeftHanded, GetSafeVRScale(), usePhoneBareRig,
				    m_BareHandPitchOffsetDeg, m_BareHandYawOffsetDeg, outOrig, dir))
			{
				return false;
			}
			return VRHandMirror::IntersectRayWithOverlayQuad(outOrig, dir, quadCenter, quadRight, quadUp, quadNormal, kWidthM, kHeightM, outHit);
		};

		Vector origR{}, origL{};
		VRHandMirror::OverlayQuadHit hitR{}, hitL{};
		const bool okR = evalRay(false, origR, hitR);
		const bool okL = evalRay(true,  origL, hitL);

		const float rawTrigR = m_HasRightControllerState ? m_RightControllerState.rAxis[1].x : 0.0f;
		const float rawTrigL = m_HasLeftControllerState  ? m_LeftControllerState.rAxis[1].x  : 0.0f;
		m_CalStudioAnalogTrigR = m_CalStudioAnalogTrigR ? (rawTrigR >= 0.30f) : (rawTrigR >= 0.55f);
		m_CalStudioAnalogTrigL = m_CalStudioAnalogTrigL ? (rawTrigL >= 0.30f) : (rawTrigL >= 0.55f);
		const bool menuSelDown = PressedDigitalAction(m_MenuSetSelect);
		const bool clickR = m_CalStudioAnalogTrigR || PressedDigitalAction(m_ActionRightTrigger) ||
		                    (!m_CalStudioActiveHandLeft && menuSelDown);
		const bool clickL = m_CalStudioAnalogTrigL || PressedDigitalAction(m_ActionLeftTrigger) ||
		                    (m_CalStudioActiveHandLeft && menuSelDown);
		const bool pressedR = clickR && !m_CalStudioPrevClickR;
		const bool pressedL = clickL && !m_CalStudioPrevClickL;
		m_CalStudioPrevClickR = clickR;
		m_CalStudioPrevClickL = clickL;

		if (okR && !okL) m_CalStudioActiveHandLeft = false;
		else if (okL && !okR) m_CalStudioActiveHandLeft = true;
		else if (pressedR && okR) m_CalStudioActiveHandLeft = false;
		else if (pressedL && okL) m_CalStudioActiveHandLeft = true;

		if (m_CalStudioActiveHandLeft ? okL : okR)
		{
			const Vector& activeOrig = m_CalStudioActiveHandLeft ? origL : origR;
			const VRHandMirror::OverlayQuadHit& activeHit = m_CalStudioActiveHandLeft ? hitL : hitR;
			m_CalStudioHasRayBeam = true;
			m_CalStudioHasRayHit = true;
			m_CalStudioCursorU = activeHit.u;
			m_CalStudioCursorV = activeHit.vTopDown;
			m_CalStudioRayStartRel = OpenVrPointToSourceRel(this, activeOrig);
			m_CalStudioRayHitRel   = OpenVrPointToSourceRel(this, activeHit.hitPoint);
			m_CalStudioHovered = VRHandMirror::HitTestStudioButton(activeHit.u, activeHit.vTopDown);
		}
		else
		{
			m_CalStudioHovered = VRHandMirror::StudioAction::None;
		}

		VRHandMirror::StudioAction toRun = VRHandMirror::StudioAction::None;
		if (pressedR && okR)      toRun = VRHandMirror::HitTestStudioButton(hitR.u, hitR.vTopDown);
		else if (pressedL && okL) toRun = VRHandMirror::HitTestStudioButton(hitL.u, hitL.vTopDown);
		if (toRun != VRHandMirror::StudioAction::None)
		{
			ExecuteCalibrationStudioAction(toRun);
			if (!m_CalStudioPinned)
				return;
			snapshotOffsets();
		}

		// Quick close via active-hand B/Y button (Right B in RH, Left B/Y in LH)
		const bool closeDown = !isViveOrWmr &&
			(IsPauseActionDown() || IsMenuBackActionDown());
		if (closeDown && !m_CalStudioPrevCloseDown)
		{
			CloseCalibrationStudio(m_CalibrationDirty, false);
			return;
		}
		m_CalStudioPrevCloseDown = closeDown;
	}
	else if (m_CalStudioPinned && m_IsCalibrating)
	{
		// Keep edge latches armed while live Grip+A calibration runs so releasing Trigger/B never fires a stray click.
		m_CalStudioPrevClickR = true;
		m_CalStudioPrevClickL = true;
		m_CalStudioAnalogTrigR = true;
		m_CalStudioAnalogTrigL = true;
		m_CalStudioPrevCloseDown = true;
	}

	// 5. Submit overlay
	InfraRender::CalibrationOverlayViewModel vm{};
	vm.interactive     = m_CalStudioPinned && !m_IsCalibrating;
	vm.canUndo         = m_CalStudioUndo.valid;
	vm.showControllers = m_CalStudioShowControllers;
	vm.hasRayCursor    = m_CalStudioHasRayHit;
	vm.cursorU      = m_CalStudioCursorU;
	vm.cursorV      = m_CalStudioCursorV;
	vm.hoveredAction = m_CalStudioHovered;
	vm.controllerType = (m_LoadedControllerType != "default")
		? m_LoadedControllerType
		: VRInputInternal::GetCachedControllerType(this);
	if (!m_CalStudioStatusMsg.empty() && std::chrono::steady_clock::now() <= m_CalStudioStatusUntil)
		vm.statusBanner = m_CalStudioStatusMsg;
	vm.metrics = VRHandMirror::ComputeHandSymmetryMetrics(
		rPos, rAng, lPos, lAng, GetSafeVRScale(),
		usePhoneBareRig, m_LeftHanded, m_BareHandPitchOffsetDeg, m_BareHandYawOffsetDeg);

	vr::IVRCompositor* pCompositor = vr::VRCompositor();
	const vr::ETrackingUniverseOrigin origin = pCompositor ? pCompositor->GetTrackingSpace() : vr::TrackingUniverseStanding;
	InfraRender::CalibrationOverlay::UpdateAndSubmit(pOverlay, m_CalibrationOverlayHandle, origin, m_CalStudioTransform, vm, m_CalStudioForceRedraw);
	m_CalStudioForceRedraw = false;
}
