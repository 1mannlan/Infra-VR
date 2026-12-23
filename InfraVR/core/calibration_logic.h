#pragma once

#include "../sdk/vector.h"

#include <algorithm>
#include <cmath>

namespace VRCalibration
{
	inline constexpr float kChordHoldMs         = 800.0f;
	inline constexpr float kRecenterTapMinMs    = 30.0f;
	inline constexpr float kRecenterTapMaxMs    = 450.0f;
	inline constexpr float kHandCalHoldMs       = 1000.0f;
	inline constexpr float kBeltCalMinDropCm    = 25.0f;
	inline constexpr float kBeltCalMaxDropCm    = 125.0f;
	inline constexpr float kBeltRefMaxPitchDeg  = 15.0f;
	inline constexpr float kBeltKneelDeadzoneCm = 22.0f;

	struct BeltAnchorRefState
	{
		bool  hasRefHeadZ = false;
		float refHeadRelZ = 0.0f;
	};

	// Shared by VRInventory::UpdateFrame and VR::CalibrateBeltHeightFromControllers
	// so belt height calibration uses the exact same upright head reference as rendering,
	// preventing pitch-down / hunched calibration from making the belt sit too high.
	inline float ComputeBeltReferenceWorldZ(
		BeltAnchorRefState& refState,
		float setupOriginZ,
		const Vector& hmdCenter,
		const Vector& hmdFwd,
		const Vector& hmdUp,
		float hmdPitchDeg,
		float cmUnits,
		bool allowRefUpdate = true) noexcept
	{
		if (!std::isfinite(setupOriginZ) || !std::isfinite(cmUnits) || cmUnits <= 1e-4f ||
		    !std::isfinite(hmdCenter.z) || !std::isfinite(hmdFwd.z) || !std::isfinite(hmdUp.z) ||
		    !std::isfinite(hmdPitchDeg))
		{
			if (std::isfinite(setupOriginZ))
				return (refState.hasRefHeadZ && std::isfinite(refState.refHeadRelZ))
					? (setupOriginZ + refState.refHeadRelZ)
					: setupOriginZ;
			return 0.0f;
		}
		const float torsoColZ = hmdCenter.z - (hmdFwd.z * 7.5f + hmdUp.z * 15.0f) * cmUnits;
		const float headRelZNow = (torsoColZ + 15.0f * cmUnits) - setupOriginZ;
		if (!std::isfinite(headRelZNow))
		{
			return (refState.hasRefHeadZ && std::isfinite(refState.refHeadRelZ))
				? (setupOriginZ + refState.refHeadRelZ)
				: setupOriginZ;
		}
		if (allowRefUpdate && (!refState.hasRefHeadZ || !std::isfinite(refState.refHeadRelZ) || std::fabs(hmdPitchDeg) < kBeltRefMaxPitchDeg))
		{
			refState.refHeadRelZ = headRelZNow;
			refState.hasRefHeadZ = true;
		}
		const float refZ = (refState.hasRefHeadZ && std::isfinite(refState.refHeadRelZ)) ? refState.refHeadRelZ : headRelZNow;
		const float physKneelDropUnits = std::min(0.0f, headRelZNow - refZ + kBeltKneelDeadzoneCm * cmUnits);
		return setupOriginZ + refZ + physKneelDropUnits;
	}

	// Computes BeltHeightOffsetCm from the belt reference world Z and one or both controller hand Zs
	// (averages both hands when both are valid so belt level matches the waist plane).
	// Rounds to 0.5 cm. Returns false (leaving outBeltDropCm unchanged) if out of [25, 125] cm or invalid.
	inline bool ComputeCalibratedBeltDropCm(
		float beltRefWorldZ,
		bool hasLeftHand,
		float leftHandWorldZ,
		bool hasRightHand,
		float rightHandWorldZ,
		float cmUnits,
		float& outBeltDropCm) noexcept
	{
		if (!std::isfinite(beltRefWorldZ) || !std::isfinite(cmUnits) || cmUnits <= 1e-4f)
			return false;

		const bool leftOk  = hasLeftHand  && std::isfinite(leftHandWorldZ);
		const bool rightOk = hasRightHand && std::isfinite(rightHandWorldZ);
		if (!leftOk && !rightOk)
			return false;

		const float targetWorldZ = (leftOk && rightOk)
			? (0.5f * (leftHandWorldZ + rightHandWorldZ))
			: (leftOk ? leftHandWorldZ : rightHandWorldZ);

		const float rawDropCm = (beltRefWorldZ - targetWorldZ) / cmUnits;
		if (!std::isfinite(rawDropCm) || rawDropCm < kBeltCalMinDropCm || rawDropCm > kBeltCalMaxDropCm)
			return false;

		outBeltDropCm = std::clamp(
			std::round(rawDropCm * 2.0f) * 0.5f,
			kBeltCalMinDropCm,
			kBeltCalMaxDropCm);
		return true;
	}

