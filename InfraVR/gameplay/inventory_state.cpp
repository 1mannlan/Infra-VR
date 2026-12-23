#include "inventory_internal.h"
#include "../core/finger_hysteresis.h"
#include "../core/log.h"
#include "../core/vr_math.h"
#include "../engine/game.h"
#include "../engine/offsets.h"
#include "../engine/sigscanner.h"
#include "../hands/vr_hands.h"
#include "../vr/vr_session.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <mutex>

namespace
{
	using VRMath::Dot3;
	using VRMath::Len3;
	using VRMath::LenSq3;
	using VRMath::Cross3;
	using VRMath::NormalizeSafe;
	using VRMath::WrapAngle180;
	using VRMath::DistPointToSegment;
	using namespace VRInventoryInternal;

	inline constexpr float kDeg2Rad = VRMath::kDegToRad;

	// Verified P2B * VVD bounding box centers for exact slot centering
	const Vector kCenterAABattery(0.0f, -0.80f, 0.391f);
	const Vector kCenterDBattery(-1.06f, 0.0f, 0.726f);
	const Vector kCenterCamera(1.914f, -3.719f, -0.191f);
	const Vector kCenterPhone(0.0f, 0.0f, 0.199f);
	const Vector kCenterLight(-0.039f, -0.041f, 1.359f);
	const Vector kCenterSuperLight(6.20f, 0.0f, -1.908f);

	// Interaction & physical reload thresholds (Source world units: 1u ~ 2.315 cm at VRScale=43.2)
	constexpr float kBeltGrabRadius       = 4.4f;
	constexpr float kBeltExitRadius       = 5.4f;
	constexpr float kPhoneGrabRadius      = 4.2f;
	constexpr float kPhoneExitRadius      = 5.0f;
	constexpr float kBatteryGrabRadius    = 4.0f;
	constexpr float kBatteryExitRadius    = 4.9f;
	constexpr float kHolsterRadius        = 4.8f;
	constexpr float kHolsterExitRadius    = 5.8f;
	constexpr float kReloadSnapDist       = 4.5f;

	enum class BatteryType : uint8_t
	{
		None = 0,
		D    = 1,
		AA   = 2
	};

	enum SlotId : int
	{
		Slot_None           = -1,
		Slot_BeltFlashlight = 0,
		Slot_BeltDBattery   = 1,
		Slot_BeltAABattery  = 2,
		Slot_BeltCamera     = 3,
		Slot_BeltPhone      = 4,
		Slot_Count          = 5
	};

	struct HandInventoryState
	{
		BatteryType holdingBattery = BatteryType::None;
		int hoverSlot = Slot_None;
		bool prevGripDown = false;
		bool prevDigitalGrip = false;
		bool curlArmed = false;
		bool curlLatched = false;
		bool holsterGripArmed = false;
		bool prevHoldingProp = false;
		bool blockGrabUntilRelease = false;
		bool requireHolsterZoneExit = false;
		std::chrono::steady_clock::time_point lastEquipTime{};
		bool hasHolsterHoverStart = false;
		std::chrono::steady_clock::time_point holsterHoverStart{};
		std::chrono::steady_clock::time_point holsterRegrabCooldownUntil{};
	};

	void PlayInventorySound(Game* game, const char* wavRelPath)
	{
		if (!game || !game->m_EngineClient || !wavRelPath || !wavRelPath[0])
			return;
		if (!game->m_EngineClient->IsInGame() ||
		    game->m_EngineClient->IsLevelMainMenuBackground() ||
		    game->m_EngineClient->IsPaused())
		{
			return;
		}
		char cmd[160]{};
		std::snprintf(cmd, sizeof(cmd), "play %s", wavRelPath);
		game->m_EngineClient->ClientCmd_Unrestricted(cmd);
	}

	void BuildCenteredRenderItem(
		ModelKind modelKind,
		const Vector& worldCenter,
		const Vector& axisX,
		const Vector& axisY,
		const Vector& axisZ,
		float scale,
		const Vector& localCenter,
		RenderItem& outItem)
	{
		const Vector origin = worldCenter
			- axisX * (scale * localCenter.x)
			- axisY * (scale * localCenter.y)
			- axisZ * (scale * localCenter.z);

		outItem.model = modelKind;
		outItem.worldCenter = worldCenter;
		QAngle::VectorAngles(axisX, axisZ, outItem.worldAngles);
		outItem.boneToWorld = matrix3x4_t(axisX * scale, axisY * scale, axisZ * scale, origin);
		outItem.lightingM2W = matrix3x4_t(axisX, axisY, axisZ, worldCenter);
	}

	std::mutex s_SnapMutex;
	VRInventory::ServerSnapshot s_ServerSnap{};

	std::mutex s_ActionMutex;
	VRInventory::PendingActions s_PendingActions{};

	std::atomic<bool> s_IsHoldingBattery[2]{ { false }, { false } };
	std::atomic<bool> s_IsInInventoryZone[2]{ { false }, { false } };
	std::atomic<bool> s_AppliedBatteryCurlLimits[2]{ { false }, { false } };

	void SyncBatteryFingerCurlLimits(VR* vr, int handIdx, BatteryType heldType)
	{
		const bool physLeft = (handIdx == 1);
		if (heldType != BatteryType::None)
		{
			float limits[5]{};
			VRMath::GetHeldBatteryFingerCurlLimits(heldType == BatteryType::D, limits);
			VRHands::SetFingerCurlLimits(physLeft, limits);
			s_AppliedBatteryCurlLimits[handIdx].store(true, std::memory_order_relaxed);
		}
		else if (s_AppliedBatteryCurlLimits[handIdx].exchange(false, std::memory_order_relaxed))
		{
			const bool holdingProp = vr && vr->m_IsHoldingObject && (vr->m_HoldingWithLeftHand == physLeft);
			if (!holdingProp)
				VRHands::ClearFingerCurlLimits(physLeft);
		}
	}

	std::mutex s_StateMutex;
	Vector s_LastBeltRight(0.0f, -1.0f, 0.0f);
	HandInventoryState s_Hand[2]{};
	std::chrono::steady_clock::time_point s_PhoneHolsterCooldownUntil{};
	bool s_BeltUiVisible = false;
	bool s_BeltLookDownLatched = false;

	SharedRenderState s_RenderState;

