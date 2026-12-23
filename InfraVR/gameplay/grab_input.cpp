#include "grab_internal.h"
#include "../core/finger_hysteresis.h"
#include "../engine/game.h"
#include "../sdk/usercmd.h"
#include "../vr/vr_session.h"

namespace VRGrabInternal
{
	int GetMaxEntitiesLimit(const Game* game)
	{
		const int q = game ? game->GetMaxEntities() : 4096;
		return std::clamp(q, 4096, SourceEntities::kMaxReasonableEntities);
	}

	float GetControllerSpeedMps(const VR* vr, bool physicalLeftHand)
	{
		if (!vr)
			return 0.0f;
		const float sp = physicalLeftHand ? vr->m_LeftHandSpeedMps : vr->m_RightHandSpeedMps;
		return (std::isfinite(sp) && sp > 0.0f) ? sp : 0.0f;
	}

	float UnitsPerSecToMps(const VR* vr, float speedUnitsPerSec)
	{
		const float vrScale = vr ? vr->GetSafeVRScale() : 43.2f;
		if (!std::isfinite(speedUnitsPerSec) || speedUnitsPerSec <= 0.0f)
			return 0.0f;
		return speedUnitsPerSec / vrScale;
	}

	bool EvaluateHandGripPoseAtEye(VR* vr, bool physicalLeftHand, const Vector& eyeOrigin, LocalGripPose& out)
	{
		if (!vr || !vr->m_IsVREnabled)
			return false;

		VRHandGripPose hp{};
		// Raw uncoupled controller pose (applyVisualPhysics = false) so the published physics feedback
		// cannot feed back into its own target and runaway-loop.
		if (VRHands::ComputeHandGripPose(vr, physicalLeftHand, eyeOrigin, hp, false) && hp.valid)
		{
			out.gripWorldPos = hp.gripWorldPos;
			out.palmSkinWorldPos = hp.palmSkinWorldPos;
			out.pinchWorldPos = hp.pinchWorldPos;
			out.wristWorldPos = hp.wristWorldPos;
			out.palmOutwardNormal = hp.palmOutwardNormal;
			out.fingerDistalDir = hp.fingerDistalDir;
			out.thumbRadialDir = hp.thumbRadialDir;
			out.palmSkinLocal = hp.palmSkinLocal;
			out.wristToWorld = hp.wristToWorld;
			out.isLeftHandMesh = hp.isLeftHandMesh;
			out.usePhoneOpenTable = hp.usePhoneOpenTable;
			for (int r = 0; r < 3; ++r)
			{
				for (int c = 0; c < 3; ++c)
					out.wristR[r][c] = hp.wristToWorld[r][c];
			}
			return true;
		}
		return false;
	}

	bool EvaluateHandGripPose(VR* vr, bool physicalLeftHand, LocalGripPose& out)
	{
		return EvaluateHandGripPoseAtEye(vr, physicalLeftHand, vr ? vr->m_SetupOrigin : Vector(0.0f, 0.0f, 0.0f), out);
	}

	void TriggerControllerHaptic(VR* vr, bool physicalLeftHand, unsigned short durationUs, float amplitude, uint64_t cooldownMs, uint64_t& inOutLastTickMs)
	{
		if (!vr || !vr->m_IsVREnabled)
			return;
		const uint64_t now = GetTickCount64();
		if (now >= inOutLastTickMs && (now - inOutLastTickMs) < cooldownMs)
			return;
		vr->TriggerHapticPulseOnHand(physicalLeftHand, ClampHapticDurationUs(durationUs), ClampF(amplitude, 0.0f, 1.0f));
		inOutLastTickMs = now;
	}
}

namespace VRGrab
{
	using namespace VRGrabInternal;

