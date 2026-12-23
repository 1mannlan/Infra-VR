#include "hooks_internal.h"

#include "../core/crash_handler.h"
#include "../core/vr_config_bounds.h"
#include "../core/vr_math.h"
#include "../engine/cvar.h"
#include "../engine/game.h"
#include "../engine/source_entities.h"
#include "../engine/source_trace.h"
#include "../sdk/usercmd.h"
#include "../vr/vr_session.h"
#include "../gameplay/vr_grab.h"
#include "../hands/vr_hands.h"

#include <Windows.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <vector>

namespace
{
	using VRMath::Dot3;
	using HooksInternal::HandSelState;
	using HooksInternal::HandUseSelection;
	using HooksInternal::ServerEntityByIndex;
	using HooksInternal::s_CustomUseAngle;
	using HooksInternal::s_HandSel;
	using HooksInternal::s_HandSelFrame;
	using HooksInternal::s_HasCustomUseAngle;
	using HooksInternal::s_LastUseServerEntIndex;
	using HooksInternal::s_RenderFrameId;

	VRCvar::RawConVarView* g_CvarDotThresh = nullptr;
	VRCvar::RawConVarView* g_CvarRangeExt  = nullptr;

	bool IsPrecisionButtonClassName(const char* netName) noexcept
	{
		if (!netName || !netName[0])
			return false;
		return std::strcmp(netName, "CBaseButton") == 0 ||
		       std::strcmp(netName, "CINFRAButton") == 0 ||
		       std::strcmp(netName, "CMomentaryRotButton") == 0;
	}

	bool IsDoorOrDrawerClassName(const char* netName) noexcept
	{
		if (!netName || !netName[0])
			return false;
		return std::strstr(netName, "Door") != nullptr ||
		       std::strcmp(netName, "CFuncMovelinear") == 0;
	}

	bool IntersectRayLocalOBB(
		const Vector& rayOrigWorld,
		const Vector& rayDirWorld,
		const matrix3x4_t& collToWorld,
		const Vector& mins,
		const Vector& maxs,
		float maxDist,
		Vector& outHitWorld,
		float& outDist) noexcept
	{
		const Vector delta(
			rayOrigWorld.x - collToWorld[0][3],
			rayOrigWorld.y - collToWorld[1][3],
			rayOrigWorld.z - collToWorld[2][3]);
		const Vector origLocal(
			delta.x * collToWorld[0][0] + delta.y * collToWorld[1][0] + delta.z * collToWorld[2][0],
			delta.x * collToWorld[0][1] + delta.y * collToWorld[1][1] + delta.z * collToWorld[2][1],
			delta.x * collToWorld[0][2] + delta.y * collToWorld[1][2] + delta.z * collToWorld[2][2]);
		const Vector dirLocal(
			rayDirWorld.x * collToWorld[0][0] + rayDirWorld.y * collToWorld[1][0] + rayDirWorld.z * collToWorld[2][0],
			rayDirWorld.x * collToWorld[0][1] + rayDirWorld.y * collToWorld[1][1] + rayDirWorld.z * collToWorld[2][1],
			rayDirWorld.x * collToWorld[0][2] + rayDirWorld.y * collToWorld[1][2] + rayDirWorld.z * collToWorld[2][2]);

		float tMin = 0.0f;
		float tMax = maxDist;
		const float o[3] = { origLocal.x, origLocal.y, origLocal.z };
		const float d[3] = { dirLocal.x, dirLocal.y, dirLocal.z };
		const float bMin[3] = { mins.x, mins.y, mins.z };
		const float bMax[3] = { maxs.x, maxs.y, maxs.z };

		for (int axis = 0; axis < 3; ++axis)
		{
			if (std::fabs(d[axis]) < 1e-6f)
			{
				if (o[axis] < bMin[axis] || o[axis] > bMax[axis])
					return false;
			}
			else
			{
				const float invD = 1.0f / d[axis];
				float t1 = (bMin[axis] - o[axis]) * invD;
				float t2 = (bMax[axis] - o[axis]) * invD;
				if (t1 > t2)
					std::swap(t1, t2);
				tMin = std::max(tMin, t1);
				tMax = std::min(tMax, t2);
				if (tMin > tMax)
					return false;
			}
		}

		outDist = tMin;
		outHitWorld = rayOrigWorld + rayDirWorld * tMin;
		return VRMath::IsFiniteVec(outHitWorld) && std::isfinite(outDist);
	}

