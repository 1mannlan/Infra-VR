#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "hands_internal.h"
#include "../vr/vr_session.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>

namespace
{
	using namespace VRHandsInternal;

	struct PhoneTouchState
	{
		bool armed = true;
		bool pendingRelease = false;
		float lockedU = 0.5f;
		float lockedV = 0.5f;
		std::chrono::steady_clock::time_point pressStartTime{};
		unsigned long long lastTapMs = 0ULL;
		bool hasClearSince = false;
		std::chrono::steady_clock::time_point clearSince{};
		bool hasPrevTip = false;
		Vector prevTipPos{ 0.0f, 0.0f, 0.0f };
		std::chrono::steady_clock::time_point prevTipTime{};
		bool hasPrevD = false;
		float prevD = 0.0f;
		bool enteredFromFront = false;
		bool hasLastPoll = false;
		std::chrono::steady_clock::time_point lastPollTime{};
		bool lastTapPhysLeft = true;
	};

	std::mutex      s_PhoneTouchMutex;
	PhoneTouchState s_PhoneTouch;
}

namespace VRHands
{
	PhoneScreenTouchResult ResetPhoneScreenTouch()
	{
		PhoneScreenTouchResult out{};
		std::lock_guard<std::mutex> lock(s_PhoneTouchMutex);
		if (s_PhoneTouch.pendingRelease)
		{
			out.hovering = true;
			out.releasedEdge = true;
			out.u = s_PhoneTouch.lockedU;
			out.v = s_PhoneTouch.lockedV;
			out.tappingLeftHand = s_PhoneTouch.lastTapPhysLeft;
		}
		s_PhoneTouch = PhoneTouchState{};
		return out;
	}