	void GetGimbalFreeControllerBasis(
		VR* vr,
		bool physicalLeftHand,
		const Vector& eyePosition,
		Vector& outPos,
		Vector& outFwd,
		Vector& outRight,
		Vector& outUp,
		QAngle& outAngles)
	{
		if (!vr)
		{
			outPos = Vector(0.0f, 0.0f, 0.0f);
			outFwd = Vector(1.0f, 0.0f, 0.0f);
			outRight = Vector(0.0f, -1.0f, 0.0f);
			outUp = Vector(0.0f, 0.0f, 1.0f);
			outAngles = QAngle(0.0f, 0.0f, 0.0f);
			return;
		}

		outPos = physicalLeftHand ? vr->GetLeftControllerAbsPos(eyePosition) : vr->GetRightControllerAbsPos(eyePosition);
		const Vector rawF = physicalLeftHand ? vr->m_LeftControllerForward : vr->m_RightControllerForward;
		const Vector rawR = physicalLeftHand ? vr->m_LeftControllerRight   : vr->m_RightControllerRight;
		const Vector rawU = physicalLeftHand ? vr->m_LeftControllerUp      : vr->m_RightControllerUp;
		const QAngle fbAng = physicalLeftHand ? vr->GetLeftControllerAbsAngle() : vr->GetRightControllerAbsAngle();

		VRMath::OrthonormalizeControllerBasis(rawF, rawR, rawU, fbAng, outFwd, outRight, outUp);
		QAngle::VectorAngles(outFwd, outUp, outAngles);
	}

	void NotifyHandCloseTargetProximity(bool physicalLeftHand, bool hasCloseCandidate)
	{
		if (IsHandBusyWithInventory(physicalLeftHand))
			hasCloseCandidate = false;
		std::lock_guard<std::mutex> gripLock(s_HandGripMutex);
		HandCurlGripState& st = s_HandGrip[physicalLeftHand ? 1 : 0];
		st.hasCloseTarget.store(hasCloseCandidate, std::memory_order_relaxed);
		st.closeTargetMs.store(GetTickCount64(), std::memory_order_relaxed);
	}

	void NotifyServerUseControllerActive(bool active)
	{
		s_ServerUseCtrlActive.store(active, std::memory_order_relaxed);
	}