	HandUseSelection ComputeHandUseSelection(void* localPlayer)
	{
		VRPerf::ScopedTimer perfUse(VRPerf::UseSelection);
		VR* vr = Hooks::m_VR;
		Game* game = Hooks::m_Game;
		HandUseSelection out;
		out.time = std::chrono::steady_clock::now();
		out.state = HandSelState::None;
		if (!vr || !game || !game->m_BaseClient || !game->m_ClientEntityList || !game->m_EngineTrace || !localPlayer)
			return out;

		typedef bool(__thiscall* tIsUseCandidateValid)(void* player, void* ent);
		typedef void(__thiscall* tCalcNearestPoint)(void* collisionProp, const Vector& worldPt, Vector* nearestOut);
		SigScanner::ClientRanges().Update(game->m_BaseClient);
		const auto clientSnap = SigScanner::ClientRanges().ReadSnapshot();
		const uintptr_t isValidAddr = game->m_BaseClient + Offsets::ClientRva::IsUseCandidateValid;
		const uintptr_t calcNearAddr = game->m_BaseClient + Offsets::ClientRva::CalcNearestPoint;
		if (!clientSnap.IsCode(reinterpret_cast<const void*>(isValidAddr)) ||
		    !clientSnap.IsCode(reinterpret_cast<const void*>(calcNearAddr)))
		{
			return out;
		}
		auto fnIsUseCandidateValid = reinterpret_cast<tIsUseCandidateValid>(isValidAddr);
		auto fnCalcNearestPoint    = reinterpret_cast<tCalcNearestPoint>(calcNearAddr);

		const float unitsPerCm  = vr->GetSafeVRScale() * 0.01f;
		const float tipDist     = std::clamp(vr->m_UseTipDistanceCm, VRConfigBounds::kUseTipDistanceMinCm, VRConfigBounds::kUseTipDistanceMaxCm) * unitsPerCm;
		const float touchRadius = std::clamp(vr->m_UseTouchRadiusCm, VRConfigBounds::kUseTouchRadiusMinCm, VRConfigBounds::kUseTouchRadiusMaxCm) * unitsPerCm;
		const float farRange    = 190.0f * unitsPerCm;
		const float farConeTan  = 0.1405f;
		const float farMinTol   = 3.0f * unitsPerCm;
		const float hysteresis  = 2.0f * unitsPerCm;
		const float prefilter   = farRange + 96.0f;

		struct HandCtx
		{
			bool logicalLeft;
			bool physicalLeft;
			bool fullFingerTracking;
			Vector pos;
			Vector fwd;
			Vector tip;
			Vector palmPos;
			Vector pinchPos;
			Vector visTip;
			Vector pointDir;
		};
		HandCtx hands[2]{};
		int numHands = 0;
		auto addHand = [&](bool logicalLeft) {
			const bool physicalLeft = vr->ResolvePhysicalHand(!logicalLeft);
			const bool fullTrack = physicalLeft
				? vr->m_FullFingerTrackingLeft.load(std::memory_order_relaxed)
				: vr->m_FullFingerTrackingRight.load(std::memory_order_relaxed);
			const Vector pos = physicalLeft ? vr->GetLeftPointerAbsPos() : vr->GetRightPointerAbsPos();
			Vector fwd = physicalLeft ? vr->m_LeftPointerFwd : vr->m_RightPointerFwd;
			const float fwdLen = VectorLength(fwd);
			if (fwdLen > 0.0001f)
				fwd = fwd * (1.0f / fwdLen);
			Vector palmPos = pos;
			Vector pinchPos = pos + fwd * tipDist;
			Vector pointDir = fwd;
			VRGrab::GetCalibratedHandSelectPose(vr, physicalLeft, vr->m_SetupOrigin, palmPos, pinchPos, pointDir);
			Vector visTip = pinchPos;
			const bool isBare = vr->IsPhysicalHandBare(physicalLeft);
			if (isBare)
			{
				Vector liveTip{};
				if (VRHands::GetVisualIndexTip(vr, physicalLeft, vr->m_SetupOrigin, liveTip))
					visTip = liveTip;
			}
			hands[numHands++] = { logicalLeft, physicalLeft, fullTrack, pos, fwd, pos + fwd * tipDist, palmPos, pinchPos, visTip, pointDir };
		};
		addHand(false);
		addHand(true);

		auto hasLineOfSight = [&](const Vector& from, const Vector& to) -> bool {
			const Vector d = to - from;
			const float len = VectorLength(d);
			if (len < 1.0f)
				return true;
			CTraceFilterWorldOnly filter;
			CGameTrace tr;
			Ray_t ray;
			ray.Init(from, to);
			game->m_EngineTrace->TraceRay(ray, CONTENTS_SOLID, &filter, &tr);
			if (tr.startsolid)
				return true;
			return (1.0f - tr.fraction) * len <= 1.5f;
		};

		void* prevEnt  = (s_HandSel.state == HandSelState::Valid) ? s_HandSel.clientEnt : nullptr;
		const int prevIdx = (s_HandSel.state == HandSelState::Valid) ? s_HandSel.entIndex : -1;
		const bool prevLeft = s_HandSel.leftHand;

		struct HandBestBucket
		{
			void* closeEnt = nullptr; int closeIdx = -1; float closeScore = FLT_MAX; float prevCloseScore = FLT_MAX;
			bool  closeIsButton = false; Vector closeHitPos{};
			void* farEnt   = nullptr; int farIdx   = -1; float farScore   = FLT_MAX; float prevFarScore   = FLT_MAX;
			bool  farIsButton = false; Vector farRayOrigin{}; Vector farHitPos{};
		};
		HandBestBucket perHand[2]{};
		bool physHasClose[2]{ false, false };

		const int highest = std::clamp(
			game->m_ClientEntityList->GetHighestEntityIndex(),
			0,
			SourceEntities::kMaxReasonableEntities);

		auto evaluateCandidate = [&](int i, void* ent, const Vector& center) {
			const char* netName = HooksInternal::GetClientEntityNetworkName(ent);
			const bool isBtn = IsPrecisionButtonClassName(netName);
			const bool isDoor = !isBtn && IsDoorOrDrawerClassName(netName);
			Vector obbMins{}, obbMaxs{};
			matrix3x4_t collToWorld{};
			const bool hasOBB = HooksInternal::QueryClientEntityOBB(ent, obbMins, obbMaxs, collToWorld);
			const float obbDiag = hasOBB ? VectorLength(obbMaxs - obbMins) : 0.0f;
			const bool isSmallPickup = !isBtn && !isDoor && hasOBB && obbDiag > 0.01f && obbDiag <= 18.0f;
			const bool isLargeContainer = isDoor || (hasOBB && obbDiag >= 24.0f);

			void* collisionProp = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(ent) + 0x410);
			for (int h = 0; h < numHands; ++h)
			{
				const HandCtx& hand = hands[h];
				HandBestBucket& hb = perHand[h];
				const bool isPrev = (ent == prevEnt && i == prevIdx && hand.logicalLeft == prevLeft);

				const Vector fingerPt = isBtn ? hand.visTip : hand.pinchPos;
				Vector nearestPalm, nearestPinch, nearestTip;
				fnCalcNearestPoint(collisionProp, hand.palmPos, &nearestPalm);
				fnCalcNearestPoint(collisionProp, fingerPt,     &nearestPinch);
				fnCalcNearestPoint(collisionProp, hand.tip,     &nearestTip);

				const float dPalm  = VectorLength(nearestPalm  - hand.palmPos);
				const float dPinch = VectorLength(nearestPinch - fingerPt);
				const float dTip   = VectorLength(nearestTip   - hand.tip);

				Vector nearest = nearestPinch;
				Vector losOrigin = fingerPt;
				float closeDist = dPinch;
				if (!isBtn && dPalm < closeDist) { closeDist = dPalm; nearest = nearestPalm; losOrigin = hand.palmPos; }
				if (!isBtn && dTip < closeDist)
				{
					closeDist = dTip;
					nearest = nearestTip;
					losOrigin = hand.pos;
				}

				// All controllers (Index per-finger tracking & Quest/Pico/Vive/WMR Grip-to-point)
				// use the same direct visual index-fingertip touch radius for precision buttons.
				const float effTouchRadius = isBtn
					? std::min(touchRadius, 4.5f * unitsPerCm)
					: touchRadius;

				if (closeDist <= effTouchRadius)
				{
					bool losOk = hasLineOfSight(losOrigin, nearest);
					if (!losOk && isSmallPickup && closeDist <= 5.5f * unitsPerCm)
						losOk = hasLineOfSight(hand.palmPos, nearest) || hasLineOfSight(hand.pos, nearest);
					if (losOk)
					{
						physHasClose[hand.physicalLeft ? 1 : 0] = true;
						float score = closeDist + (isBtn ? 0.35f : 0.05f) * VectorLength(center - fingerPt);
						if (isSmallPickup && closeDist <= 5.5f * unitsPerCm)
							score -= 2.5f * unitsPerCm;
						else if (isLargeContainer)
							score += 0.5f * unitsPerCm;
						if (isPrev)
							hb.prevCloseScore = std::min(hb.prevCloseScore, score);
						if (score < hb.closeScore)
						{
							hb.closeScore = score;
							hb.closeEnt = ent;
							hb.closeIdx = i;
							hb.closeIsButton = isBtn;
							hb.closeHitPos = nearest;
						}
					}
				}
				else
				{
					float bestRayScore = FLT_MAX;
					Vector rayNearest{}, rayOrigin{};
					auto evalRay = [&](const Vector& rOrig, const Vector& rDir) {
						if (isBtn && hasOBB)
						{
							Vector hitWorld{};
							float hitDist = 0.0f;
							if (IntersectRayLocalOBB(rOrig, rDir, collToWorld, obbMins, obbMaxs, farRange, hitWorld, hitDist))
							{
								const float candScore = touchRadius + 0.5f + 0.05f * hitDist;
								if (candScore < bestRayScore)
								{
									bestRayScore = candScore;
									rayNearest = hitWorld;
									rayOrigin = rOrig;
								}
								return;
							}
						}

						const float t = std::clamp(Dot3(center - rOrig, rDir), 0.0f, farRange);
						const Vector rayPt = rOrig + rDir * t;
						Vector candNearest;
						fnCalcNearestPoint(collisionProp, rayPt, &candNearest);
						const float along = Dot3(candNearest - rOrig, rDir);
						if (along <= 0.0f || along > farRange)
							return;
						const Vector onRay = rOrig + rDir * along;
						const float perp = VectorLength(candNearest - onRay);
						const float maxPerp = isBtn
							? std::max(0.9f * unitsPerCm, along * 0.0436f)
							: std::max(farMinTol, along * farConeTan);
						if (perp > maxPerp)
							return;
						const float candScore = touchRadius + 1.0f + perp + 0.05f * along;
						if (candScore < bestRayScore)
						{
							bestRayScore = candScore;
							rayNearest = candNearest;
							rayOrigin = rOrig;
						}
					};
					if (isBtn)
					{
						evalRay(hand.visTip, hand.pointDir);
					}
					else
					{
						evalRay(hand.pos,      hand.fwd);
						evalRay(hand.pinchPos, hand.pointDir);
					}
					if (bestRayScore < FLT_MAX && (bestRayScore < hb.farScore || isPrev) && hasLineOfSight(rayOrigin, rayNearest))
					{
						if (isPrev)
							hb.prevFarScore = std::min(hb.prevFarScore, bestRayScore);
						if (bestRayScore < hb.farScore)
						{
							hb.farScore = bestRayScore;
							hb.farEnt = ent;
							hb.farIdx = i;
							hb.farIsButton = isBtn;
							hb.farRayOrigin = rayOrigin;
							hb.farHitPos = rayNearest;
						}
					}
				}
			}
		};