	struct CalibrationInputState
	{
		float stickChordHoldMs = 0.0f;
		bool  stickChordHandled = false;
		bool  leftRequireStickRelease = false;
		bool  rightRequireStickRelease = false;
		bool  requireStickChordRelease = false;

		// Opposite-hand clutch hand calibration:
		// - Calibrate RIGHT hand: hold Left Grip + Left A >= 1.0s (strong buzz on Right controller),
		//   virtual Right hand freezes while Left A is held; releasing Left A unfreezes it immediately
		//   while calibration mode stays active as long as Left Grip remains held, so pressing Left A
		//   again immediately re-freezes it for rapid iterative fine-tuning. Release Left Grip to save
		//   (double buzz on Right controller).
		// - Calibrate LEFT hand: exact mirror (Right Grip + Right A >= 1.0s, hold Right Grip, Right A
		//   freezes/unfreezes Left hand; release Right Grip to save + double buzz on Left controller).
		float calRightHoldMs = 0.0f;
		float calLeftHoldMs  = 0.0f;
		bool  calModeRight   = false;
		bool  calModeLeft    = false;
		bool  freezingRight  = false;
		bool  freezingLeft   = false;
		bool  requireRightClutchRelease = false;
		bool  requireLeftClutchRelease  = false;
	};

	struct CalibrationStepEvents
	{
		bool triggerRecenter = false;
		bool triggerBeltCalibrate = false;
		bool startedLeftHandCal = false;
		bool startedRightHandCal = false;
		bool finishedLeftHandCal = false;
		bool finishedRightHandCal = false;
		bool freezeLeftStarted = false;
		bool freezeLeftEnded = false;
		bool freezeRightStarted = false;
		bool freezeRightEnded = false;
		bool activeHandCalibration = false;
		bool holdingCalChordLeft = false;
		bool holdingCalChordRight = false;
		bool suppressLeftStickStandalone = false;
		bool suppressRightStickStandalone = false;
	};