	bool EvaluateHandGripInput(VR* vr, bool physicalLeftHand, bool currentlyHoldingOnThisHand)
	{
		if (!vr || !vr->m_IsVREnabled || vr->IsCalibrationUiActive())
			return false;

		std::lock_guard<std::mutex> gripLock(s_HandGripMutex);

		const int slot = physicalLeftHand ? 1 : 0;
		HandCurlGripState& st = s_HandGrip[slot];
		const unsigned long long nowMs = GetTickCount64();

		const bool useCtrlActive = s_ServerUseCtrlActive.load(std::memory_order_relaxed);
		const bool activeUseHoldOnThisHand = currentlyHoldingOnThisHand ||
			(useCtrlActive && (st.curlSustained.load(std::memory_order_relaxed) ||
			                   s_ActiveUseHoldHand[slot].load(std::memory_order_relaxed)));

		const bool calChordBlocked = !activeUseHoldOnThisHand &&
			(vr->m_HoldingCalChordLeft || vr->m_HoldingCalChordRight);
		const bool stickClickBlocked = !activeUseHoldOnThisHand && vr->PressedDigitalAction(
			physicalLeftHand ? vr->m_ActionLeftStickClick : vr->m_ActionRightStickClick);
		const bool digitalGrip = (stickClickBlocked || calChordBlocked) ? false : (physicalLeftHand
			? vr->PressedDigitalAction(vr->m_ActionLeftGrip)
			: vr->PressedDigitalAction(vr->m_ActionRightGrip));

		const bool handFreeForCurl = !stickClickBlocked && !calChordBlocked && vr->IsPhysicalHandBare(physicalLeftHand);
		const int skelState = (physicalLeftHand ? vr->m_SkeletalTrackingStateLeft : vr->m_SkeletalTrackingStateRight)
			.load(std::memory_order_acquire);
		const bool hasCloseTarget = st.hasCloseTarget.load(std::memory_order_relaxed);
		const float* curls = physicalLeftHand ? vr->m_LeftFingerCurl : vr->m_RightFingerCurl;
		const bool isHoldingAny = vr->m_IsHoldingObject;
		const bool transferring = isHoldingAny && !currentlyHoldingOnThisHand;

		if (stickClickBlocked || calChordBlocked)
			st.hasEvalCache = false;

		if (!transferring &&
			!stickClickBlocked &&
			!calChordBlocked &&
			st.hasEvalCache &&
			nowMs >= st.lastEvalTickMs &&
			(nowMs - st.lastEvalTickMs) < 2ULL &&
			st.lastDigitalGrip == digitalGrip &&
			st.lastHoldingOnThisHand == activeUseHoldOnThisHand &&
			st.lastHandFreeForCurl == handFreeForCurl &&
			st.lastUseCtrlActive == useCtrlActive &&
			st.lastIsHoldingObject == isHoldingAny &&
			st.lastSkelState == skelState &&
			st.lastHasCloseTarget == hasCloseTarget &&
			std::fabs(st.lastCurls[0] - curls[2]) < 1e-4f &&
			std::fabs(st.lastCurls[1] - curls[3]) < 1e-4f &&
			std::fabs(st.lastCurls[2] - curls[4]) < 1e-4f)
		{
			return st.lastCachedResult;
		}

		bool armed = st.curlArmed.load(std::memory_order_relaxed);
		bool latched = st.curlLatched.load(std::memory_order_relaxed);
		bool sustained = st.curlSustained.load(std::memory_order_relaxed);
		bool graspUnopened = st.curlGraspUnopened.load(std::memory_order_relaxed);
		unsigned long long startMs = st.latchStartMs.load(std::memory_order_relaxed);
		unsigned long long graspStartMs = st.curlGraspStartMs.load(std::memory_order_relaxed);

		if ((handFreeForCurl || activeUseHoldOnThisHand) && (skelState > 0))
		{
			const VRFingerHysteresis::FingerCurlMetrics metrics = VRFingerHysteresis::ComputeFingerCurlMetrics(curls);
			constexpr VRFingerHysteresis::FingerCurlHysteresisConfig kGrabCurlCfg{ 0.50f, 0.76f, 0.42f, 2 };

			if (metrics.meanMRP <= 0.48f)
				graspUnopened = false;

			const bool wasLatched = latched;
			const VRFingerHysteresis::FingerCurlHysteresisEvent ev =
				VRFingerHysteresis::StepFingerCurlHysteresis(metrics, kGrabCurlCfg, armed, latched);

			if (ev == VRFingerHysteresis::FingerCurlHysteresisEvent::Released)
			{
				if (sustained)
					s_LastPropDropMs.store(nowMs, std::memory_order_relaxed);
				sustained = false;
				graspUnopened = false;
			}
			else if (ev == VRFingerHysteresis::FingerCurlHysteresisEvent::Engaged)
			{
				// Edge-triggered closure: arming flag already consumed. Only latch if close-touch
				// candidate is in range (or transferring a held prop / sustaining an active hold);
				// closing a fist in empty air cleanly disarms without firing IN_USE or far-ray.
				const unsigned long long proxMs = st.closeTargetMs.load(std::memory_order_relaxed);
				const bool freshCloseProx =
					hasCloseTarget &&
					(nowMs < proxMs || (nowMs - proxMs) <= 300ULL);
				const bool canLatch =
					currentlyHoldingOnThisHand ||
					freshCloseProx ||
					IsHandNearHeldObjectForTransfer(vr, physicalLeftHand);
				if (canLatch)
				{
					sustained = currentlyHoldingOnThisHand || useCtrlActive;
					startMs = nowMs;
					graspUnopened = true;
					graspStartMs = nowMs;
				}
				else
				{
					latched = false;
				}
			}
			else if (wasLatched && latched)
			{
				const bool activeHold = currentlyHoldingOnThisHand || useCtrlActive;
				constexpr unsigned long long kUnattachedCurlExpireMs = 120ULL;
				if (activeHold)
				{
					sustained = true;
				}
				else if (sustained)
				{
					s_LastPropDropMs.store(nowMs, std::memory_order_relaxed);
					latched = false;
					sustained = false;
					graspUnopened = false;
					armed = false;
				}
				else if (transferring &&
				         IsHandNearHeldObjectForTransfer(vr, physicalLeftHand))
				{
					startMs = nowMs;
				}
				else if (nowMs >= startMs && (nowMs - startMs) > kUnattachedCurlExpireMs)
				{
					latched = false;
					sustained = false;
					armed = false;
				}
			}
		}
		else
		{
			if (sustained)
				s_LastPropDropMs.store(nowMs, std::memory_order_relaxed);
			latched = false;
			sustained = false;
			graspUnopened = false;
			armed = false;
		}

		st.curlArmed.store(armed, std::memory_order_relaxed);
		st.curlLatched.store(latched, std::memory_order_relaxed);
		st.curlSustained.store(sustained, std::memory_order_relaxed);
		st.curlGraspUnopened.store(graspUnopened, std::memory_order_relaxed);
		st.latchStartMs.store(startMs, std::memory_order_relaxed);
		st.curlGraspStartMs.store(graspStartMs, std::memory_order_relaxed);

		const bool result = digitalGrip || latched;
		st.hasEvalCache = true;
		st.lastEvalTickMs = nowMs;
		st.lastDigitalGrip = digitalGrip;
		st.lastHoldingOnThisHand = activeUseHoldOnThisHand;
		st.lastHandFreeForCurl = handFreeForCurl;
		st.lastUseCtrlActive = useCtrlActive;
		st.lastIsHoldingObject = isHoldingAny;
		st.lastSkelState = skelState;
		st.lastHasCloseTarget = hasCloseTarget;
		st.lastCurls[0] = curls[2];
		st.lastCurls[1] = curls[3];
		st.lastCurls[2] = curls[4];
		st.lastCachedResult = result;
		return result;
	}