		auto tryGetEntCenter = [&](int i, void*& outEnt, Vector& outCenter) -> bool {
			outEnt = game->GetClientEntity(i);
			if (!outEnt || outEnt == localPlayer || !SigScanner::IsPlausibleUserPtr(outEnt, sizeof(uintptr_t)))
				return false;
			const uintptr_t entVt = *reinterpret_cast<const uintptr_t*>(outEnt);
			if (!entVt || !clientSnap.IsReadable(reinterpret_cast<const void*>(entVt + 0x130u), sizeof(void*)))
				return false;
			auto fnWorldSpaceCenter = *reinterpret_cast<const Vector&(__thiscall**)(void*)>(entVt + 0x130u);
			if (!fnWorldSpaceCenter || !clientSnap.IsCode(reinterpret_cast<const void*>(fnWorldSpaceCenter)))
				return false;
			outCenter = fnWorldSpaceCenter(outEnt);
			return VRMath::IsFiniteVec(outCenter);
		};

		// Two-tier broadphase: discover nearby usable entity indices at ~22 Hz (or immediately on
		// hand movement > 24u / entity-count change / level change), and score only the small cached
		// nearby candidate set at full 120 Hz.
		struct UseBroadphaseCache
		{
			unsigned long long lastFullScanMs = 0ULL;
			void* lastLocalPlayer = nullptr;
			uintptr_t lastBaseClient = 0u;
			int lastHighest = -1;
			Vector lastHandPos[2]{};
			std::vector<int> candidates;
		};
		static UseBroadphaseCache s_Broadphase{};

		const unsigned long long nowMs = GetTickCount64();
		bool needFullScan =
			(s_Broadphase.lastFullScanMs == 0ULL) ||
			(nowMs - s_Broadphase.lastFullScanMs >= 45ULL) ||
			(localPlayer != s_Broadphase.lastLocalPlayer) ||
			(game->m_BaseClient != s_Broadphase.lastBaseClient) ||
			(highest != s_Broadphase.lastHighest);
		if (!needFullScan)
		{
			constexpr float kHandMoveRefreshSq = 24.0f * 24.0f;
			for (int h = 0; h < numHands; ++h)
			{
				const Vector moved = hands[h].pos - s_Broadphase.lastHandPos[h];
				if (Dot3(moved, moved) > kHandMoveRefreshSq)
				{
					needFullScan = true;
					break;
				}
			}
		}

		const float prefilterSq = prefilter * prefilter;
		if (needFullScan)
		{
			const float broadRadius = prefilter + 48.0f;
			const float broadRadiusSq = broadRadius * broadRadius;
			s_Broadphase.candidates.clear();
			s_Broadphase.lastFullScanMs = nowMs;
			s_Broadphase.lastLocalPlayer = localPlayer;
			s_Broadphase.lastBaseClient = game->m_BaseClient;
			s_Broadphase.lastHighest = highest;
			for (int h = 0; h < numHands; ++h)
				s_Broadphase.lastHandPos[h] = hands[h].pos;

			for (int i = 1; i <= highest; ++i)
			{
				void* ent = nullptr;
				Vector center{};
				if (!tryGetEntCenter(i, ent, center))
					continue;

				float minDistSq = FLT_MAX;
				for (int h = 0; h < numHands; ++h)
				{
					const Vector dc = center - hands[h].pos;
					minDistSq = std::min(minDistSq, Dot3(dc, dc));
				}
				if (minDistSq >= broadRadiusSq)
					continue;

				if (!fnIsUseCandidateValid(localPlayer, ent))
					continue;

				s_Broadphase.candidates.push_back(i);
				if (minDistSq < prefilterSq)
					evaluateCandidate(i, ent, center);
			}
		}
		else
		{
			bool sawPrev = (prevIdx <= 0);
			auto evalCachedIdx = [&](int i) {
				if (i <= 0 || i > highest)
					return;
				void* ent = nullptr;
				Vector center{};
				if (!tryGetEntCenter(i, ent, center))
					return;
				bool nearAnyHand = false;
				for (int h = 0; h < numHands; ++h)
				{
					const Vector dc = center - hands[h].pos;
					if (Dot3(dc, dc) < prefilterSq)
					{
						nearAnyHand = true;
						break;
					}
				}
				if (!nearAnyHand || !fnIsUseCandidateValid(localPlayer, ent))
					return;
				evaluateCandidate(i, ent, center);
			};

			for (const int idx : s_Broadphase.candidates)
			{
				if (idx == prevIdx)
					sawPrev = true;
				evalCachedIdx(idx);
			}
			if (!sawPrev)
				evalCachedIdx(prevIdx);
		}

		VRGrab::NotifyHandCloseTargetProximity(false, physHasClose[0]);
		VRGrab::NotifyHandCloseTargetProximity(true,  physHasClose[1]);

		const bool leftDig     = vr->PressedDigitalAction(vr->m_ActionLeftGrip);
		const bool rightDig    = vr->PressedDigitalAction(vr->m_ActionRightGrip);
		const bool leftActive  = VRGrab::EvaluateHandGripInput(vr, true,  vr->m_IsHoldingObject &&  vr->m_HoldingWithLeftHand);
		const bool rightActive = VRGrab::EvaluateHandGripInput(vr, false, vr->m_IsHoldingObject && !vr->m_HoldingWithLeftHand);
		const bool anyActive   = leftActive || rightActive;

		void* bestEnt = nullptr;
		int   bestIdx = -1;
		bool  bestLeft = false;
		bool  bestIsButton = false;
		bool  bestIsRayAim = false;
		Vector bestRayOrigin{};
		Vector bestHitPos{};
		float bestScore = FLT_MAX;
		float prevScore = FLT_MAX;

		for (int h = 0; h < numHands; ++h)
		{
			const HandCtx& hand = hands[h];
			const HandBestBucket& hb = perHand[h];
			const bool handActive = hand.physicalLeft ? leftActive : rightActive;
			const bool handDig    = hand.physicalLeft ? leftDig    : rightDig;
			if (anyActive && !handActive)
				continue;

			prevScore = std::min(prevScore, hb.prevCloseScore);
			if (hb.closeEnt && hb.closeScore < bestScore)
			{
				bestScore = hb.closeScore;
				bestEnt   = hb.closeEnt;
				bestIdx   = hb.closeIdx;
				bestLeft  = hand.logicalLeft;
				bestIsButton = hb.closeIsButton;
				bestIsRayAim = false;
				bestRayOrigin = hand.visTip;
				bestHitPos = hb.closeHitPos;
			}

			if (!anyActive || handDig)
			{
				prevScore = std::min(prevScore, hb.prevFarScore);
				if (hb.farEnt && hb.farScore < bestScore)
				{
					bestScore = hb.farScore;
					bestEnt   = hb.farEnt;
					bestIdx   = hb.farIdx;
					bestLeft  = hand.logicalLeft;
					bestIsButton = hb.farIsButton;
					bestIsRayAim = true;
					bestRayOrigin = hb.farRayOrigin;
					bestHitPos = hb.farHitPos;
				}
			}
		}