	bool EvaluateInventoryHandGrip(VR* vr, bool physicalLeft, HandInventoryState& st, bool hasInventoryTarget, bool isHolsterTarget, bool& outDigitalGrip, bool& outAutoLatchedOnHolsterEntry)
	{
		outAutoLatchedOnHolsterEntry = false;
		outDigitalGrip = physicalLeft
			? vr->PressedDigitalAction(vr->m_ActionLeftGrip)
			: vr->PressedDigitalAction(vr->m_ActionRightGrip);

		const bool holdingBatt = (st.holdingBattery != BatteryType::None);
		const int skelState = (physicalLeft ? vr->m_SkeletalTrackingStateLeft : vr->m_SkeletalTrackingStateRight)
			.load(std::memory_order_acquire);
		// Require tracked/estimated positive skeletal state (> 0, not != 0 which matched -1).
		if (skelState > 0)
		{
			const float* curls = physicalLeft ? vr->m_LeftFingerCurl : vr->m_RightFingerCurl;
			const VRFingerHysteresis::FingerCurlMetrics metrics = VRFingerHysteresis::ComputeFingerCurlMetrics(curls);
			const VRFingerHysteresis::FingerCurlHysteresisConfig kInvCurlCfg{
				0.56f,
				0.74f,
				isHolsterTarget ? 0.46f : 0.52f,
				2
			};

			if (st.curlLatched)
			{
				const auto ev = VRFingerHysteresis::StepFingerCurlHysteresis(metrics, kInvCurlCfg, st.curlArmed, st.curlLatched);
				if (ev == VRFingerHysteresis::FingerCurlHysteresisEvent::None && (!holdingBatt && !hasInventoryTarget))
				{
					st.curlLatched = false;
					st.curlArmed = (metrics.meanMRP <= kInvCurlCfg.armMaxMeanMRP);
				}
			}
			else if (isHolsterTarget && !holdingBatt && metrics.meanMRP >= 0.62f)
			{
				st.curlArmed = false;
				st.curlLatched = true;
				outAutoLatchedOnHolsterEntry = true;
			}
			else
			{
				const auto ev = VRFingerHysteresis::StepFingerCurlHysteresis(metrics, kInvCurlCfg, st.curlArmed, st.curlLatched);
				if (ev == VRFingerHysteresis::FingerCurlHysteresisEvent::Engaged && !hasInventoryTarget)
					st.curlLatched = false;
			}
		}
		else
		{
			st.curlArmed = false;
			st.curlLatched = false;
		}

		return outDigitalGrip || st.curlLatched;
	}
}

namespace VRInventoryInternal
{
	SharedRenderState& GetSharedRenderState()
	{
		return s_RenderState;
	}

	void ClearSharedRenderState()
	{
		std::lock_guard<std::mutex> lock(s_RenderState.frameMutex);
		s_RenderState.renderItemCount = 0;
		s_RenderState.publishedRenderItemCount.store(0, std::memory_order_relaxed);
		s_RenderState.badgeCount = 0;
		s_RenderState.markerCount = 0;
		s_RenderState.ledPulseBright = false;
		s_RenderState.activeEye.store(0, std::memory_order_relaxed);
		s_RenderState.renderedThisEye.store(false, std::memory_order_relaxed);
		s_RenderState.sawDrawViewModelsThisEye.store(false, std::memory_order_relaxed);
		s_RenderState.sawViewModelThisEye.store(false, std::memory_order_relaxed);
		s_RenderState.sawViewModelCurrentFrame.store(false, std::memory_order_relaxed);
		s_RenderState.sawViewModelLastCompletedFrame.store(false, std::memory_order_relaxed);
		s_RenderState.inInventoryDME.store(false, std::memory_order_relaxed);
	}
}

namespace VRInventory
{
	void PublishServerSnapshot(const ServerSnapshot& snap)
	{
		std::lock_guard<std::mutex> lock(s_SnapMutex);
		s_ServerSnap = snap;
	}

	ServerSnapshot GetSnapshot()
	{
		std::lock_guard<std::mutex> lock(s_SnapMutex);
		return s_ServerSnap;
	}

	PendingActions ConsumePendingActions()
	{
		std::lock_guard<std::mutex> lock(s_ActionMutex);
		PendingActions out = s_PendingActions;
		s_PendingActions = PendingActions{};
		return out;
	}

	void Reset()
	{
		{
			std::lock_guard<std::mutex> lock(s_SnapMutex);
			s_ServerSnap = ServerSnapshot{};
		}
		{
			std::lock_guard<std::mutex> lock(s_ActionMutex);
			s_PendingActions = PendingActions{};
		}
		{
			std::lock_guard<std::mutex> stLock(s_StateMutex);
			s_LastBeltRight = Vector(0.0f, -1.0f, 0.0f);
			s_Hand[0] = HandInventoryState{};
			s_Hand[1] = HandInventoryState{};
			s_PhoneHolsterCooldownUntil = std::chrono::steady_clock::time_point{};
			s_BeltUiVisible = false;
			s_BeltLookDownLatched = false;
		}
		if (Game* game = Game::Get(); game && game->m_VR)
			game->m_VR->m_BeltAnchorRef = {};
		ClearSharedRenderState();
		ClearModelCache();
		s_IsHoldingBattery[0].store(false, std::memory_order_relaxed);
		s_IsHoldingBattery[1].store(false, std::memory_order_relaxed);
		s_IsInInventoryZone[0].store(false, std::memory_order_relaxed);
		s_IsInInventoryZone[1].store(false, std::memory_order_relaxed);
		VR* resetVr = (Game::Get() ? Game::Get()->m_VR : nullptr);
		SyncBatteryFingerCurlLimits(resetVr, 0, BatteryType::None);
		SyncBatteryFingerCurlLimits(resetVr, 1, BatteryType::None);
	}

	bool IsHandHoldingBattery(bool physicalLeftHand)
	{
		return s_IsHoldingBattery[physicalLeftHand ? 1 : 0].load(std::memory_order_relaxed);
	}

	bool IsHandInInventoryZone(bool physicalLeftHand)
	{
		return s_IsInInventoryZone[physicalLeftHand ? 1 : 0].load(std::memory_order_relaxed);
	}