	PhoneScreenTouchResult PollPhoneScreenTouch(VR* vr, const Vector& eyePosition)
	{
		PhoneScreenTouchResult out{};
		std::lock_guard<std::mutex> lock(s_PhoneTouchMutex);
		const bool tapPhysLeft = vr ? !vr->m_LeftHanded : true;
		out.tappingLeftHand = tapPhysLeft;

		const unsigned long long nowMs = GetTickCount64();
		const auto steadyNow = std::chrono::steady_clock::now();

		if (s_PhoneTouch.hasLastPoll)
		{
			const float pollGapMs = std::chrono::duration<float, std::milli>(steadyNow - s_PhoneTouch.lastPollTime).count();
			if (!std::isfinite(pollGapMs) || pollGapMs < 0.0f || pollGapMs > 250.0f ||
			    s_PhoneTouch.lastTapPhysLeft != tapPhysLeft)
			{
				const bool emitRelease = s_PhoneTouch.pendingRelease;
				const float relU = s_PhoneTouch.lockedU;
				const float relV = s_PhoneTouch.lockedV;
				const bool relTapLeft = s_PhoneTouch.lastTapPhysLeft;
				s_PhoneTouch = PhoneTouchState{};
				s_PhoneTouch.armed = false;
				if (emitRelease)
				{
					out.hovering = true;
					out.releasedEdge = true;
					out.u = relU;
					out.v = relV;
					out.tappingLeftHand = relTapLeft;
					return out;
				}
			}
		}

		PhoneScreenQuad pq{};
		const bool calBlocksTouch = vr && (vr->IsCalibrationUiActive() || vr->m_HoldingCalChordLeft || vr->m_HoldingCalChordRight);
		const bool hasQuad = vr && vr->m_IsVREnabled && vr->m_PhoneEquipped && !calBlocksTouch &&
			ReadPhoneScreenSlot(pq, nowMs, 250ULL);
		if (!hasQuad)
		{
			if (s_PhoneTouch.pendingRelease)
			{
				out.hovering = true;
				out.releasedEdge = true;
				out.u = s_PhoneTouch.lockedU;
				out.v = s_PhoneTouch.lockedV;
			}
			s_PhoneTouch = PhoneTouchState{};
			return out;
		}

		// Tapping hand is always the off-hand (vm1), whose equipped weapon slot is m_FlashlightEquipped.
		const bool isBareTapHand = !vr->m_FlashlightEquipped;
		const bool holdingWithTapHand = vr->m_IsHoldingObject && (vr->m_HoldingWithLeftHand == tapPhysLeft);
		if (!isBareTapHand || holdingWithTapHand)
		{
			if (s_PhoneTouch.pendingRelease)
			{
				out.hovering = true;
				out.releasedEdge = true;
				out.u = s_PhoneTouch.lockedU;
				out.v = s_PhoneTouch.lockedV;
			}
			s_PhoneTouch = PhoneTouchState{};
			return out;
		}

		s_PhoneTouch.hasLastPoll = true;
		s_PhoneTouch.lastPollTime = steadyNow;
		s_PhoneTouch.lastTapPhysLeft = tapPhysLeft;

		if (s_PhoneTouch.pendingRelease)
		{
			out.hovering = true;
			out.u = s_PhoneTouch.lockedU;
			out.v = s_PhoneTouch.lockedV;
			if (std::chrono::duration<float, std::milli>(steadyNow - s_PhoneTouch.pressStartTime).count() >= 45.0f)
			{
				out.releasedEdge = true;
				s_PhoneTouch.pendingRelease = false;
			}
			return out;
		}

		auto clearTrackingHistory = [&]()
		{
			s_PhoneTouch.hasPrevTip = false;
			s_PhoneTouch.hasPrevD = false;
			s_PhoneTouch.enteredFromFront = false;
			s_PhoneTouch.hasClearSince = false;
		};

		const float indexCurl = ClampF((tapPhysLeft ? vr->m_LeftFingerCurl[1] : vr->m_RightFingerCurl[1]), 0.0f, 1.0f);
		VRHandGripPose tapPose{};
		if (!ComputeHandGripPose(vr, tapPhysLeft, eyePosition, tapPose, false) || !tapPose.valid)
		{
			clearTrackingHistory();
			return out;
		}

		const float indexSplay = ClampF((tapPhysLeft ? vr->m_LeftFingerSplay[0] : vr->m_RightFingerSplay[0]), -1.0f, 1.0f);
		Vector idxJoints[5]{};
		EvaluateFingerWorldChain(tapPose, 1, indexCurl, indexSplay, idxJoints, nullptr);
		const Vector tipPos = idxJoints[4];
		if (!VRMath::IsFiniteVec(tipPos))
		{
			clearTrackingHistory();
			return out;
		}

		float tipSpeedMps = 0.0f;
		if (s_PhoneTouch.hasPrevTip && VRMath::IsFiniteVec(s_PhoneTouch.prevTipPos))
		{
			const float tipDt = std::chrono::duration<float>(steadyNow - s_PhoneTouch.prevTipTime).count();
			if (std::isfinite(tipDt) && tipDt >= 0.0005f && tipDt <= 0.25f)
			{
				const float vrScale = vr->GetSafeVRScale();
				const float rawSpeed = (VecLen3(tipPos - s_PhoneTouch.prevTipPos) / tipDt) / vrScale;
				if (std::isfinite(rawSpeed))
					tipSpeedMps = rawSpeed;
			}
		}
		s_PhoneTouch.prevTipPos = tipPos;
		s_PhoneTouch.prevTipTime = steadyNow;
		s_PhoneTouch.hasPrevTip = true;

		const Vector rel = tipPos - pq.ul;
		const float d = DotProduct(rel, pq.normal);
		const float uRaw = DotProduct(rel, pq.rightVec) / pq.widthLenSq;
		const float vRaw = DotProduct(rel, pq.downVec) / pq.heightLenSq;
		if (!std::isfinite(d) || !std::isfinite(uRaw) || !std::isfinite(vRaw))
		{
			clearTrackingHistory();
			return out;
		}

		const bool inLateralHover = (uRaw >= -0.08f && uRaw <= 1.08f &&
		                             vRaw >= -0.08f && vRaw <= 1.08f);

		// Separate front-side approach from rear-side entry so fingers cannot arm or tap through the phone back,
		// and clear front-side state when behind the screen plane outside lateral bounds.
		if (d < -0.50f || (d < 0.0f && (!inLateralHover || !s_PhoneTouch.enteredFromFront)))
		{
			s_PhoneTouch.enteredFromFront = false;
			s_PhoneTouch.armed = false;
			s_PhoneTouch.hasClearSince = false;
		}
		else if (d >= 0.90f || (d >= 0.45f && (!s_PhoneTouch.hasPrevD || s_PhoneTouch.prevD >= 0.0f)))
		{
			s_PhoneTouch.enteredFromFront = true;
		}

		const bool inHover = inLateralHover &&
		                     (d >= -0.45f && d <= 2.80f) &&
		                     (d >= 0.0f || s_PhoneTouch.enteredFromFront);
		if (inHover)
		{
			out.hovering = true;
			out.u = ClampF(uRaw, 0.0f, 1.0f);
			out.v = ClampF(vRaw, 0.0f, 1.0f);
		}

		if (d >= 0.90f || (!inHover && d >= 0.0f))
		{
			if (!s_PhoneTouch.hasClearSince)
			{
				s_PhoneTouch.hasClearSince = true;
				s_PhoneTouch.clearSince = steadyNow;
			}
			else
			{
				const float clearMs = std::chrono::duration<float, std::milli>(steadyNow - s_PhoneTouch.clearSince).count();
				if (clearMs >= 70.0f)
				{
					s_PhoneTouch.armed = true;
					s_PhoneTouch.enteredFromFront = true;
				}
			}
		}
		else
		{
			s_PhoneTouch.hasClearSince = false;
		}

		const bool inTapBounds = (uRaw >= -0.03f && uRaw <= 1.03f &&
		                          vRaw >= -0.03f && vRaw <= 1.03f &&
		                          d <= 0.45f && d >= -0.45f);
		const bool cooldownOk = (s_PhoneTouch.lastTapMs == 0ULL) ||
			(nowMs >= s_PhoneTouch.lastTapMs && (nowMs - s_PhoneTouch.lastTapMs) >= 280ULL);
		if (s_PhoneTouch.armed && s_PhoneTouch.enteredFromFront && cooldownOk && indexCurl < 0.65f && inTapBounds)
		{
			out.hovering = true;
			out.pressedEdge = true;
			out.u = ClampF(uRaw, 0.0f, 1.0f);
			out.v = ClampF(vRaw, 0.0f, 1.0f);

			s_PhoneTouch.lockedU = out.u;
			s_PhoneTouch.lockedV = out.v;
			s_PhoneTouch.pendingRelease = true;
			s_PhoneTouch.armed = false;
			s_PhoneTouch.hasClearSince = false;
			s_PhoneTouch.pressStartTime = steadyNow;
			s_PhoneTouch.lastTapMs = nowMs;

			const float rawCtrlSpeed = tapPhysLeft ? vr->m_LeftHandSpeedMps : vr->m_RightHandSpeedMps;
			const float ctrlSpeedMps = (std::isfinite(rawCtrlSpeed) && rawCtrlSpeed > 0.0f) ? rawCtrlSpeed : 0.0f;
			const float tapImpactMps = std::max(tipSpeedMps, ctrlSpeedMps);
			const float tapAmp = VR::ComputeImpactHapticAmplitude(tapImpactMps, 0.08f, 2.3f);
			const float holdAmp = ClampF(tapAmp * 0.55f, 0.08f, 0.65f);
			vr->TriggerHapticPulseOnHand(tapPhysLeft, 850, tapAmp);
			vr->TriggerHapticPulseOnHand(!tapPhysLeft, 750, holdAmp);
		}

		s_PhoneTouch.prevD = d;
		s_PhoneTouch.hasPrevD = true;

		return out;
	}
}