		const float effHysteresis = (s_HandSel.isButton && bestIsButton) ? (0.4f * unitsPerCm) : hysteresis;
		if (prevEnt && prevScore < FLT_MAX && bestEnt != prevEnt && prevScore <= bestScore + effHysteresis)
		{
			bestEnt = prevEnt;
			bestIdx = prevIdx;
			bestLeft = prevLeft;
			bestIsButton = s_HandSel.isButton;
			bestIsRayAim = s_HandSel.isRayAim;
			bestRayOrigin = s_HandSel.rayOrigin;
			bestHitPos = s_HandSel.hitPos;
		}

		if (bestEnt)
		{
			out.state = HandSelState::Valid;
			out.clientEnt = bestEnt;
			out.entIndex = bestIdx;
			out.leftHand = bestLeft;
			out.isButton = bestIsButton;
			out.isRayAim = bestIsRayAim;
			out.rayOrigin = bestRayOrigin;
			out.hitPos = bestHitPos;

			if (bestEnt != prevEnt || bestIdx != prevIdx)
			{
				const bool physicalLeft = vr->ResolvePhysicalHand(!bestLeft);
				vr->TriggerHapticPulseOnHand(physicalLeft, 1200, 0.45f);
			}
		}
		return out;
	}
}

bool __fastcall Hooks::dCreateMove(void* ecx, void* /*edx*/, float flInputSampleTime, CUserCmd* cmd)
{
	if (!cmd)
		return false;
	HooksInternal::ScopedHookCall hookCall;
	const tCreateMove orig = hkCreateMove.fOriginal.Load();
	if (!hookCall.IsActive() || !cmd->command_number)
		return orig ? orig(ecx, flInputSampleTime, cmd) : false;

	thread_local static bool t_StackGuaranteeInstalled = false;
	if (!t_StackGuaranteeInstalled)
	{
		t_StackGuaranteeInstalled = true;
		CrashHandler::InstallThreadStackGuarantee();
	}

	bool menuSelectDown = false;
	if (m_VR && m_VR->m_IsVREnabled && m_VR->m_In3DViewControlMenu)
	{
		cmd->viewangles = m_VR->m_MenuViewAngles;
		menuSelectDown = !m_VR->Is2DSubMenuVisible() &&
		                 !m_VR->m_SuppressMenuSelectUntilRelease &&
		                 m_VR->PressedDigitalAction(m_VR->m_MenuSetSelect);
		if (menuSelectDown)
		{
			cmd->buttons |= IN_ATTACK;
		}
	}
	else if (m_VR && m_VR->m_IsVREnabled && m_VR->m_InGameComputerActive && m_VR->m_InGameViewEntity && !m_VR->IsCalibrationUiActive())
	{
		cmd->viewangles = m_VR->m_ComputerViewAngles;
	}

	const bool origRet = orig ? orig(ecx, flInputSampleTime, cmd) : false;

	if (!m_VR || !m_VR->m_IsVREnabled)
		return origRet;

	if (m_VR->m_In3DViewControlMenu)
	{
		VRGrab::OnUseInputSuspended(false);
		m_VR->m_RoomscaleCmdActive = false;
		m_VR->m_RoomscalePullVelXY = { 0.0f, 0.0f, 0.0f };
		cmd->viewangles = m_VR->m_MenuViewAngles;
		cmd->forwardmove = 0.0f;
		cmd->sidemove = 0.0f;
		cmd->upmove = 0.0f;
		cmd->buttons &= ~(IN_FORWARD | IN_BACK | IN_MOVELEFT | IN_MOVERIGHT | IN_ATTACK | IN_ATTACK2 | IN_USE | IN_RELOAD | IN_JUMP | IN_DUCK | (1u << 30));
		if (menuSelectDown)
			cmd->buttons |= IN_ATTACK;
		return origRet;
	}

	const int cmdPlayerIdx = (m_Game && m_Game->m_EngineClient && m_Game->m_EngineClient->IsInGame())
		? m_Game->m_EngineClient->GetLocalPlayer()
		: 0;
	C_BasePlayer* cmdPlayer = (cmdPlayerIdx > 0)
		? reinterpret_cast<C_BasePlayer*>(m_Game->GetClientEntity(cmdPlayerIdx))
		: nullptr;
	cmd->viewangles = HooksInternal::ConvertWorldAnglesForPlayerMoveParent(m_Game, cmdPlayer, m_VR->m_HmdAngAbs);

	const bool isServerPaused = (m_Game && m_Game->m_EngineClient && m_Game->m_EngineClient->IsInGame() && m_Game->m_EngineClient->IsPaused());
	const bool inInGameMenu = (m_Game && m_Game->m_VguiSurface && m_Game->m_VguiSurface->IsCursorVisible()) || isServerPaused;
	if (m_VR->IsCalibrationUiActive() || m_VR->m_CalStudioClosedThisFrame || inInGameMenu)
	{
		VRGrab::OnUseInputSuspended(m_VR->IsCalibrationUiActive() || m_VR->m_CalStudioClosedThisFrame, isServerPaused && !m_VR->IsCalibrationUiActive());
		m_VR->m_TriggerButtonUseActive.store(false, std::memory_order_relaxed);
		m_VR->m_RoomscaleCmdActive = false;
		m_VR->m_RoomscalePullVelXY = { 0.0f, 0.0f, 0.0f };
		cmd->forwardmove = 0.0f;
		cmd->sidemove = 0.0f;
		cmd->upmove = 0.0f;
		cmd->buttons &= ~(IN_FORWARD | IN_BACK | IN_MOVELEFT | IN_MOVERIGHT | IN_ATTACK | IN_ATTACK2 | IN_USE | IN_RELOAD | IN_JUMP | IN_DUCK | (1u << 30));
		if (m_VR->m_InGameComputerActive && !m_VR->IsCalibrationUiActive() &&
		    !m_VR->m_CalStudioClosedThisFrame && !m_VR->m_HoldingCalChordLeft && !m_VR->m_HoldingCalChordRight)
		{
			if (m_VR->m_InGameViewEntity)
				cmd->viewangles = m_VR->m_ComputerViewAngles;
			const bool useLeftTrigger = m_VR->m_ComputerLaserActive
				? m_VR->m_ComputerLaserLeftHand
				: m_VR->ResolvePhysicalHand(true);
			const bool compTriggerDown = m_VR->PressedDigitalAction(
				useLeftTrigger ? m_VR->m_ActionLeftTrigger : m_VR->m_ActionRightTrigger);
			const bool compClickDown =
				(!m_VR->m_SuppressMenuSelectUntilRelease && (m_VR->PressedDigitalAction(m_VR->m_MenuSetSelect) || compTriggerDown)) ||
				(!m_VR->m_SuppressMenuConfirmUntilRelease && m_VR->IsMenuConfirmActionDown());
			if (compClickDown && m_VR->m_ActiveVGuiScreen != nullptr)
				cmd->buttons |= IN_ATTACK;
			if (m_VR->m_PendingComputerExitUseTicks > 0)
			{
				cmd->buttons |= IN_USE;
				--m_VR->m_PendingComputerExitUseTicks;
			}
			return origRet;
		}
		return false;
	}
	m_VR->m_PendingComputerExitUseTicks = 0;

	cmd->buttons &= ~(1u << 30);

	const bool calChordHeld = m_VR->m_HoldingCalChordLeft || m_VR->m_HoldingCalChordRight;
	bool triggerButtonUse = false;
	if (!calChordHeld && s_HandSel.state == HandSelState::Valid && s_HandSel.isButton && !m_VR->m_IsHoldingObject)
	{
		const bool selPhysLeft = m_VR->ResolvePhysicalHand(!s_HandSel.leftHand);
		const bool selHandBare = m_VR->IsPhysicalHandBare(selPhysLeft);
		const bool selSuppressed = (selPhysLeft == m_VR->m_LeftHanded)
			? m_VR->m_SuppressPrimaryAttackUntilRelease
			: m_VR->m_SuppressFlashlightTriggerUntilRelease;
		const bool selTrig = !selSuppressed &&
			m_VR->PressedDigitalAction(selPhysLeft ? m_VR->m_ActionLeftTrigger : m_VR->m_ActionRightTrigger);
		triggerButtonUse = selHandBare && selTrig;
	}
	m_VR->m_TriggerButtonUseActive.store(triggerButtonUse, std::memory_order_relaxed);

	const bool primaryTrigger = m_VR->PressedDigitalAction(
		m_VR->ResolvePhysicalHand(true) ? m_VR->m_ActionLeftTrigger : m_VR->m_ActionRightTrigger);
	if (!triggerButtonUse && primaryTrigger && !m_VR->m_SuppressPrimaryAttackUntilRelease && !calChordHeld)
		cmd->buttons |= IN_ATTACK;
	VRGrab::FilterCreateMoveButtons(m_VR, cmd);

	VRGrab::UpdateCreateMoveUseButton(m_VR, cmd, triggerButtonUse);

	if ((m_VR->m_RightHandEmpty || m_VR->m_PhoneEquipped) &&
	    !m_VR->m_SuppressAltFireUntilRelease &&
	    !calChordHeld &&
	    m_VR->IsCameraZoomActionDown())
		cmd->buttons |= IN_ATTACK2;

	if (m_VR->m_CameraReloadTicks > 0)
	{
		cmd->buttons |= IN_RELOAD;
		m_VR->m_CameraReloadTicks--;
		if (m_VR->m_CameraReloadTicks == 0)
			m_VR->m_PendingCameraReload = false;
	}

	if (m_VR->m_StickJumpActive)
		cmd->buttons |= IN_JUMP;

	// Combine manual stick crouch with physical real-crouch state.
	if (m_VR->IsAnyCrouchActive())
		cmd->buttons |= IN_DUCK;

	if (m_VR->m_SprintActive)
		cmd->buttons |= (1 << 17); // IN_SPEED

	float stickFwd = 0.0f;
	float stickSide = 0.0f;
	vr::InputAnalogActionData_t analogActionData{};
	if (m_VR->GetAnalogActionData(m_VR->m_ActionWalk, analogActionData))
	{
		stickFwd  = VRMath::ClampFinite(analogActionData.y, -1.0f, 1.0f, 0.0f) * MAX_LINEAR_SPEED;
		stickSide = VRMath::ClampFinite(analogActionData.x, -1.0f, 1.0f, 0.0f) * MAX_LINEAR_SPEED;
	}

	constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
	const float safeCmdYaw = std::isfinite(cmd->viewangles.y) ? cmd->viewangles.y : 0.0f;
	const float yawRad = safeCmdYaw * kDegToRad;
	const Vector flatFwd(std::cos(yawRad), std::sin(yawRad), 0.0f);
	const Vector flatRight(std::sin(yawRad), -std::cos(yawRad), 0.0f);

	// Orient stick locomotion relative to HMD yaw or the walking controller's physical pointer basis
	// (never m_LeftControllerForward/m_RightControllerForward, which carry viewmodel-rig angle offsets).
	Vector moveFwd = flatFwd;
	Vector moveRight = flatRight;
	if (m_VR->m_MoveRelativeTo == MoveRelativeToMode::Hand)
	{
		Vector handFwdXY{};
		if (VRMath::ComputeHandLocomotionForwardXY(m_VR->m_LeftPointerFwd, m_VR->m_LeftPointerUp, handFwdXY))
		{
			const float worldMoveYaw = std::atan2(handFwdXY.y, handFwdXY.x) * (180.0f / 3.14159265358979323846f);
			const QAngle localMoveAng = HooksInternal::ConvertWorldAnglesForPlayerMoveParent(
				m_Game, cmdPlayer, QAngle(0.0f, worldMoveYaw, 0.0f));
			const float moveRad = (std::isfinite(localMoveAng.y) ? localMoveAng.y : safeCmdYaw) * kDegToRad;
			moveFwd   = Vector(std::cos(moveRad), std::sin(moveRad), 0.0f);
			moveRight = Vector(std::sin(moveRad), -std::cos(moveRad), 0.0f);
		}
	}

	const Vector stickWorldVelXY(
		moveFwd.x * stickFwd + moveRight.x * stickSide,
		moveFwd.y * stickFwd + moveRight.y * stickSide,
		0.0f);

	const float baseFwd  = VRMath::ClampFinite(cmd->forwardmove, -450.0f, 450.0f, 0.0f);
	const float baseSide = VRMath::ClampFinite(cmd->sidemove,    -450.0f, 450.0f, 0.0f);
	const float vrFwd  = VRMath::Dot3(stickWorldVelXY, flatFwd);
	const float vrSide = VRMath::Dot3(stickWorldVelXY, flatRight);
	cmd->forwardmove = VRMath::ClampFinite(baseFwd  + vrFwd,  -450.0f, 450.0f, 0.0f);
	cmd->sidemove    = VRMath::ClampFinite(baseSide + vrSide, -450.0f, 450.0f, 0.0f);
	cmd->upmove      = 0.0f;

	if (m_VR->m_RoomscaleSyncAllowed && VRMath::IsFiniteVec(m_VR->m_HmdPosRelative))
	{
		const float errX = m_VR->m_HmdPosRelative.x;
		const float errY = m_VR->m_HmdPosRelative.y;
		const float errLen = std::hypot(errX, errY);
		constexpr float kDeadzoneUnits = 1.5f;
		if (std::isfinite(errLen) && errLen > kDeadzoneUnits)
		{
			const float pullSpeed = std::clamp((errLen - kDeadzoneUnits) * 14.0f, 35.0f, 190.0f);
			const Vector roomVel((errX / errLen) * pullSpeed, (errY / errLen) * pullSpeed, 0.0f);
			const float addFwd = roomVel.x * flatFwd.x + roomVel.y * flatFwd.y;
			const float addSide = roomVel.x * flatRight.x + roomVel.y * flatRight.y;
			cmd->forwardmove = VRMath::ClampFinite(cmd->forwardmove + addFwd,  -450.0f, 450.0f, 0.0f);
			cmd->sidemove    = VRMath::ClampFinite(cmd->sidemove    + addSide, -450.0f, 450.0f, 0.0f);
			m_VR->m_RoomscaleCmdActive = true;
			m_VR->m_RoomscaleStickVelXY = stickWorldVelXY;
			m_VR->m_RoomscalePullVelXY = roomVel;
		}
		else
		{
			m_VR->m_RoomscaleCmdActive = false;
			m_VR->m_RoomscaleStickVelXY = stickWorldVelXY;
			m_VR->m_RoomscalePullVelXY = { 0.0f, 0.0f, 0.0f };
		}
	}
	else
	{
		m_VR->m_RoomscaleCmdActive = false;
		m_VR->m_RoomscalePullVelXY = { 0.0f, 0.0f, 0.0f };
	}

	cmd->buttons &= ~(IN_FORWARD | IN_BACK | IN_MOVELEFT | IN_MOVERIGHT);
	if (cmd->forwardmove > 0.0f)
		cmd->buttons |= IN_FORWARD;
	else if (cmd->forwardmove < 0.0f)
		cmd->buttons |= IN_BACK;

	if (cmd->sidemove > 0.0f)
		cmd->buttons |= IN_MOVERIGHT;
	else if (cmd->sidemove < 0.0f)
		cmd->buttons |= IN_MOVELEFT;

	return false;
}