	void UpdateFrame(const Vector& eyeOrigin, const QAngle& eyeAngles)
	{
		Game* game = Game::Get();
		VR* vr = game ? game->m_VR : nullptr;

		if (!vr || !vr->m_IsVREnabled || vr->m_In3DViewControlMenu || !game->m_EngineClient ||
		    !game->m_EngineClient->IsInGame() || game->m_EngineClient->IsLevelMainMenuBackground())
		{
			Reset();
			return;
		}

		auto resetHandStatesPreservingHeldGrip = [&]()
		{
			const bool dig[2] = {
				vr->PressedDigitalAction(vr->m_ActionRightGrip),
				vr->PressedDigitalAction(vr->m_ActionLeftGrip)
			};
			{
				std::lock_guard<std::mutex> stLock(s_StateMutex);
				for (int h = 0; h < 2; ++h)
				{
					const bool physLeft = (h == 1);
					const bool prevRequireExit = s_Hand[h].requireHolsterZoneExit;
					const auto prevLastEquip = s_Hand[h].lastEquipTime;
					const auto prevRegrabCooldown = s_Hand[h].holsterRegrabCooldownUntil;
					const bool prevCurlLatched = s_Hand[h].curlLatched;

					bool curlHeld = false;
					const int skelState = (physLeft ? vr->m_SkeletalTrackingStateLeft : vr->m_SkeletalTrackingStateRight)
						.load(std::memory_order_acquire);
					if (skelState > 0)
					{
						const float* curls = physLeft ? vr->m_LeftFingerCurl : vr->m_RightFingerCurl;
						const VRFingerHysteresis::FingerCurlMetrics metrics = VRFingerHysteresis::ComputeFingerCurlMetrics(curls);
						curlHeld = (prevCurlLatched && metrics.meanMRP > 0.46f) || (metrics.meanMRP >= 0.56f);
					}
					const bool effectiveGrip = dig[h] || curlHeld;

					s_Hand[h] = HandInventoryState{};
					s_Hand[h].prevGripDown = effectiveGrip;
					s_Hand[h].prevDigitalGrip = dig[h];
					s_Hand[h].curlLatched = curlHeld;
					s_Hand[h].blockGrabUntilRelease = effectiveGrip;
					s_Hand[h].requireHolsterZoneExit = prevRequireExit;
					s_Hand[h].lastEquipTime = prevLastEquip;
					s_Hand[h].holsterRegrabCooldownUntil = prevRegrabCooldown;
				}
				s_BeltUiVisible = false;
				s_BeltLookDownLatched = false;
			}
		};

		auto clearPublishedRenderItemsAndZones = [&](bool clearBatteryFlags)
		{
			{
				std::lock_guard<std::mutex> lock(s_RenderState.frameMutex);
				s_RenderState.renderItemCount = 0;
				s_RenderState.publishedRenderItemCount.store(0, std::memory_order_relaxed);
				s_RenderState.badgeCount = 0;
				s_RenderState.markerCount = 0;
			}
			if (clearBatteryFlags)
			{
				s_IsHoldingBattery[0].store(false, std::memory_order_relaxed);
				s_IsHoldingBattery[1].store(false, std::memory_order_relaxed);
				SyncBatteryFingerCurlLimits(vr, 0, BatteryType::None);
				SyncBatteryFingerCurlLimits(vr, 1, BatteryType::None);
			}
			else
			{
				BatteryType held0 = BatteryType::None;
				BatteryType held1 = BatteryType::None;
				{
					std::lock_guard<std::mutex> stLock(s_StateMutex);
					held0 = s_Hand[0].holdingBattery;
					held1 = s_Hand[1].holdingBattery;
					s_IsHoldingBattery[0].store(held0 != BatteryType::None, std::memory_order_relaxed);
					s_IsHoldingBattery[1].store(held1 != BatteryType::None, std::memory_order_relaxed);
				}
				SyncBatteryFingerCurlLimits(vr, 0, held0);
				SyncBatteryFingerCurlLimits(vr, 1, held1);
			}
			s_IsInInventoryZone[0].store(false, std::memory_order_relaxed);
			s_IsInInventoryZone[1].store(false, std::memory_order_relaxed);
		};

		const bool isPaused = game->m_EngineClient->IsPaused();
		const bool phonePauseHolsterOnly = isPaused && vr->m_PhoneEquipped && !vr->Is2DSubMenuVisible();
		const bool phoneOpeningTransition = isPaused && vr->m_PauseOpenRequested && !vr->m_PhoneEquipped && !vr->Is2DSubMenuVisible();
		if (phoneOpeningTransition && !vr->IsCalibrationUiActive())
		{
			clearPublishedRenderItemsAndZones(false);
			return;
		}
		if (isPaused && !phonePauseHolsterOnly)
		{
			resetHandStatesPreservingHeldGrip();
			clearPublishedRenderItemsAndZones(true);
			return;
		}

		const bool beltEnabled = vr->IsHolsterMode();

		// Latch LED blink phase once per frame (also in Classic mode for the flashlight tailcap battery LED ring).
		const auto nowSteadyOuter = std::chrono::steady_clock::now();
		const auto nowMsOuter = std::chrono::duration_cast<std::chrono::milliseconds>(nowSteadyOuter.time_since_epoch()).count();
		const bool ledPulseBright = ((nowMsOuter % 420LL) < 220LL);

		if (!beltEnabled)
		{
			resetHandStatesPreservingHeldGrip();
			clearPublishedRenderItemsAndZones(true);
			std::lock_guard<std::mutex> rLock(s_RenderState.frameMutex);
			s_RenderState.ledPulseBright = ledPulseBright;
			return;
		}

		const ServerSnapshot snap = GetSnapshot();
		if (snap.valid && !snap.playerAlive)
		{
			resetHandStatesPreservingHeldGrip();
			clearPublishedRenderItemsAndZones(true);
			return;
		}
		const VRHands::ViewModelLensInfo lensSnap = VRHands::GetViewModelLensSnapshot();

		RenderItem localItems[kMaxRenderItems]{};
		int localItemCount = 0;
		BadgeItem localBadges[kMaxBadges]{};
		int localBadgeCount = 0;
		HolsterMarker localMarkers[kMaxMarkers]{};
		int localMarkerCount = 0;

		{
			std::lock_guard<std::mutex> stLock(s_StateMutex);

			const auto nowSteady = nowSteadyOuter;

			// 1. Live HMD-Locked Torso Anchor
			const float cmUnits = 0.01f * vr->GetSafeVRScale();
			Vector hmdCenter = vr->m_SetupOrigin + vr->m_HmdPosRelative;
			if (LenSq3(hmdCenter) < 1e-4f)
				hmdCenter = eyeOrigin;

			const float hmdPitch = WrapAngle180(eyeAngles.x);
			Vector hmdFwd{}, hmdRight{}, hmdUpVec{};
			QAngle::AngleVectors(eyeAngles, &hmdFwd, &hmdRight, &hmdUpVec);
			const Vector horizRight(hmdRight.x, hmdRight.y, 0.0f);
			if (LenSq3(horizRight) > 1e-4f)
				s_LastBeltRight = NormalizeSafe(horizRight, s_LastBeltRight);

			const Vector torsoCol = hmdCenter - (hmdFwd * 7.5f + hmdUpVec * 15.0f) * cmUnits;
			const float beltRefWorldZ = VRCalibration::ComputeBeltReferenceWorldZ(
				vr->m_BeltAnchorRef,
				vr->m_SetupOrigin.z,
				hmdCenter,
				hmdFwd,
				hmdUpVec,
				hmdPitch,
				cmUnits,
				!vr->IsCalibrationUiActive());
			const float beltDropUnits = std::clamp(vr->GetEffectiveBeltHeightOffsetCm(), 10.0f, 130.0f) * cmUnits;
			const Vector beltUp(0.0f, 0.0f, 1.0f);
			const Vector beltRight = s_LastBeltRight;
			const Vector beltFwd = NormalizeSafe(Cross3(beltUp, beltRight), Vector(1.0f, 0.0f, 0.0f));
			const Vector beltOrigin(torsoCol.x, torsoCol.y, beltRefWorldZ - beltDropUnits);

			const float mirrorSign = vr->m_LeftHanded ? -1.0f : 1.0f;
			const bool flPhysLeft  = !vr->m_LeftHanded;
			const bool camPhysLeft = vr->m_LeftHanded;

			// Belt slot world positions
			constexpr float kBeltTiltRad = 18.0f * kDeg2Rad;
			const float cTilt = std::cos(kBeltTiltRad);
			const float sTilt = std::sin(kBeltTiltRad);
			const Vector beltFwdTilted = beltFwd * cTilt - beltUp * sTilt;
			const Vector beltUpTilted  = beltUp  * cTilt + beltFwd * sTilt;
			const Vector beltArcPivot  = beltOrigin + beltFwd * 6.3f;
			const Vector posBeltFlashlight = beltArcPivot - beltRight * (6.8f * mirrorSign) - beltFwdTilted * 0.9f - beltUpTilted * 0.2f;
			const Vector posBeltDBattery   = beltArcPivot - beltRight * (2.5f * mirrorSign) + beltFwdTilted * 0.9f;
			const Vector posBeltAABattery  = beltArcPivot + beltRight * (2.5f * mirrorSign) + beltFwdTilted * 0.9f;
			const Vector posBeltCamera     = beltArcPivot + beltRight * (8.4f * mirrorSign) - beltFwdTilted * 0.9f - beltUpTilted * 0.2f;
			const Vector posBeltPhone      = posBeltCamera
				- beltUp * (10.0f * cmUnits)
				- beltFwd * (9.5f * cmUnits)
				- beltRight * (1.5f * cmUnits * mirrorSign);
			const Vector beltFlashlightLensDir(0.0f, 0.0f, -1.0f);

			const int flSlot  = flPhysLeft ? 1 : 0;
			const int camSlot = camPhysLeft ? 1 : 0;
			VRHandGripPose handGripPose[2]{};
			bool haveHandPose[2]{ false, false };
			haveHandPose[flSlot]  = VRHands::ComputeHandGripPose(vr, flPhysLeft,  vr->m_SetupOrigin, handGripPose[flSlot],  false) && handGripPose[flSlot].valid;
			haveHandPose[camSlot] = VRHands::ComputeHandGripPose(vr, camPhysLeft, vr->m_SetupOrigin, handGripPose[camSlot], false) && handGripPose[camSlot].valid;
			VRHandGripPose visualHandPose[2]{};
			bool haveVisualHandPose[2]{ false, false };
			haveVisualHandPose[flSlot]  = VRHands::ComputeHandGripPose(vr, flPhysLeft,  vr->m_SetupOrigin, visualHandPose[flSlot],  true) && visualHandPose[flSlot].valid;
			haveVisualHandPose[camSlot] = VRHands::ComputeHandGripPose(vr, camPhysLeft, vr->m_SetupOrigin, visualHandPose[camSlot], true) && visualHandPose[camSlot].valid;
			const VRHandGripPose& flWristHp  = handGripPose[flSlot];
			const VRHandGripPose& camWristHp = handGripPose[camSlot];
			const bool haveFlWristPose  = haveHandPose[flSlot];
			const bool haveCamWristPose = haveHandPose[camSlot];

			const float sincePauseOpenSec = std::chrono::duration<float>(nowSteady - vr->m_PauseOpenedAt).count();
			const bool phoneOpeningPending = vr->m_PauseOpenRequested && sincePauseOpenSec >= 0.0f && sincePauseOpenSec < 2.0f;
			bool canOpenPhoneMenu = true;
			if (game->m_Offsets && game->m_Offsets->ShouldUsePhonePause.address)
			{
				const void* pauseFnPtr = reinterpret_cast<const void*>(game->m_Offsets->ShouldUsePhonePause.address);
				SigScanner::ClientRanges().Update(game->m_BaseClient);
				if (SigScanner::ClientRanges().IsCode(pauseFnPtr, 4u, true))
				{
					typedef bool(__cdecl* tShouldUsePhonePause)();
					canOpenPhoneMenu = reinterpret_cast<tShouldUsePhonePause>(game->m_Offsets->ShouldUsePhonePause.address)();
				}
			}
			const bool phoneHolsterCooldown = (nowSteady < s_PhoneHolsterCooldownUntil);

			const bool showBeltFlashlight = !phonePauseHolsterOnly && beltEnabled && snap.valid && snap.hasFlashlight && !vr->m_FlashlightEquipped;
			const bool showBeltCamera     = !phonePauseHolsterOnly && beltEnabled && snap.valid && snap.hasCamera && (vr->m_RightHandEmpty || vr->m_PhoneEquipped);
			const bool showBeltPhone      = !phonePauseHolsterOnly && beltEnabled && snap.valid && canOpenPhoneMenu && !vr->m_PhoneEquipped && !phoneOpeningPending;

			const bool canHolsterFlashlight = !phonePauseHolsterOnly && beltEnabled && snap.valid && vr->m_FlashlightEquipped;
			const bool canHolsterCamera     = !phonePauseHolsterOnly && beltEnabled && snap.valid && !vr->m_RightHandEmpty && !vr->m_PhoneEquipped;
			const bool canHolsterPhone      = beltEnabled && vr->m_PhoneEquipped && (isPaused || vr->m_PauseOpenRequested) && !vr->Is2DSubMenuVisible();

			Vector handGrabCenter[2]{};
			for (int h = 0; h < 2; ++h)
			{
				const bool physLeft = (h == 1);
				if (haveHandPose[h])
				{
					handGrabCenter[h] = (handGripPose[h].palmSkinWorldPos + handGripPose[h].pinchWorldPos) * 0.5f;
				}
				else
				{
					const Vector ptrPos = physLeft ? vr->GetLeftPointerAbsPos() : vr->GetRightPointerAbsPos();
					const Vector ptrFwd = NormalizeSafe(
						physLeft ? vr->m_LeftPointerFwd : vr->m_RightPointerFwd,
						Vector(1.0f, 0.0f, 0.0f));
					handGrabCenter[h] = ptrPos + ptrFwd * 0.75f;
				}
			}

			PendingActions frameActions{};
			bool anyActionProduced = false;

			// 2. Per-Hand Inventory Zone Evaluation, Grab, Instant Reload, Holster & Loss Protection
			// Keep belt rendered during active calibration or stick-click gestures, but suppress belt grabs/holsters
			// on any calibrating or stick-click-held hand so L3+R3 belt sizing and L3/R3+Grip hand calibration never
			// accidentally draw or holster gear.
			const bool leftStickDown  = vr->PressedDigitalAction(vr->m_ActionLeftStickClick);
			const bool rightStickDown = vr->PressedDigitalAction(vr->m_ActionRightStickClick);
			const bool stickChordDown = leftStickDown && rightStickDown;
			for (int h = 0; h < 2; ++h)
			{
				const bool physLeft = (h == 1);
				HandInventoryState& st = s_Hand[h];

				const bool handCalBlocked = vr->IsCalibrationUiActive() ||
					((vr->m_HoldingCalChordLeft || vr->m_HoldingCalChordRight ||
					  stickChordDown || (physLeft ? leftStickDown : rightStickDown)) &&
					 st.holdingBattery == BatteryType::None);
				if (handCalBlocked)
				{
					st.hoverSlot = Slot_None;
					st.holsterGripArmed = false;
					st.hasHolsterHoverStart = false;
					s_IsInInventoryZone[h].store(false, std::memory_order_relaxed);
					bool tmpDig = false;
					bool tmpAuto = false;
					const bool curGrip = EvaluateInventoryHandGrip(vr, physLeft, st, false, false, tmpDig, tmpAuto);
					if (st.holdingBattery != BatteryType::None && (vr->IsCalibrationUiActive() || !curGrip))
					{
						st.holdingBattery = BatteryType::None;
						s_IsHoldingBattery[h].store(false, std::memory_order_relaxed);
					}
					st.prevHoldingProp = vr->m_IsHoldingObject && (vr->m_HoldingWithLeftHand == physLeft);
					st.prevGripDown = curGrip;
					st.prevDigitalGrip = tmpDig;
					if (curGrip)
						st.blockGrabUntilRelease = true;
					continue;
				}

				const bool isCamHand = (physLeft == vr->m_LeftHanded);
				const bool isBare = isCamHand
					? (vr->m_RightHandEmpty && !vr->m_PhoneEquipped)
					: (!vr->m_FlashlightEquipped);
				const bool holdingProp = vr->m_IsHoldingObject && (vr->m_HoldingWithLeftHand == physLeft);

				// Subtract any cell already held by the opposite hand so one reserve battery cannot be duplicated.
				const int otherH = 1 - h;
				const int otherHeldD  = (s_Hand[otherH].holdingBattery == BatteryType::D) ? 1 : 0;
				const int otherHeldAA = (s_Hand[otherH].holdingBattery == BatteryType::AA) ? 1 : 0;
				const int availDForHand  = std::max(0, snap.dBatteryReserve - otherHeldD);
				const int availAAForHand = std::max(0, snap.aaBatteryReserve - otherHeldAA);

				const bool batteryDepleted =
					(st.holdingBattery == BatteryType::D  && (!snap.valid || availDForHand <= 0)) ||
					(st.holdingBattery == BatteryType::AA && (!snap.valid || availAAForHand <= 0));

				// Drop any held reserve cell whenever the hand is no longer bare (!isBare) or reserve reached <= 0.
				if ((holdingProp || phonePauseHolsterOnly || !isBare || batteryDepleted) && st.holdingBattery != BatteryType::None)
				{
					st.holdingBattery = BatteryType::None;
					s_IsHoldingBattery[h].store(false, std::memory_order_relaxed);
				}

				struct SlotCandidate
				{
					int id;
					Vector pos;
					float enterRad;
					float exitRad;
					bool isHolster;
				};
				SlotCandidate cands[Slot_Count]{};
				int candCount = 0;

				if (!holdingProp)
				{
					if (st.holdingBattery == BatteryType::D)
					{
						if (!phonePauseHolsterOnly && beltEnabled && snap.valid)
							cands[candCount++] = { Slot_BeltDBattery, posBeltDBattery, kBatteryGrabRadius, kBatteryExitRadius, false };
					}
					else if (st.holdingBattery == BatteryType::AA)
					{
						if (!phonePauseHolsterOnly && beltEnabled && snap.valid)
							cands[candCount++] = { Slot_BeltAABattery, posBeltAABattery, kBatteryGrabRadius, kBatteryExitRadius, false };
					}
					else if (isBare)
					{
						if (!isCamHand && showBeltFlashlight)
							cands[candCount++] = { Slot_BeltFlashlight, posBeltFlashlight, kBeltGrabRadius, kBeltExitRadius, false };
						if (isCamHand && showBeltCamera && vr->m_RightHandEmpty)
							cands[candCount++] = { Slot_BeltCamera, posBeltCamera, kBeltGrabRadius, kBeltExitRadius, false };
						if (isCamHand && showBeltPhone && !phoneHolsterCooldown && vr->m_RightHandEmpty)
							cands[candCount++] = { Slot_BeltPhone, posBeltPhone, kPhoneGrabRadius, kPhoneExitRadius, false };
						if (!phonePauseHolsterOnly && beltEnabled && snap.valid && availDForHand > 0)
							cands[candCount++] = { Slot_BeltDBattery, posBeltDBattery, kBatteryGrabRadius, kBatteryExitRadius, false };
						if (!phonePauseHolsterOnly && beltEnabled && snap.valid && availAAForHand > 0)
							cands[candCount++] = { Slot_BeltAABattery, posBeltAABattery, kBatteryGrabRadius, kBatteryExitRadius, false };
					}
					else
					{
						if (st.requireHolsterZoneExit)
						{
							const Vector ownHolsterPos = isCamHand
								? (vr->m_PhoneEquipped ? posBeltPhone : posBeltCamera)
								: posBeltFlashlight;
							const float sinceEquipMs = std::chrono::duration<float, std::milli>(nowSteady - st.lastEquipTime).count();
							if (sinceEquipMs >= 450.0f && Len3(handGrabCenter[h] - ownHolsterPos) > (kHolsterExitRadius + 1.2f))
								st.requireHolsterZoneExit = false;
						}
						if (!st.requireHolsterZoneExit)
						{
							if (!isCamHand && canHolsterFlashlight)
								cands[candCount++] = { Slot_BeltFlashlight, posBeltFlashlight, kHolsterRadius, kHolsterExitRadius, true };
							if (isCamHand && canHolsterCamera)
								cands[candCount++] = { Slot_BeltCamera, posBeltCamera, kHolsterRadius, kHolsterExitRadius, true };
							if (isCamHand && canHolsterPhone)
								cands[candCount++] = { Slot_BeltPhone, posBeltPhone, kHolsterRadius, kHolsterExitRadius, true };
						}
					}
				}

				int bestSlot = Slot_None;
				bool bestIsHolster = false;
				float bestDist = 1e9f;
				for (int ci = 0; ci < candCount; ++ci)
				{
					const float d = Len3(handGrabCenter[h] - cands[ci].pos);
					const float thresh = (st.hoverSlot == cands[ci].id) ? cands[ci].exitRad : cands[ci].enterRad;
					if (d <= thresh && d < bestDist)
					{
						bestDist = d;
						bestSlot = cands[ci].id;
						bestIsHolster = cands[ci].isHolster;
					}
				}

				const bool inZone = (bestSlot != Slot_None);
				s_IsInInventoryZone[h].store(inZone, std::memory_order_relaxed);

				if (bestSlot != Slot_None && bestSlot != st.hoverSlot)
					vr->TriggerHapticPulseOnHand(physLeft, 750, 0.08f);
				st.hoverSlot = bestSlot;

				bool digitalGrip = false;
				bool autoLatchedOnHolsterEntry = false;
				const bool gripDown = EvaluateInventoryHandGrip(vr, physLeft, st, inZone, bestIsHolster, digitalGrip, autoLatchedOnHolsterEntry);
				const bool gripJustPressed        = gripDown && !st.prevGripDown;
				const bool gripJustReleased       = !gripDown && st.prevGripDown;
				const bool digitalGripJustPressed = digitalGrip && !st.prevDigitalGrip;
				const bool freshCurlGripPressed   = gripJustPressed && !autoLatchedOnHolsterEntry;
				const bool holsterRegrabCooldown  = (nowSteady < st.holsterRegrabCooldownUntil);

				if (!gripDown)
					st.blockGrabUntilRelease = false;

				if (st.holdingBattery != BatteryType::None)
				{
					if (!gripDown)
					{
						st.holdingBattery = BatteryType::None;
						s_IsHoldingBattery[h].store(false, std::memory_order_relaxed);
						st.curlLatched = false;
						st.curlArmed = false;
						st.blockGrabUntilRelease = true;
						vr->TriggerHapticPulseOnHand(physLeft, 650, 0.16f);
					}
					else
					{
						const VRHandGripPose& reloadHp = haveVisualHandPose[h] ? visualHandPose[h] : handGripPose[h];
						const bool haveReloadHp = haveVisualHandPose[h] || haveHandPose[h];
						const Vector palmCtr = haveReloadHp
							? (reloadHp.palmSkinWorldPos - reloadHp.thumbRadialDir * std::fabs(reloadHp.palmSkinLocal.z))
							: handGrabCenter[h];
						const VRMath::HeldBatteryLayout heldLayout = VRMath::BuildHeldBatteryLayout(
							st.holdingBattery == BatteryType::D,
							palmCtr,
							haveReloadHp ? reloadHp.thumbRadialDir    : beltRight,
							haveReloadHp ? reloadHp.fingerDistalDir   : beltFwd,
							haveReloadHp ? reloadHp.palmOutwardNormal : beltUp);
						const Vector heldPos = heldLayout.groupCenter;
						if (st.holdingBattery == BatteryType::D &&
						    vr->m_FlashlightEquipped &&
						    snap.valid &&
						    !snap.flashlightBroken &&
						    snap.flashlightBattery < 100 &&
						    !snap.hasSuperFlashlight)
						{
							const Vector tipFront = heldPos + heldLayout.stackAxis * (heldLayout.halfSpan * 0.90f);
							const Vector tipBack  = heldPos - heldLayout.stackAxis * (heldLayout.halfSpan * 0.90f);
							float flDist = 1e9f;
							if (lensSnap.tailUpdated)
							{
								flDist = std::min({
									DistPointToSegment(heldPos,  lensSnap.tailPos, lensSnap.pos),
									DistPointToSegment(tipFront, lensSnap.tailPos, lensSnap.pos),
									DistPointToSegment(tipBack,  lensSnap.tailPos, lensSnap.pos)
								});
							}
							else if (haveFlWristPose)
							{
								flDist = Len3(heldPos - flWristHp.gripWorldPos);
							}

							if (flDist <= kReloadSnapDist)
							{
								frameActions.instantReloadFlashlight = true;
								anyActionProduced = true;
								st.holdingBattery = BatteryType::None;
								s_IsHoldingBattery[h].store(false, std::memory_order_relaxed);
								st.blockGrabUntilRelease = true;
								PlayInventorySound(game, "items/batterypack_001.wav");
								vr->TriggerHapticPulseOnHand(true,  900, 0.85f);
								vr->TriggerHapticPulseOnHand(false, 900, 0.85f);
							}
						}
						else if (st.holdingBattery == BatteryType::AA &&
						         !vr->m_RightHandEmpty &&
						         !vr->m_PhoneEquipped &&
						         snap.valid &&
						         snap.cameraBattery < 100)
						{
							float camDist = 1e9f;
							if (lensSnap.cameraUpdated)
								camDist = Len3(heldPos - lensSnap.camBodyPos);
							else if (haveCamWristPose)
								camDist = Len3(heldPos - camWristHp.gripWorldPos);

							if (camDist <= kReloadSnapDist)
							{
								frameActions.instantReloadCamera = true;
								anyActionProduced = true;
								st.holdingBattery = BatteryType::None;
								s_IsHoldingBattery[h].store(false, std::memory_order_relaxed);
								st.blockGrabUntilRelease = true;
								PlayInventorySound(game, "items/batterypack_001.wav");
								vr->TriggerHapticPulseOnHand(true,  900, 0.85f);
								vr->TriggerHapticPulseOnHand(false, 900, 0.85f);
							}
						}
					}
				}
				else if (!holdingProp && !st.prevHoldingProp && !st.blockGrabUntilRelease && !holsterRegrabCooldown)
				{
					if (bestSlot != Slot_None && !bestIsHolster && gripJustPressed)
					{
						switch (bestSlot)
						{
						case Slot_BeltFlashlight:
						{
							if (haveHandPose[h])
							{
								const float gripDot = Dot3(handGripPose[h].thumbRadialDir, beltFlashlightLensDir);
								vr->m_FlashlightOverhandGrip = (gripDot > 0.0f);
							}
							else
							{
								vr->m_FlashlightOverhandGrip = false;
							}
							VRHands::ResetFlashlightGripAnim();
							frameActions.equipFlashlight = true;
							anyActionProduced = true;
							st.blockGrabUntilRelease = true;
							st.requireHolsterZoneExit = true;
							st.lastEquipTime = nowSteady;
							st.holsterGripArmed = false;
							st.hasHolsterHoverStart = false;
							vr->TriggerHapticPulseOnHand(physLeft, 850, 0.50f);
							break;
						}
						case Slot_BeltCamera:
						{
							frameActions.equipCamera = true;
							anyActionProduced = true;
							st.blockGrabUntilRelease = true;
							st.requireHolsterZoneExit = true;
							st.lastEquipTime = nowSteady;
							st.holsterGripArmed = false;
							st.hasHolsterHoverStart = false;
							vr->TriggerHapticPulseOnHand(physLeft, 850, 0.50f);
							break;
						}
						case Slot_BeltPhone:
						{
							vr->OpenPhonePauseMenu();
							st.blockGrabUntilRelease = true;
							st.requireHolsterZoneExit = true;
							st.lastEquipTime = nowSteady;
							st.holsterGripArmed = false;
							st.hasHolsterHoverStart = false;
							vr->TriggerHapticPulseOnHand(physLeft, 850, 0.50f);
							break;
						}
						case Slot_BeltDBattery:
						{
							if (availDForHand > 0)
							{
								st.holdingBattery = BatteryType::D;
								s_IsHoldingBattery[h].store(true, std::memory_order_relaxed);
								vr->TriggerHapticPulseOnHand(physLeft, 800, 0.40f);
								VRLog::Debug("Inventory: hand=%d grabbed D battery (fallback=%d, availD=%d)",
									h, IsModelUsingFallback(ModelKind::DBatterySingle) ? 1 : 0, availDForHand);
							}
							break;
						}
						case Slot_BeltAABattery:
						{
							if (availAAForHand > 0)
							{
								st.holdingBattery = BatteryType::AA;
								s_IsHoldingBattery[h].store(true, std::memory_order_relaxed);
								vr->TriggerHapticPulseOnHand(physLeft, 800, 0.40f);
								VRLog::Debug("Inventory: hand=%d grabbed AA battery (fallback=%d, availAA=%d)",
									h, IsModelUsingFallback(ModelKind::AABatterySingle) ? 1 : 0, availAAForHand);
							}
							break;
						}
						default:
							break;
						}
					}
				}

				if (bestSlot != Slot_None && bestIsHolster && !holdingProp && !st.prevHoldingProp)
				{
					if (!st.hasHolsterHoverStart)
					{
						st.hasHolsterHoverStart = true;
						st.holsterHoverStart = nowSteady;
					}
					const float hoverMs = std::chrono::duration<float, std::milli>(nowSteady - st.holsterHoverStart).count();

					const bool holsterPressTrigger   = !st.blockGrabUntilRelease && (digitalGripJustPressed || freshCurlGripPressed);
					const bool holsterReleaseTrigger = gripJustReleased && st.holsterGripArmed && (st.prevDigitalGrip || hoverMs >= 60.0f);
					if (holsterPressTrigger || holsterReleaseTrigger)
					{
						st.holsterGripArmed = false;
						st.hasHolsterHoverStart = false;
						st.blockGrabUntilRelease = true;
						st.holsterRegrabCooldownUntil = nowSteady + std::chrono::milliseconds(400);
						if (bestSlot == Slot_BeltFlashlight && vr->m_FlashlightEquipped)
						{
							frameActions.holsterFlashlight = true;
							anyActionProduced = true;
							vr->TriggerHapticPulseOnHand(physLeft, 750, 0.38f);
						}
						else if (bestSlot == Slot_BeltCamera && !vr->m_RightHandEmpty && !vr->m_PhoneEquipped)
						{
							frameActions.holsterCamera = true;
							anyActionProduced = true;
							vr->TriggerHapticPulseOnHand(physLeft, 750, 0.38f);
						}
						else if (bestSlot == Slot_BeltPhone && vr->m_PhoneEquipped)
						{
							vr->ClosePhonePauseMenu();
							s_PhoneHolsterCooldownUntil = nowSteady + std::chrono::milliseconds(600);
							vr->TriggerHapticPulseOnHand(physLeft, 750, 0.38f);
						}
					}
					else if (gripDown)
					{
						st.holsterGripArmed = true;
					}
				}
				else
				{
					st.holsterGripArmed = false;
					st.hasHolsterHoverStart = false;
				}

				st.prevGripDown = gripDown;
				st.prevDigitalGrip = digitalGrip;
				st.prevHoldingProp = holdingProp;
			}

			if (anyActionProduced)
			{
				std::lock_guard<std::mutex> actLock(s_ActionMutex);
				if (frameActions.equipFlashlight)         s_PendingActions.equipFlashlight = true;
				if (frameActions.holsterFlashlight)       s_PendingActions.holsterFlashlight = true;
				if (frameActions.equipCamera)             s_PendingActions.equipCamera = true;
				if (frameActions.holsterCamera)           s_PendingActions.holsterCamera = true;
				if (frameActions.instantReloadCamera)     s_PendingActions.instantReloadCamera = true;
				if (frameActions.instantReloadFlashlight) s_PendingActions.instantReloadFlashlight = true;
			}

			// Available reserve remaining after subtracting batteries actively held in either hand
			const int heldDCount  = ((s_Hand[0].holdingBattery == BatteryType::D) ? 1 : 0) + ((s_Hand[1].holdingBattery == BatteryType::D) ? 1 : 0);
			const int heldAACount = ((s_Hand[0].holdingBattery == BatteryType::AA) ? 1 : 0) + ((s_Hand[1].holdingBattery == BatteryType::AA) ? 1 : 0);
			const int availDTotal  = std::max(0, snap.dBatteryReserve - heldDCount);
			const int availAATotal = std::max(0, snap.aaBatteryReserve - heldAACount);

			const bool showBeltDBattery   = !phonePauseHolsterOnly && beltEnabled && snap.valid && (availDTotal > 0);
			const bool showBeltAABattery  = !phonePauseHolsterOnly && beltEnabled && snap.valid && (availAATotal > 0);

			// Sync collision-free finger curl limits for held batteries (cleared immediately on drop/reload).
			SyncBatteryFingerCurlLimits(vr, 0, s_Hand[0].holdingBattery);
			SyncBatteryFingerCurlLimits(vr, 1, s_Hand[1].holdingBattery);

			// Proactively pre-warm loose single-battery MDLs when reserves exist so first grab is instant.
			if (snap.valid && snap.dBatteryReserve > 0)
				EnsureModelMetadataCachedAndWarm(game, ModelKind::DBatterySingle);
			if (snap.valid && snap.aaBatteryReserve > 0)
				EnsureModelMetadataCachedAndWarm(game, ModelKind::AABatterySingle);

			// 3. Build World Model Render List, Holster Marker List & Count Badge List
			auto pushItem = [&](ModelKind kind, const Vector& center, const Vector& ax, const Vector& ay, const Vector& az, float scale, const Vector& localCtr)
			{
				if (localItemCount >= kMaxRenderItems)
					return;
				BuildCenteredRenderItem(kind, center, ax, ay, az, scale, localCtr, localItems[localItemCount++]);
			};

			auto pushBadge = [&](const Vector& pos, int count, int iconCellIdx)
			{
				if (!vr->m_ShowBatteryCounts || localBadgeCount >= kMaxBadges || count <= 0)
					return;
				localBadges[localBadgeCount++] = { true, pos, count, iconCellIdx };
			};

			auto pushMarker = [&](const Vector& pos, bool hovered)
			{
				if (localMarkerCount >= kMaxMarkers)
					return;
				localMarkers[localMarkerCount++] = { true, pos, hovered };
			};

			auto isSlotHovered = [&](int slotId) -> bool
			{
				return (s_Hand[0].hoverSlot == slotId) || (s_Hand[1].hoverSlot == slotId);
			};

			const bool lookingDownAtBelt = s_BeltLookDownLatched ? (hmdPitch >= 13.0f) : (hmdPitch >= 18.0f);
			s_BeltLookDownLatched = lookingDownAtBelt;
			const bool anyBeltHover =
				(s_Hand[0].hoverSlot >= Slot_BeltFlashlight && s_Hand[0].hoverSlot <= Slot_BeltPhone) ||
				(s_Hand[1].hoverSlot >= Slot_BeltFlashlight && s_Hand[1].hoverSlot <= Slot_BeltPhone);
			s_BeltUiVisible = beltEnabled && (snap.valid || phonePauseHolsterOnly) && (lookingDownAtBelt || anyBeltHover);

			if (s_BeltUiVisible)
			{
				if (!phonePauseHolsterOnly && snap.hasFlashlight)
				{
					const bool hov = isSlotHovered(Slot_BeltFlashlight);
					if (!showBeltFlashlight || hov)
						pushMarker(posBeltFlashlight, hov);
				}
				if (!phonePauseHolsterOnly && (snap.hasFlashlight || snap.dBatteryReserve > 0))
				{
					const bool hov = isSlotHovered(Slot_BeltDBattery);
					if (!showBeltDBattery || hov)
						pushMarker(posBeltDBattery, hov);
				}
				if (!phonePauseHolsterOnly && (snap.hasCamera || snap.aaBatteryReserve > 0))
				{
					const bool hov = isSlotHovered(Slot_BeltAABattery);
					if (!showBeltAABattery || hov)
						pushMarker(posBeltAABattery, hov);
				}
				if (!phonePauseHolsterOnly && snap.hasCamera)
				{
					const bool hov = isSlotHovered(Slot_BeltCamera);
					if (!showBeltCamera || hov)
						pushMarker(posBeltCamera, hov);
				}
				if (canOpenPhoneMenu || vr->m_PhoneEquipped)
				{
					const bool hov = isSlotHovered(Slot_BeltPhone);
					if (!showBeltPhone || hov)
						pushMarker(posBeltPhone, hov);
				}
			}

			if (showBeltFlashlight)
			{
				if (snap.hasSuperFlashlight)
				{
					const Vector zAx = -beltFlashlightLensDir;
					const Vector xAx = NormalizeSafe(beltRight - zAx * Dot3(beltRight, zAx), beltFwd);
					const Vector yAx = NormalizeSafe(Cross3(zAx, xAx), beltFwd);
					pushItem(ModelKind::SuperFlashlight, posBeltFlashlight, xAx, yAx, zAx, 0.82f, kCenterSuperLight);
				}
				else
				{
					const Vector xAx = beltFlashlightLensDir;
					const Vector yAx = NormalizeSafe(Cross3(beltFwd, xAx), beltRight);
					const Vector zAx = NormalizeSafe(Cross3(xAx, yAx), beltFwd);
					pushItem(ModelKind::Flashlight, posBeltFlashlight, xAx, yAx, zAx, 0.85f, kCenterLight);
				}
			}

			const Vector cardFront = beltUp;
			const Vector cardRight = beltRight;
			const Vector cardTop   = NormalizeSafe(Cross3(cardFront, cardRight), beltFwd);

			if (showBeltDBattery)
			{
				const Vector xAx = -cardTop;
				const Vector yAx = cardRight;
				const Vector zAx = cardFront;
				pushItem(ModelKind::DBattery, posBeltDBattery, xAx, yAx, zAx, 0.68f, kCenterDBattery);
				if (s_BeltUiVisible)
					pushBadge(posBeltDBattery + beltUp * 1.85f + beltFwd * 0.6f, availDTotal, Icon_Flashlight);
			}

			if (showBeltAABattery)
			{
				const Vector xAx = -cardRight;
				const Vector yAx = -cardTop;
				const Vector zAx = cardFront;
				pushItem(ModelKind::AABattery, posBeltAABattery, xAx, yAx, zAx, 0.75f, kCenterAABattery);
				if (s_BeltUiVisible)
					pushBadge(posBeltAABattery + beltUp * 1.85f + beltFwd * 0.6f, availAATotal, Icon_Camera);
			}

			if (showBeltCamera)
			{
				const Vector kCamLocalLens = NormalizeSafe(Vector(0.8616f, -0.1130f, 0.4948f), Vector(1.0f, 0.0f, 0.0f));
				const Vector rawCamTop(-0.4980f, -0.0005f, 0.8672f);
				const Vector kCamLocalTop = NormalizeSafe(rawCamTop - kCamLocalLens * Dot3(rawCamTop, kCamLocalLens), Vector(0.0f, 0.0f, 1.0f));
				const Vector kCamLocalRight = NormalizeSafe(Cross3(kCamLocalLens, kCamLocalTop), Vector(0.0f, -1.0f, 0.0f));

				const Vector worldLens  = -beltUp;
				const Vector worldTop   = NormalizeSafe(beltFwd - worldLens * Dot3(beltFwd, worldLens), beltFwd);
				const Vector worldRight = NormalizeSafe(Cross3(worldLens, worldTop), beltRight);

				const Vector xAx = worldRight * kCamLocalRight.x + worldLens * kCamLocalLens.x + worldTop * kCamLocalTop.x;
				const Vector yAx = worldRight * kCamLocalRight.y + worldLens * kCamLocalLens.y + worldTop * kCamLocalTop.y;
				const Vector zAx = worldRight * kCamLocalRight.z + worldLens * kCamLocalLens.z + worldTop * kCamLocalTop.z;
				pushItem(ModelKind::Camera, posBeltCamera, xAx, yAx, zAx, 0.90f, kCenterCamera);
			}

			if (showBeltPhone)
			{
				const Vector zAx = beltUp;
				const Vector xAx = NormalizeSafe(-beltRight * (0.90f * mirrorSign) - beltFwd * 0.44f, -beltRight * mirrorSign);
				const Vector yAx = NormalizeSafe(Cross3(zAx, xAx), beltFwd);
				pushItem(ModelKind::Phone, posBeltPhone, xAx, yAx, zAx, 0.96f, kCenterPhone);
			}

			for (int h = 0; h < 2; ++h)
			{
				if (s_Hand[h].holdingBattery == BatteryType::None)
					continue;

				const bool isD = (s_Hand[h].holdingBattery == BatteryType::D);
				const ModelKind singleKind = isD ? ModelKind::DBatterySingle : ModelKind::AABatterySingle;
				const VRHandGripPose& hp = haveVisualHandPose[h] ? visualHandPose[h] : handGripPose[h];
				const bool haveHp = haveVisualHandPose[h] || haveHandPose[h];
				const Vector palmCtr = haveHp
					? (hp.palmSkinWorldPos - hp.thumbRadialDir * std::fabs(hp.palmSkinLocal.z))
					: handGrabCenter[h];
				const Vector uThumb  = haveHp ? hp.thumbRadialDir    : beltRight;
				const Vector uDistal = haveHp ? hp.fingerDistalDir   : beltFwd;
				const Vector uPalm   = haveHp ? hp.palmOutwardNormal : beltUp;

				// Guard: if custom single-battery files were deleted from infra/models/vr and fell back to the
				// retail blister pack, render a single centered pack instead of overlapping 3 blister cards.
				EnsureModelMetadataCachedAndWarm(game, singleKind);
				if (IsModelUsingFallback(singleKind))
				{
					const Vector xAx = uThumb;
					const Vector zAx = NormalizeSafe(uPalm - xAx * Dot3(uPalm, xAx), uPalm);
					const Vector yAx = NormalizeSafe(Cross3(zAx, xAx), uDistal);
					pushItem(singleKind, palmCtr + uPalm * 0.65f, xAx, yAx, zAx, isD ? 0.68f : 0.75f,
						isD ? kCenterDBattery : kCenterAABattery);
					continue;
				}

				const VRMath::HeldBatteryLayout layout = VRMath::BuildHeldBatteryLayout(
					isD, palmCtr, uThumb, uDistal, uPalm);
				const Vector zeroCenter(0.0f, 0.0f, 0.0f);
				for (int ci = 0; ci < layout.count; ++ci)
				{
					const auto& cell = layout.cells[ci];
					pushItem(singleKind, cell.center, cell.axisX, cell.axisY, cell.axisZ, cell.scale, zeroCenter);
				}
			}
		}

		// Pre-warm studio headers & MDLCache004 hardware data on the main thread for every active item;
		// skip publishing any item whose cache pre-warm failed so the DME render worker avoids uncached I/O.
		uint8_t warmResult[static_cast<size_t>(ModelKind::Count)]{};
		int readyItemCount = 0;
		for (int i = 0; i < localItemCount; ++i)
		{
			const size_t kIdx = static_cast<size_t>(localItems[i].model);
			if (kIdx == 0u || kIdx >= static_cast<size_t>(ModelKind::Count))
				continue;
			if (warmResult[kIdx] == 0u)
				warmResult[kIdx] = EnsureModelMetadataCachedAndWarm(game, localItems[i].model) ? 2u : 1u;
			if (warmResult[kIdx] == 2u)
			{
				if (readyItemCount != i)
					localItems[readyItemCount] = localItems[i];
				++readyItemCount;
			}
		}
		localItemCount = readyItemCount;

		// Publish snapshot to render thread under narrow frameMutex scope.
		{
			std::lock_guard<std::mutex> lock(s_RenderState.frameMutex);
			s_RenderState.renderItemCount = localItemCount;
			for (int i = 0; i < localItemCount; ++i)
				s_RenderState.renderItems[i] = localItems[i];
			s_RenderState.badgeCount = localBadgeCount;
			for (int i = 0; i < localBadgeCount; ++i)
				s_RenderState.badges[i] = localBadges[i];
			s_RenderState.markerCount = localMarkerCount;
			for (int i = 0; i < localMarkerCount; ++i)
				s_RenderState.markers[i] = localMarkers[i];
			s_RenderState.ledPulseBright = ledPulseBright;
			s_RenderState.publishedRenderItemCount.store(localItemCount, std::memory_order_release);
		}
	}
}