	void UpdateCreateMoveUseButton(VR* vr, CUserCmd* cmd, bool triggerUse)
	{
		if (!vr || !vr->m_IsVREnabled || !cmd)
			return;

		const unsigned long long nowMs = GetTickCount64();
		const unsigned long long lastDropMs = s_LastPropDropMs.load(std::memory_order_relaxed);
		const bool holding = vr->m_IsHoldingObject;
		const bool holdLeft = vr->m_HoldingWithLeftHand;
		const bool useCtrlBusy = s_ServerUseCtrlActive.load(std::memory_order_relaxed);

		// Promote active hand cycles to held BEFORE EvaluateHandGripInput/blockInv so a 1st-frame
		// CUseController activation cannot be dropped by an immediate L3/R3 press.
		if (holding || useCtrlBusy)
		{
			std::lock_guard<std::mutex> cmPreLock(s_CreateMoveUseMutex);
			for (int h = 0; h < 2; ++h)
			{
				if (s_CreateMoveUse.handCycleActive[h])
					s_CreateMoveUse.hadHoldInCycle[h] = true;
				s_ActiveUseHoldHand[h].store(
					useCtrlBusy && s_CreateMoveUse.handCycleActive[h] && s_CreateMoveUse.hadHoldInCycle[h],
					std::memory_order_relaxed);
			}
		}

		const bool digR = vr->PressedDigitalAction(vr->m_ActionRightGrip);
		const bool digL = vr->PressedDigitalAction(vr->m_ActionLeftGrip);
		EvaluateHandGripInput(vr, false, holding && !holdLeft);
		EvaluateHandGripInput(vr, true,  holding &&  holdLeft);
		bool curlR = false;
		bool curlL = false;
		bool curlUnopenedSnap[2]{ false, false };
		unsigned long long curlStartSnap[2]{ 0ULL, 0ULL };
		{
			std::lock_guard<std::mutex> gripLock(s_HandGripMutex);
			curlR = s_HandGrip[0].curlLatched.load(std::memory_order_relaxed);
			curlL = s_HandGrip[1].curlLatched.load(std::memory_order_relaxed);
			for (int h = 0; h < 2; ++h)
			{
				curlUnopenedSnap[h] = s_HandGrip[h].curlGraspUnopened.load(std::memory_order_relaxed);
				curlStartSnap[h] = s_HandGrip[h].curlGraspStartMs.load(std::memory_order_relaxed);
			}
		}

		std::lock_guard<std::mutex> cmLock(s_CreateMoveUseMutex);

		const bool stickDownR = vr->PressedDigitalAction(vr->m_ActionRightStickClick);
		const bool stickDownL = vr->PressedDigitalAction(vr->m_ActionLeftStickClick);
		const bool anyCalChord = vr->m_HoldingCalChordLeft || vr->m_HoldingCalChordRight;
		const bool blockInv[2] = {
			(IsHandBusyWithInventory(false) || stickDownR || anyCalChord) &&
			!(holding && !holdLeft) &&
			!(useCtrlBusy && s_CreateMoveUse.handCycleActive[0] && s_CreateMoveUse.hadHoldInCycle[0]),
			(IsHandBusyWithInventory(true) || stickDownL || anyCalChord) &&
			!(holding && holdLeft) &&
			!(useCtrlBusy && s_CreateMoveUse.handCycleActive[1] && s_CreateMoveUse.hadHoldInCycle[1])
		};

		const bool rawDigIn[2]  = { digR,  digL  };
		const bool rawCurlIn[2] = { curlR, curlL };
		bool rawDig[2]{ false, false };
		bool rawCurl[2]{ false, false };
		for (int h = 0; h < 2; ++h)
		{
			const bool anyRawIn = rawDigIn[h] || rawCurlIn[h];
			const bool holdingOnThisHand = holding && (holdLeft == (h == 1));
			if (!anyRawIn || holdingOnThisHand)
			{
				s_CreateMoveUse.blockUntilGripRelease[h] = false;
			}
			else if (blockInv[h])
			{
				// Latch suppression until grip is released so releasing L3/R3 after an aborted chord
				// or exiting inventory/calibration never fires a spurious IN_USE rising edge.
				s_CreateMoveUse.blockUntilGripRelease[h] = true;
			}
			const bool blocked = blockInv[h] || s_CreateMoveUse.blockUntilGripRelease[h];
			rawDig[h]  = blocked ? false : rawDigIn[h];
			rawCurl[h] = blocked ? false : rawCurlIn[h];
		}
		bool effectiveGrip[2]{ false, false };
		bool newHandEdge[2]{ false, false };

		for (int h = 0; h < 2; ++h)
		{
			const bool prevRawDig  = s_CreateMoveUse.prevDig[h];
			const bool prevRawCurl = s_CreateMoveUse.prevCurl[h];
			const bool digJustPressed  = rawDig[h]  && !prevRawDig;
			const bool curlJustPressed = rawCurl[h] && !prevRawCurl;

			const bool curlUnopened = curlUnopenedSnap[h];
			const unsigned long long curlStart = curlStartSnap[h];
			const bool curlWindowAlive =
				curlUnopened &&
				!holding &&
				!useCtrlBusy &&
				(nowMs >= curlStart) &&
				((nowMs - curlStart) <= 450ULL);

			if (lastDropMs != 0ULL && lastDropMs >= s_CreateMoveUse.lastImpulseReleaseMs[h])
			{
				s_CreateMoveUse.lastImpulseReleaseMs[h] = 0ULL;
				s_CreateMoveUse.bounceBlocked[h] = false;
			}

			if (!rawDig[h])
				s_CreateMoveUse.staggeredSqueezeSuppressed[h] = false;

			if (!rawDig[h] && !rawCurl[h])
			{
				s_CreateMoveUse.bounceBlocked[h] = false;
				if (s_CreateMoveUse.handCycleActive[h] && !curlWindowAlive)
				{
					s_CreateMoveUse.handCycleActive[h] = false;
					s_CreateMoveUse.hadHoldInCycle[h] = false;
				}
			}
			else
			{
				if (holding || useCtrlBusy)
				{
					s_CreateMoveUse.staggeredSqueezeSuppressed[h] = false;
					s_CreateMoveUse.bounceBlocked[h] = false;
				}

				if (!s_CreateMoveUse.handCycleActive[h])
				{
					const unsigned long long lastRel = s_CreateMoveUse.lastImpulseReleaseMs[h];
					const bool inBounceWindow =
						!holding && !useCtrlBusy &&
						(lastRel != 0ULL) && (nowMs >= lastRel) && ((nowMs - lastRel) < 100ULL);
					if (inBounceWindow && (digJustPressed || curlJustPressed))
					{
						s_CreateMoveUse.bounceBlocked[h] = true;
					}
					else if (!s_CreateMoveUse.bounceBlocked[h])
					{
						s_CreateMoveUse.handCycleActive[h] = true;
						s_CreateMoveUse.hadHoldInCycle[h] = (holding || useCtrlBusy);
						newHandEdge[h] = true;
					}
				}
				else if (digJustPressed && !rawCurl[h] && curlWindowAlive && !holding && !useCtrlBusy)
				{
					// Same physical grasp: finger curl fired an impulse at 0..120ms and expired while fingers
					// remained closed, then the grip force sensor crossed threshold during follow-through.
					// Suppress digital grip until released so one grasp never fires two PlayerUse edges.
					s_CreateMoveUse.staggeredSqueezeSuppressed[h] = true;
				}
			}

			if (s_CreateMoveUse.handCycleActive[h] && (holding || useCtrlBusy))
				s_CreateMoveUse.hadHoldInCycle[h] = true;

			const bool digEff  = rawDig[h]  && !s_CreateMoveUse.bounceBlocked[h] && !s_CreateMoveUse.staggeredSqueezeSuppressed[h];
			const bool curlEff = rawCurl[h] && !s_CreateMoveUse.bounceBlocked[h];
			effectiveGrip[h] = digEff || curlEff;

			if (s_CreateMoveUse.prevEffGrip[h] && !effectiveGrip[h] &&
			    !s_CreateMoveUse.hadHoldInCycle[h] && !holding && !useCtrlBusy)
			{
				s_CreateMoveUse.lastImpulseReleaseMs[h] = nowMs;
			}

			s_CreateMoveUse.prevDig[h] = rawDig[h];
			s_CreateMoveUse.prevCurl[h] = rawCurl[h];
			s_CreateMoveUse.prevEffGrip[h] = effectiveGrip[h];
			s_ActiveUseHoldHand[h].store(
				useCtrlBusy && s_CreateMoveUse.handCycleActive[h] && s_CreateMoveUse.hadHoldInCycle[h],
				std::memory_order_relaxed);
		}

		const bool anyGrip = effectiveGrip[0] || effectiveGrip[1] || triggerUse;
		const bool triggerRisingEdge = triggerUse && !s_CreateMoveUse.prevTriggerUse;
		s_CreateMoveUse.prevTriggerUse = triggerUse;
		const bool newRisingEdge = newHandEdge[0] || newHandEdge[1] || triggerRisingEdge;

		if (!anyGrip && !s_CreateMoveUse.reassertNextCmd)
		{
			cmd->buttons &= ~IN_USE;
			s_CreateMoveUse.prevInUseSent = false;
			s_LastSentInUse.store(false, std::memory_order_relaxed);
			return;
		}

		// CBasePlayer::PlayerUse gates FCAP_IMPULSE_USE pickup/switch/door activation on
		// m_afButtonPressed & IN_USE (0 -> 1 rising edge). If IN_USE was already 1 on the previous CreateMove
		// while not holding an object/use-controller and a new 0 -> 1 grip edge occurs on the opposite hand,
		// drop IN_USE to 0 for 1 CUserCmd then re-assert 1 next Cmd.
		if (s_CreateMoveUse.prevInUseSent && !holding && !useCtrlBusy && newRisingEdge)
		{
			cmd->buttons &= ~IN_USE;
			s_CreateMoveUse.prevInUseSent = false;
			s_CreateMoveUse.reassertNextCmd = true;
			s_LastSentInUse.store(false, std::memory_order_relaxed);
			return;
		}

		if (s_CreateMoveUse.reassertNextCmd)
		{
			s_CreateMoveUse.reassertNextCmd = false;
			if (anyGrip)
			{
				{
					std::lock_guard<std::mutex> gripLock(s_HandGripMutex);
					if (effectiveGrip[1] && curlL && !s_HandGrip[1].curlSustained.load(std::memory_order_relaxed))
						s_HandGrip[1].latchStartMs.store(nowMs, std::memory_order_relaxed);
					if (effectiveGrip[0] && curlR && !s_HandGrip[0].curlSustained.load(std::memory_order_relaxed))
						s_HandGrip[0].latchStartMs.store(nowMs, std::memory_order_relaxed);
				}
				cmd->buttons |= IN_USE;
				s_CreateMoveUse.prevInUseSent = true;
				s_LastSentInUse.store(true, std::memory_order_relaxed);
			}
			else
			{
				cmd->buttons &= ~IN_USE;
				s_CreateMoveUse.prevInUseSent = false;
				s_LastSentInUse.store(false, std::memory_order_relaxed);
			}
			return;
		}

		cmd->buttons |= IN_USE;
		s_CreateMoveUse.prevInUseSent = true;
		s_LastSentInUse.store(true, std::memory_order_relaxed);
	}