void* __fastcall Hooks::dClientFindUseEntity(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	const tClientFindUseEntity orig = hkClientFindUseEntity.fOriginal.Load();
	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled && ecx && !m_VR->m_In3DViewControlMenu && m_Game && m_Game->m_BaseClient)
	{
		if (m_VR->IsCalibrationUiActive())
		{
			s_HandSel = HandUseSelection{};
			return nullptr;
		}
		if (!SigScanner::IsPlausibleUserPtr(ecx, 0x251Cu))
			return orig ? orig(ecx) : nullptr;
		if (*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(ecx) + 0x1738) != SourceEntities::kInvalidEHandle)
			return orig ? orig(ecx) : nullptr;

		const auto now = std::chrono::steady_clock::now();

		bool holding = (*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(ecx) + 0x2514) != SourceEntities::kInvalidEHandle ||
		                *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(ecx) + 0x2518) != SourceEntities::kInvalidEHandle);
		if (!holding && m_VR->m_IsHoldingObject)
		{
			if (std::chrono::duration<float>(now - m_VR->m_LastGrabUpdateTime).count() < 0.15f)
				holding = true;
			else
				VRGrab::OnObjectDropped(m_VR);
		}
		if (holding)
		{
			s_HandSel = HandUseSelection{};
			s_HandSel.state = HandSelState::Skipped;
			s_HandSel.time = now;
			s_HandSelFrame = s_RenderFrameId;
			return nullptr;
		}

		const bool cachedStale = (s_HandSel.state == HandSelState::Valid) &&
			(!s_HandSel.clientEnt || s_HandSel.entIndex <= 0 || m_Game->GetClientEntity(s_HandSel.entIndex) != s_HandSel.clientEnt);
		if (s_HandSelFrame != s_RenderFrameId || cachedStale)
		{
			s_HandSel = ComputeHandUseSelection(ecx);
			s_HandSelFrame = s_RenderFrameId;
		}
		if (s_HandSel.state == HandSelState::Valid)
		{
			m_VR->m_UseWithLeftHand = s_HandSel.leftHand;
			return s_HandSel.clientEnt;
		}
		return nullptr;
	}
	return orig ? orig(ecx) : nullptr;
}