	inline CalibrationStepEvents StepCalibrationInput(
		CalibrationInputState& state,
		float deltaTimeMs,
		bool leftStickClick,
		bool rightStickClick,
		bool leftGrip,
		bool rightGrip,
		bool leftFreezeBtn,
		bool rightFreezeBtn,
		bool leftBlocked,
		bool rightBlocked) noexcept
	{
		CalibrationStepEvents ev{};
		const float dt = (std::isfinite(deltaTimeMs) && deltaTimeMs > 0.0f) ? deltaTimeMs : 0.0f;

		if (!leftStickClick)
			state.leftRequireStickRelease = false;
		if (!rightStickClick)
			state.rightRequireStickRelease = false;
		if (!leftStickClick && !rightStickClick)
			state.requireStickChordRelease = false;

		const bool leftStartChordHeld  = leftGrip  && leftFreezeBtn;
		const bool rightStartChordHeld = rightGrip && rightFreezeBtn;
		const bool bothStartChordsHeld = leftStartChordHeld && rightStartChordHeld;

		if (!leftStartChordHeld)
			state.requireRightClutchRelease = false;
		if (!rightStartChordHeld)
			state.requireLeftClutchRelease = false;

		// 1. Finish active hand calibration mode ONLY upon releasing the opposite hand's Grip.
		//    Releasing A unfreezes the virtual hand while keeping calibration mode active.
		if (state.calModeRight && !leftGrip)
		{
			state.calModeRight = false;
			state.freezingRight = false;
			ev.finishedRightHandCal = true;
		}
		if (state.calModeLeft && !rightGrip)
		{
			state.calModeLeft = false;
			state.freezingLeft = false;
			ev.finishedLeftHandCal = true;
		}

		// 2. While in calibration mode, holding the opposite controller's A button freezes the calibrated
		//    virtual hand in space; releasing A unfreezes it immediately so the user can check alignment
		//    live while staying in calibration mode, and pressing A again immediately re-freezes it.
		if (state.calModeRight)
		{
			if (leftFreezeBtn && !state.freezingRight)
			{
				state.freezingRight = true;
				ev.freezeRightStarted = true;
			}
			else if (!leftFreezeBtn && state.freezingRight)
			{
				state.freezingRight = false;
				ev.freezeRightEnded = true;
			}
		}
		else
		{
			state.freezingRight = false;
		}

		if (state.calModeLeft)
		{
			if (rightFreezeBtn && !state.freezingLeft)
			{
				state.freezingLeft = true;
				ev.freezeLeftStarted = true;
			}
			else if (!rightFreezeBtn && state.freezingLeft)
			{
				state.freezingLeft = false;
				ev.freezeLeftEnded = true;
			}
		}
		else
		{
			state.freezingLeft = false;
		}

		const bool anyHandCalActive = state.calModeLeft || state.calModeRight;

		// 3. Two-Stick Click Chord (L3 + R3):
		//    - Hold >= 0.8s -> Direct 1-step Belt Height Calibration (no modal state, never touches hand offsets).
		//    - Short tap (30..450 ms) -> Recenter VR Origin.
		const bool bothSticksDown = leftStickClick && rightStickClick;
		const bool stickChordBlocked =
			state.leftRequireStickRelease ||
			state.rightRequireStickRelease ||
			state.requireStickChordRelease;
		if (anyHandCalActive)
		{
			state.stickChordHoldMs = 0.0f;
			state.stickChordHandled = false;
		}
		else if (bothSticksDown)
		{
			state.calRightHoldMs = 0.0f;
			state.calLeftHoldMs = 0.0f;
			if (!stickChordBlocked)
			{
				state.stickChordHoldMs += dt;
				if (!state.stickChordHandled && state.stickChordHoldMs >= kChordHoldMs)
				{
					state.stickChordHandled = true;
					state.leftRequireStickRelease = true;
					state.rightRequireStickRelease = true;
					state.requireStickChordRelease = true;
					ev.triggerBeltCalibrate = true;
				}
			}
			else
			{
				state.stickChordHoldMs = 0.0f;
			}
		}
		else
		{
			if (!stickChordBlocked &&
			    state.stickChordHoldMs > kRecenterTapMinMs &&
			    state.stickChordHoldMs < kRecenterTapMaxMs &&
			    !state.stickChordHandled)
			{
				ev.triggerRecenter = true;
				if (leftStickClick)
					state.leftRequireStickRelease = true;
				if (rightStickClick)
					state.rightRequireStickRelease = true;
			}
			else if (state.stickChordHoldMs > 0.0f)
			{
				if (leftStickClick)
					state.leftRequireStickRelease = true;
				if (rightStickClick)
					state.rightRequireStickRelease = true;
			}
			state.stickChordHoldMs = 0.0f;
			state.stickChordHandled = false;
		}

		// 4. Opposite-Hand Calibration Mode Activation (1.0s hold of Grip + A):
		//    - Left Grip + Left A (>= 1.0s, not blocked)  -> Enter Right Hand calibration mode (frozen while A held).
		//    - Right Grip + Right A (>= 1.0s, not blocked) -> Enter Left Hand calibration mode (frozen while A held).
		if (!anyHandCalActive && !bothSticksDown && !bothStartChordsHeld)
		{
			if (leftStartChordHeld && !leftBlocked && !state.requireRightClutchRelease)
			{
				ev.holdingCalChordLeft = true;
				state.calRightHoldMs += dt;
				if (state.calRightHoldMs >= kHandCalHoldMs)
				{
					state.calModeRight = true;
					state.calRightHoldMs = 0.0f;
					state.calLeftHoldMs = 0.0f;
					ev.startedRightHandCal = true;
					state.freezingRight = true;
					ev.freezeRightStarted = true;
				}
			}
			else
			{
				state.calRightHoldMs = 0.0f;
			}

			if (!state.calModeRight && rightStartChordHeld && !rightBlocked && !state.requireLeftClutchRelease)
			{
				ev.holdingCalChordRight = true;
				state.calLeftHoldMs += dt;
				if (state.calLeftHoldMs >= kHandCalHoldMs)
				{
					state.calModeLeft = true;
					state.calLeftHoldMs = 0.0f;
					state.calRightHoldMs = 0.0f;
					ev.startedLeftHandCal = true;
					state.freezingLeft = true;
					ev.freezeLeftStarted = true;
				}
			}
			else
			{
				state.calLeftHoldMs = 0.0f;
			}
		}
		else
		{
			state.calRightHoldMs = 0.0f;
			state.calLeftHoldMs = 0.0f;
		}

		ev.activeHandCalibration = state.calModeLeft || state.calModeRight;
		ev.suppressLeftStickStandalone =
			ev.activeHandCalibration ||
			ev.triggerRecenter || ev.triggerBeltCalibrate ||
			state.leftRequireStickRelease || state.requireStickChordRelease || state.stickChordHandled ||
			(state.stickChordHoldMs > 0.0f) || bothSticksDown;
		ev.suppressRightStickStandalone =
			ev.activeHandCalibration ||
			ev.triggerRecenter || ev.triggerBeltCalibrate ||
			state.rightRequireStickRelease || state.requireStickChordRelease || state.stickChordHandled ||
			(state.stickChordHoldMs > 0.0f) || bothSticksDown;
		return ev;
	}
}