	void OnUseInputSuspended(bool clearHandGrip, bool preserveActiveHolds)
	{
		s_LastSentInUse.store(false, std::memory_order_relaxed);
		{
			std::lock_guard<std::mutex> cmLock(s_CreateMoveUseMutex);
			s_CreateMoveUse.prevInUseSent = false;
			s_CreateMoveUse.prevTriggerUse = false;
			s_CreateMoveUse.reassertNextCmd = false;
			if (clearHandGrip)
			{
				s_CreateMoveUse.Reset();
				s_ActiveUseHoldHand[0].store(false, std::memory_order_relaxed);
				s_ActiveUseHoldHand[1].store(false, std::memory_order_relaxed);
			}
			// Require a fresh grip release before firing IN_USE after calibration/menu exit,
			// except for hands actively holding a prop or CUseController across a server pause.
			for (int h = 0; h < 2; ++h)
			{
				const bool activeHold = preserveActiveHolds && !clearHandGrip &&
					s_CreateMoveUse.handCycleActive[h] && s_CreateMoveUse.hadHoldInCycle[h];
				if (!activeHold)
					s_CreateMoveUse.blockUntilGripRelease[h] = true;
			}
		}
		if (clearHandGrip)
		{
			std::lock_guard<std::mutex> gripLock(s_HandGripMutex);
			s_HandGrip[0].Reset();
			s_HandGrip[1].Reset();
		}
	}