void* __fastcall Hooks::dFindUseEntity(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	const tFindUseEntity orig = hkFindUseEntity.fOriginal.Load();
	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled && ecx && m_Game && m_Game->m_BaseServer)
	{
		if (m_VR->IsCalibrationUiActive())
		{
			s_LastUseServerEntIndex = -1;
			return nullptr;
		}
		if (!SigScanner::IsPlausibleUserPtr(ecx, 0x18A0u))
		{
			s_LastUseServerEntIndex = -1;
			return orig ? orig(ecx) : nullptr;
		}
		if (m_VR->m_IsHoldingObject ||
		    *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(ecx) + SourceEntities::kServerPlayerHeldObjectOffset) != SourceEntities::kInvalidEHandle ||
		    *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(ecx) + SourceEntities::kServerPlayerUseControllerOffset) != SourceEntities::kInvalidEHandle)
		{
			s_LastUseServerEntIndex = -1;
			return orig ? orig(ecx) : nullptr;
		}

		const bool leftDigitalDown  = m_VR->PressedDigitalAction(m_VR->m_ActionLeftGrip);
		const bool rightDigitalDown = m_VR->PressedDigitalAction(m_VR->m_ActionRightGrip);
		const bool leftGripDown     = VRGrab::EvaluateHandGripInput(m_VR, true,  m_VR->m_IsHoldingObject &&  m_VR->m_HoldingWithLeftHand);
		const bool rightGripDown    = VRGrab::EvaluateHandGripInput(m_VR, false, m_VR->m_IsHoldingObject && !m_VR->m_HoldingWithLeftHand);
		const bool useJustPressed   = (*reinterpret_cast<const int*>(reinterpret_cast<uintptr_t>(ecx) + 0x0B54) & IN_USE) != 0;
		const bool useReleased      = (*reinterpret_cast<const int*>(reinterpret_cast<uintptr_t>(ecx) + 0x0B58) & IN_USE) != 0;

		const bool triggerBtnUse = m_VR->m_TriggerButtonUseActive.load(std::memory_order_relaxed);
		const int clientPlayerIdxForVeh = (m_Game->m_EngineClient && m_Game->m_EngineClient->IsInGame())
			? m_Game->m_EngineClient->GetLocalPlayer()
			: 0;
		void* clientPlayerForVeh = (clientPlayerIdxForVeh > 0)
			? m_Game->GetClientEntity(clientPlayerIdxForVeh)
			: nullptr;
		if (clientPlayerForVeh &&
		    SigScanner::IsPlausibleUserPtr(clientPlayerForVeh, 0x173Cu) &&
		    (*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(clientPlayerForVeh) + 0x1708) != SourceEntities::kInvalidEHandle ||
		     *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(clientPlayerForVeh) + 0x1738) != SourceEntities::kInvalidEHandle))
		{
			s_LastUseServerEntIndex = -1;
			return orig ? orig(ecx) : nullptr;
		}

		if (!leftGripDown && !rightGripDown && !useReleased && !triggerBtnUse)
		{
			s_LastUseServerEntIndex = -1;
			return nullptr;
		}

		{
			const auto nowSel = std::chrono::steady_clock::now();
			float selAge = std::chrono::duration<float>(nowSel - s_HandSel.time).count();
			const bool selPhysLeft = m_VR->ResolvePhysicalHand(!s_HandSel.leftHand);
			const bool gripMatches = useReleased || (triggerBtnUse && s_HandSel.isButton) ||
			                         (leftGripDown && rightGripDown) || (selPhysLeft == leftGripDown);
			const bool needRecompute = !useReleased && !triggerBtnUse && (s_HandSel.state != HandSelState::Skipped) &&
			                           (selAge > 0.1f || (s_HandSel.state == HandSelState::Valid && !gripMatches) ||
			                            (s_HandSel.state == HandSelState::None && selAge > 0.03f));
			const int clientPlayerIdx = (m_Game->m_EngineClient && m_Game->m_EngineClient->IsInGame())
				? m_Game->m_EngineClient->GetLocalPlayer()
				: 0;
			void* clientPlayer = (clientPlayerIdx > 0)
				? m_Game->GetClientEntity(clientPlayerIdx)
				: nullptr;
			if (needRecompute && clientPlayer && !m_VR->m_In3DViewControlMenu &&
			    *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(clientPlayer) + 0x1738) == SourceEntities::kInvalidEHandle)
			{
				s_HandSel = ComputeHandUseSelection(clientPlayer);
				s_HandSelFrame = s_RenderFrameId;
				selAge = 0.0f;
			}

			if (selAge <= 0.25f && s_HandSel.state == HandSelState::None)
			{
				s_LastUseServerEntIndex = -1;
				return nullptr;
			}
			if (selAge <= 0.25f && s_HandSel.state == HandSelState::Valid)
			{
				void* srvEnt = ServerEntityByIndex(s_HandSel.entIndex);
				const bool clientEntAlive = s_HandSel.clientEnt && m_Game->GetClientEntity(s_HandSel.entIndex) == s_HandSel.clientEnt;
				if (srvEnt && clientEntAlive &&
				    SigScanner::IsPlausibleUserPtr(srvEnt, sizeof(uintptr_t)) &&
				    SigScanner::IsPlausibleUserPtr(s_HandSel.clientEnt, sizeof(uintptr_t)))
				{
					SigScanner::ServerRanges().Update(m_Game->m_BaseServer);
					SigScanner::ClientRanges().Update(m_Game->m_BaseClient);
					const auto srvSnap = SigScanner::ServerRanges().ReadSnapshot();
					const auto cliSnap = SigScanner::ClientRanges().ReadSnapshot();
					const uintptr_t srvVt = *reinterpret_cast<const uintptr_t*>(srvEnt);
					const uintptr_t cliVt = *reinterpret_cast<const uintptr_t*>(s_HandSel.clientEnt);
					if (srvVt && cliVt &&
					    srvSnap.IsReadable(reinterpret_cast<const void*>(srvVt + 0x254u), sizeof(void*)) &&
					    cliSnap.IsReadable(reinterpret_cast<const void*>(cliVt + 0x130u), sizeof(void*)))
					{
						auto fnSrvWSC = *reinterpret_cast<const Vector&(__thiscall**)(void*)>(srvVt + 0x254u);
						auto fnCliWSC = *reinterpret_cast<const Vector&(__thiscall**)(void*)>(cliVt + 0x130u);
						if (srvSnap.IsCode(reinterpret_cast<const void*>(fnSrvWSC)) &&
						    cliSnap.IsCode(reinterpret_cast<const void*>(fnCliWSC)))
						{
							const Vector dc = fnSrvWSC(srvEnt) - fnCliWSC(s_HandSel.clientEnt);
							if (dc.x * dc.x + dc.y * dc.y + dc.z * dc.z <= 32.0f * 32.0f)
							{
								if (!VRGrab::FilterServerPlayerUseTarget(m_Game, srvEnt, s_HandSel.entIndex, useJustPressed))
								{
									s_LastUseServerEntIndex = -1;
									return nullptr;
								}
								m_VR->m_UseWithLeftHand = s_HandSel.leftHand;
								s_LastUseServerEntIndex = s_HandSel.entIndex;
								return srvEnt;
							}
						}
					}
				}
			}
		}

		// Legacy server search fallback wrapped with exception-safe RAII guards.
		if (!g_CvarDotThresh) g_CvarDotThresh = VRCvar::FindVar("infra_player_use_dot_threshold");
		if (!g_CvarRangeExt)  g_CvarRangeExt  = VRCvar::FindVar("infra_player_use_range_extended");

		struct FindUseStateGuard
		{
			VR* vr;
			void* player;
			bool origOverrideEyeAngles;
			bool prevUseLeft;
			QAngle savedAng0, savedAng1, savedAng2, savedAng3;
			Vector savedAbsOrigin;
			VRCvar::RawConVarView* dotCvar;
			VRCvar::RawConVarView* rangeCvar;
			float* pDotFallback;
			float* pRangeFallback;
			float origDot;
			float origRange;

			static float* ValidateFallbackPtr(uintptr_t addr) noexcept
			{
				auto* ptr = reinterpret_cast<float*>(addr);
				return SigScanner::IsWritableMemoryRange(ptr, sizeof(float)) ? ptr : nullptr;
			}

			FindUseStateGuard(VR* v, void* p, uintptr_t baseSrv, VRCvar::RawConVarView* dVar, VRCvar::RawConVarView* rVar)
				: vr(v), player(p),
				  origOverrideEyeAngles(v->m_OverrideEyeAngles),
				  prevUseLeft(v->m_UseWithLeftHand),
				  savedAng0(*reinterpret_cast<QAngle*>(reinterpret_cast<uintptr_t>(p) + 0x14D8)),
				  savedAng1(*reinterpret_cast<QAngle*>(reinterpret_cast<uintptr_t>(p) + 0x14E4)),
				  savedAng2(*reinterpret_cast<QAngle*>(reinterpret_cast<uintptr_t>(p) + 0x14F0)),
				  savedAng3(*reinterpret_cast<QAngle*>(reinterpret_cast<uintptr_t>(p) + 0x14FC)),
				  savedAbsOrigin(*reinterpret_cast<Vector*>(reinterpret_cast<uintptr_t>(p) + 0x1CC)),
				  dotCvar(dVar), rangeCvar(rVar),
				  pDotFallback(ValidateFallbackPtr(baseSrv + Offsets::ServerRva::UseDotFallbackGlobal)),
				  pRangeFallback(ValidateFallbackPtr(baseSrv + Offsets::ServerRva::UseRangeFallbackGlobal)),
				  origDot(dVar ? VRCvar::ReadFloatDirect(dVar, 0.95f) : (pDotFallback ? *pDotFallback : 0.95f)),
				  origRange(rVar ? VRCvar::ReadFloatDirect(rVar, 96.0f) : (pRangeFallback ? *pRangeFallback : 96.0f))
			{}

			void SetThresholds(float dotVal, float rangeVal) const
			{
				if (dotCvar) VRCvar::WriteRawFloat(dotCvar, dotVal);
				else if (pDotFallback) *pDotFallback = dotVal;
				if (rangeCvar) VRCvar::WriteRawFloat(rangeCvar, rangeVal);
				else if (pRangeFallback) *pRangeFallback = rangeVal;
			}

			~FindUseStateGuard()
			{
				SetThresholds(origDot, origRange);
				s_HasCustomUseAngle = false;
				*reinterpret_cast<QAngle*>(reinterpret_cast<uintptr_t>(player) + 0x14D8) = savedAng0;
				*reinterpret_cast<QAngle*>(reinterpret_cast<uintptr_t>(player) + 0x14E4) = savedAng1;
				*reinterpret_cast<QAngle*>(reinterpret_cast<uintptr_t>(player) + 0x14F0) = savedAng2;
				*reinterpret_cast<QAngle*>(reinterpret_cast<uintptr_t>(player) + 0x14FC) = savedAng3;
				*reinterpret_cast<Vector*>(reinterpret_cast<uintptr_t>(player) + 0x1CC)  = savedAbsOrigin;
				vr->m_UseWithLeftHand = prevUseLeft;
				vr->m_OverrideEyeAngles = origOverrideEyeAngles;
			}
		} stateGuard(m_VR, ecx, m_Game->m_BaseServer, g_CvarDotThresh, g_CvarRangeExt);

		if (leftGripDown && !rightGripDown)
			m_VR->m_UseWithLeftHand = m_VR->ResolvePhysicalHand(false);
		else if (rightGripDown && !leftGripDown)
			m_VR->m_UseWithLeftHand = m_VR->ResolvePhysicalHand(true);

		SigScanner::ServerRanges().Update(m_Game->m_BaseServer);
		const auto srvSnapFallback = SigScanner::ServerRanges().ReadSnapshot();
		auto isEntityNearHandServer = [&srvSnapFallback](void* pEnt, const Vector& handPos, float maxDist) -> bool {
			if (!SigScanner::IsPlausibleUserPtr(pEnt, sizeof(uintptr_t)))
				return false;
			const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(pEnt);
			if (!vt || !srvSnapFallback.IsReadable(reinterpret_cast<const void*>(vt + 0x254u), sizeof(void*)))
				return true;
			auto fnWorldSpaceCenter = *reinterpret_cast<const Vector&(__thiscall**)(void*)>(vt + 0x254u);
			if (!fnWorldSpaceCenter || !srvSnapFallback.IsCode(reinterpret_cast<const void*>(fnWorldSpaceCenter)))
				return true;
			const Vector& center = fnWorldSpaceCenter(pEnt);
			if (!VRMath::IsFiniteVec(center))
				return false;
			const Vector d = center - handPos;
			return (d.x * d.x + d.y * d.y + d.z * d.z) <= (maxDist * maxDist);
		};

		auto applyServerHandAngles = [&](const QAngle& ang, const Vector& handPos) {
			*reinterpret_cast<QAngle*>(reinterpret_cast<uintptr_t>(ecx) + 0x14D8) = ang;
			*reinterpret_cast<QAngle*>(reinterpret_cast<uintptr_t>(ecx) + 0x14E4) = ang;
			*reinterpret_cast<QAngle*>(reinterpret_cast<uintptr_t>(ecx) + 0x14F0) = ang;
			*reinterpret_cast<QAngle*>(reinterpret_cast<uintptr_t>(ecx) + 0x14FC) = ang;
			*reinterpret_cast<Vector*>(reinterpret_cast<uintptr_t>(ecx) + 0x1CC)  = Vector(handPos.x, handPos.y, handPos.z - 36.0f);
			m_VR->m_OverrideEyeAngles = true;
		};

		auto tryServerHandProximity = [&](bool useLeftHand) -> void* {
			m_VR->m_UseWithLeftHand = useLeftHand;
			const bool actualLeft = m_VR->ResolvePhysicalHand(!useLeftHand);
			const Vector handPos = actualLeft ? m_VR->GetLeftPointerAbsPos() : m_VR->GetRightPointerAbsPos();
			const Vector& ptrFwd = actualLeft ? m_VR->m_LeftPointerFwd : m_VR->m_RightPointerFwd;
			const Vector& ptrUp  = actualLeft ? m_VR->m_LeftPointerUp  : m_VR->m_RightPointerUp;
			QAngle handAng;
			QAngle::VectorAngles(ptrFwd, ptrUp, handAng);

			stateGuard.SetThresholds(0.25f, 9.5f);

			const QAngle pitchedAng(std::clamp(handAng.x + 15.0f, -89.0f, 89.0f), handAng.y, 0.0f);
			s_CustomUseAngle = pitchedAng;
			s_HasCustomUseAngle = true;
			applyServerHandAngles(pitchedAng, handPos);
			void* cand = orig ? orig(ecx) : nullptr;
			s_HasCustomUseAngle = false;
			if (cand && isEntityNearHandServer(cand, handPos, 33.0f))
				return cand;
			return nullptr;
		};

		auto tryServerHandPointing = [&](bool useLeftHand) -> void* {
			m_VR->m_UseWithLeftHand = useLeftHand;
			const bool actualLeft = m_VR->ResolvePhysicalHand(!useLeftHand);
			const Vector handPos = actualLeft ? m_VR->GetLeftPointerAbsPos() : m_VR->GetRightPointerAbsPos();
			const Vector& ptrFwd = actualLeft ? m_VR->m_LeftPointerFwd : m_VR->m_RightPointerFwd;
			const Vector& ptrUp  = actualLeft ? m_VR->m_LeftPointerUp  : m_VR->m_RightPointerUp;
			QAngle handAng;
			QAngle::VectorAngles(ptrFwd, ptrUp, handAng);

			stateGuard.SetThresholds(0.78f, stateGuard.origRange);
			s_CustomUseAngle = handAng;
			s_HasCustomUseAngle = true;
			applyServerHandAngles(handAng, handPos);
			void* cand = orig ? orig(ecx) : nullptr;
			s_HasCustomUseAngle = false;
			return cand;
		};

		const bool primaryLeft = m_VR->m_UseWithLeftHand;
		void* result = tryServerHandProximity(primaryLeft);
		if (result)
		{
			stateGuard.prevUseLeft = primaryLeft;
		}
		else if (leftGripDown && rightGripDown)
		{
			void* otherProx = tryServerHandProximity(!primaryLeft);
			if (otherProx)
			{
				result = otherProx;
				stateGuard.prevUseLeft = !primaryLeft;
			}
		}
		if (!result)
		{
			auto handHasDigital = [&](bool useLeft) -> bool {
				const bool physLeft = m_VR->ResolvePhysicalHand(!useLeft);
				return physLeft ? leftDigitalDown : rightDigitalDown;
			};
			if (handHasDigital(primaryLeft))
			{
				result = tryServerHandPointing(primaryLeft);
				if (result)
					stateGuard.prevUseLeft = primaryLeft;
			}
			if (!result && leftGripDown && rightGripDown && handHasDigital(!primaryLeft))
			{
				void* otherPoint = tryServerHandPointing(!primaryLeft);
				if (otherPoint)
				{
					result = otherPoint;
					stateGuard.prevUseLeft = !primaryLeft;
				}
			}
		}

		if (result)
		{
			const int resIdx = EntityIndex ? EntityIndex(result) : -1;
			if (!VRGrab::FilterServerPlayerUseTarget(m_Game, result, resIdx, useJustPressed))
			{
				s_LastUseServerEntIndex = -1;
				return nullptr;
			}
			s_LastUseServerEntIndex = resIdx;
		}
		else
		{
			s_LastUseServerEntIndex = -1;
		}
		return result;
	}
	s_LastUseServerEntIndex = -1;
	return orig ? orig(ecx) : nullptr;
}

bool __fastcall Hooks::dUpdateObject(void* ecx, void* /*edx*/, void* pPlayer, float flError, bool bIsTeleport)
{
	HooksInternal::ScopedHookCall hookCall;
	const tUpdateObject orig = hkUpdateObject.fOriginal.Load();
	if (!hookCall.IsActive() || !orig)
		return orig ? orig(ecx, pPlayer, flError, bIsTeleport) : false;

	return HooksInternal::RunPickupUpdate(
		m_Game, m_VR, ecx, pPlayer, flError, false, bIsTeleport,
		[&](float effectiveError) {
			return orig(ecx, pPlayer, effectiveError, bIsTeleport);
		});
}

bool __fastcall Hooks::dUpdateObjectVM(void* ecx, void* /*edx*/, void* pPlayer, float flError)
{
	HooksInternal::ScopedHookCall hookCall;
	const tUpdateObjectVM orig = hkUpdateObjectVM.fOriginal.Load();
	if (!hookCall.IsActive() || !orig)
		return orig ? orig(ecx, pPlayer, flError) : false;

	return HooksInternal::RunPickupUpdate(
		m_Game, m_VR, ecx, pPlayer, flError, true, false,
		[&](float effectiveError) {
			return orig(ecx, pPlayer, effectiveError);
		});
}