	bool IsDebouncedUseGripDown(VR* vr)
	{
		if (!vr || !vr->m_IsVREnabled || vr->IsCalibrationUiActive())
			return false;
		return s_LastSentInUse.load(std::memory_order_relaxed);
	}

	bool GetCalibratedHandSelectPose(
		VR* vr,
		bool physicalLeftHand,
		const Vector& eyePosition,
		Vector& outPalmSkinPos,
		Vector& outPinchPos,
		Vector& outPointDir)
	{
		LocalGripPose gp{};
		if (EvaluateHandGripPoseAtEye(vr, physicalLeftHand, eyePosition, gp))
		{
			outPalmSkinPos = gp.palmSkinWorldPos;
			outPinchPos = gp.pinchWorldPos;
			const Vector ptrFallback = physicalLeftHand ? vr->m_LeftPointerFwd : vr->m_RightPointerFwd;
			outPointDir = NormalizeSafe(
				gp.fingerDistalDir * 0.88f + gp.palmOutwardNormal * 0.22f,
				NormalizeSafe(ptrFallback, Vector(1.0f, 0.0f, 0.0f)));
			return true;
		}

		if (vr)
		{
			const Vector ptrPos = physicalLeftHand ? vr->GetLeftPointerAbsPos() : vr->GetRightPointerAbsPos();
			const Vector ptrFwd = NormalizeSafe(
				physicalLeftHand ? vr->m_LeftPointerFwd : vr->m_RightPointerFwd,
				Vector(1.0f, 0.0f, 0.0f));
			outPalmSkinPos = ptrPos;
			outPinchPos = ptrPos + ptrFwd * 1.5f;
			outPointDir = ptrFwd;
		}
		return false;
	}

	void FilterCreateMoveButtons(VR* vr, CUserCmd* cmd)
	{
		if (!vr || !vr->m_IsVREnabled || !cmd)
			return;

		// In CPlayerPickupController::Use, m_nButtons & IN_ATTACK immediately aborts UpdateObject
		// and punts the carried prop forward at player_throwforce. Suppress IN_ATTACK while holding.
		if (vr->m_IsHoldingObject)
		{
			cmd->buttons &= ~IN_ATTACK;
		}
	}
}