double __fastcall Hooks::dGetCarryDistance(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled)
		return 3.0;
	const tGetCarryDistance orig = hkGetCarryDistance.fOriginal.Load();
	return orig ? orig(ecx) : 0.0;
}

void __fastcall Hooks::dGrabControllerSetTargetPosition(void* ecx, void* /*edx*/, const Vector& target, const QAngle& targetOrientation, bool bIsTeleport)
{
	HooksInternal::ScopedHookCall hookCall;
	const tGrabControllerSetTargetPosition orig = hkGrabControllerSetTargetPosition.fOriginal.Load();
	if (!orig)
		return;
	if (!hookCall.IsActive())
	{
		orig(ecx, target, targetOrientation, bIsTeleport);
		return;
	}
	Vector vrTarget = target;
	QAngle vrOrientation = targetOrientation;
	void* lastUseEnt = (HooksInternal::s_LastUseServerEntIndex > 0)
		? HooksInternal::ServerEntityByIndex(HooksInternal::s_LastUseServerEntIndex)
		: nullptr;
	if (VRGrab::ComputeTargetTransform(m_Game, m_VR, ecx, lastUseEnt, target, targetOrientation, bIsTeleport, vrTarget, vrOrientation))
	{
		orig(ecx, vrTarget, vrOrientation, bIsTeleport);
		return;
	}
	orig(ecx, target, targetOrientation, bIsTeleport);
}

double __fastcall Hooks::dGetCarryVerticalOffset(void* ecx, void* /*edx*/, void* pObject)
{
	HooksInternal::ScopedHookCall hookCall;
	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled)
		return 0.0;
	const tGetCarryVerticalOffset orig = hkGetCarryVerticalOffset.fOriginal.Load();
	return orig ? orig(ecx, pObject) : 0.0;
}
