#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "hands_internal.h"
#include "hand_pose_tables.h"
#include "../engine/game.h"
#include "../sdk/trace.h"
#include "../vr/vr_session.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
	using namespace VRHandsInternal;

	struct VisualFingerSmoothState
	{
		bool initialized = false;
		HandSurfaceFingerPose pose{};
		float smoothedSpreadAlpha = 0.0f;

		// Memoized target conformation result to avoid firing 150-250+ TraceRay calls every
		// 8.3 ms frame while the hand is stationary or moving slowly near a surface.
		bool hasCachedTarget = false;
		unsigned long long lastSolveMs = 0ULL;
		matrix3x4_t lastSolveWrist{};
		float lastSolveCurls[5]{};
		float lastSolveSplays[4]{};
		float lastSolvePalmarDist = 999.0f;
		bool lastSolveHadPalmContact = false;
		bool lastSolveHadFingerPush = false;
		bool lastSolveAnyActive = false;
		bool lastSolveAnyTouch = false;
		float lastSolveSpreadAlpha = 0.0f;
		HandSurfaceFingerPose cachedTargetPose{};
	};

	VisualFingerSmoothState s_FingerSmooth[2];
}

namespace VRHandsInternal
{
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
		unsigned long long nowMs)
	{
		if (!vr || handIdx < 0 || handIdx >= 2)
			return false;
		const bool isGrabbingThisHand = isHoldingThisHand || (vr->m_IsHoldingObject && vr->m_HoldingWithLeftHand == physicalLeft);
		const bool isBareHand = isVm1 ? (!vr->m_FlashlightEquipped) : vr->m_RightHandEmpty;
		if (!game || !game->m_EngineTrace || vr->IsCalibrationUiActive() || vr->m_InGameComputerActive || isGrabbingThisHand || !isBareHand ||
		    !VRMath::IsFiniteMatrix3x4(visualWrist) || !VRMath::IsFiniteVec(rawPalmPos))
		{
			s_SurfaceFingerSlots[handIdx].Clear();
			s_FingerSmooth[handIdx] = VisualFingerSmoothState{};
			return false;
		}

		const float safeDt = (std::isfinite(dt) && dt > 0.0f) ? ClampF(dt, 0.0005f, 0.05f) : (1.0f / 90.0f);
		const Vector wristPos(visualWrist[0][3], visualWrist[1][3], visualWrist[2][3]);
		const Vector wristDistal = NormalizeSafe(
			Vector(visualWrist[0][0], visualWrist[1][0], visualWrist[2][0]), Vector(1.0f, 0.0f, 0.0f));

		const Vector broadCenter = wristPos + wristDistal * 4.5f;
		bool broadHit = false;
		if (palmRes.broadphaseEvaluated && VecLen3(broadCenter - palmRes.broadphaseCenter) < 0.05f)
		{
			broadHit = palmRes.broadphaseHit;
		}
		else
		{
			Ray_t broadRay;
			std::memset(&broadRay, 0, sizeof(broadRay));
			broadRay.Init(broadCenter, broadCenter, Vector(-5.5f, -5.5f, -5.5f), Vector(5.5f, 5.5f, 5.5f));
			CGameTrace trBroad;
			std::memset(&trBroad, 0, sizeof(trBroad));
			trBroad.fraction = 1.0f;
			game->m_EngineTrace->TraceRay(broadRay, kMaskOpenHandSolid, &fingerFilter, &trBroad);
			broadHit = trBroad.DidHit();
		}

		VisualFingerSmoothState& fSm = s_FingerSmooth[handIdx];
		if (!broadHit && !palmRes.hadPalmContact && palmRes.palmarSurfaceDist > 1.80f)
		{
			fSm.hasCachedTarget = false;
			if (!fSm.initialized || fSm.pose.blendAlpha < 0.005f)
			{
				s_SurfaceFingerSlots[handIdx].Clear();
				fSm.initialized = false;
				fSm.pose.blendAlpha = 0.0f;
				fSm.smoothedSpreadAlpha = 0.0f;
				return false;
			}
			const float decay = std::exp(-safeDt * 18.0f);
			fSm.pose.blendAlpha *= decay;
			fSm.smoothedSpreadAlpha *= decay;
			if (fSm.pose.blendAlpha < 0.005f)
			{
				s_SurfaceFingerSlots[handIdx].Clear();
				fSm.initialized = false;
				fSm.pose.blendAlpha = 0.0f;
				fSm.smoothedSpreadAlpha = 0.0f;
			}
			else
			{
				WriteSurfaceFingerSlot(handIdx, fSm.pose, nowMs);
			}
			return false;
		}

		const auto& liveSplays = physicalLeft ? vr->m_LeftFingerSplay : vr->m_RightFingerSplay;

		// Pose-delta memoization: reuse the solved target pose when wrist/finger inputs barely changed
		// (33 ms refresh while stationary, 16 ms while moving slowly), while still running full-rate
		// exponential smoothing below every single frame.
		bool reuseCachedTarget = false;
		if (fSm.hasCachedTarget &&
		    fSm.lastSolveHadPalmContact == palmRes.hadPalmContact &&
		    fSm.lastSolveHadFingerPush == palmRes.hadFingerPushback &&
		    std::fabs(palmRes.palmarSurfaceDist - fSm.lastSolvePalmarDist) < 0.08f &&
		    nowMs >= fSm.lastSolveMs)
		{
			const unsigned long long ageMs = nowMs - fSm.lastSolveMs;
			if (ageMs < 33ULL)
			{
				const Vector prevWristPos(fSm.lastSolveWrist[0][3], fSm.lastSolveWrist[1][3], fSm.lastSolveWrist[2][3]);
				const float posDelta = VecLen3(wristPos - prevWristPos);
				const float rotDelta = ComputeRotationDeltaDeg(visualWrist, fSm.lastSolveWrist);
				float maxCurlDelta = 0.0f;
				for (int i = 0; i < 5; ++i)
					maxCurlDelta = std::max(maxCurlDelta, std::fabs(liveCurls[i] - fSm.lastSolveCurls[i]));
				float maxSplayDelta = 0.0f;
				for (int i = 0; i < 4; ++i)
					maxSplayDelta = std::max(maxSplayDelta, std::fabs(liveSplays[i] - fSm.lastSolveSplays[i]));

				const bool stationary = (posDelta < 0.12f && rotDelta < 1.2f && maxCurlDelta < 0.015f && maxSplayDelta < 0.025f);
				const bool slowMove = (ageMs < 16ULL && posDelta < 0.35f && rotDelta < 3.0f && maxCurlDelta < 0.03f && maxSplayDelta < 0.05f);
				if (stationary || slowMove)
					reuseCachedTarget = true;
			}
		}

		HandSurfaceFingerPose targetPose{};
		bool anyActive = false;
		bool anyFingerSurfaceTouch = false;
		float spreadAlpha = 0.0f;

		if (reuseCachedTarget)
		{
			targetPose = fSm.cachedTargetPose;
			anyActive = fSm.lastSolveAnyActive;
			anyFingerSurfaceTouch = fSm.lastSolveAnyTouch;
			spreadAlpha = fSm.lastSolveSpreadAlpha;
		}
		else
		{
		const auto& openThumb = isLeftModelRig
			? s_OpenCamLeftThumb
			: (usePhoneOpen ? s_OpenPhoneRightThumb : s_OpenCamRightThumb);
		const auto& openFingers = isLeftModelRig
			? s_OpenCamLeftFingers
			: (usePhoneOpen ? s_OpenPhoneRightFingers : s_OpenCamRightFingers);
		const float (&tipExtents)[5] = isLeftModelRig ? kLeftTipExtent : kRightTipExtent;
		const matrix3x4_t evalWrist = BuildEvalWristForMirror(visualWrist, mirrorLocalZ);

		const float drapeWeight = 1.0f - VRMath::SmoothStepRange(0.35f, 1.80f, palmRes.palmarSurfaceDist);
		const Vector* fallbackPalmN = palmRes.hadPalmContact ? &palmRes.contactNormal : nullptr;

		auto testPhalanxSegment = [&](const Vector& P, const Vector& Q, float r, Vector* outHitNormal = nullptr) -> bool
		{
			return TestPhalanxSegment(game->m_EngineTrace, fingerFilter, P, Q, r, kMaskOpenHandSolid, fallbackPalmN, outHitNormal);
		};

		auto testSweepChord = [&](const Vector& a, const Vector& b, float r) -> float
		{
			CGameTrace tr;
			RunZeroedBoxTrace(game->m_EngineTrace, fingerFilter, a, b, r, kMaskOpenHandSolid, tr);
			if (!tr.DidHit())
				return 2.0f;
			return tr.startsolid ? 0.0f : tr.fraction;
		};

		auto evalBiomechanicalCurl = [](int fingerSlot, float cBio, float outDeg[4])
		{
			if (cBio >= 0.0f)
			{
				EvalBareFingerCurlDeg(fingerSlot, cBio, outDeg);
			}
			else
			{
				const float t = ClampF(-cBio / 0.50f, 0.0f, 1.0f);
				for (int k = 0; k < 4; ++k)
					outDeg[k] = kBareFingerRestDeg[k] + t * (kDorsalBioMinDeg[k] - kBareFingerRestDeg[k]);
			}
		};

		auto evalFingerChain = [&](int fingerSlot, const float deg[4], float evalSplayDeg, matrix3x4_t outW[4], Vector outPts[5])
		{
			EvalFingerWorldChainFromWrist(evalWrist, openFingers[fingerSlot], tipExtents[fingerSlot + 1], deg, evalSplayDeg, outW, outPts);
		};

		float dorsalPushDeg[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
		float palmarDrapeDeg[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
		bool anyFingerDeviated = false;

		const float prevSpreadAlpha = fSm.initialized ? fSm.smoothedSpreadAlpha : 0.0f;
		const float physSpreadSign    = physicalLeft ? -1.0f : 1.0f;

		static constexpr float kMinJointDeg[4] = { -5.0f, -18.0f, -5.0f, -7.0f };
		static constexpr float kMaxJointDeg[4] = { 12.0f, 80.0f, 92.0f, 68.0f };
		static constexpr float kDrapeMaxDeg[4] = { 12.0f, 58.0f, 68.0f, 48.0f };

		for (int f = 0; f < 4; ++f)
		{
			const float cUser = ClampF(liveCurls[f + 1], 0.0f, 1.0f);
			const float basePhysSplay = ComputeBaseFingerSplayDeg(f, cUser, liveSplays[f], physicalLeft);
			const float workPhysSplay = basePhysSplay + physSpreadSign * kSplayWeights[f] * kSurfaceSpreadDeg[f] * prevSpreadAlpha;
			const float workEvalSplay = PhysicalSplayToEvalSplay(workPhysSplay, mirrorLocalZ);

			float userDeg[4]{};
			evalBiomechanicalCurl(f, cUser, userDeg);

			float theta[4]{ userDeg[0], userDeg[1], userDeg[2], userDeg[3] };
			matrix3x4_t W_chain[4]{};
			Vector pts[5]{};
			evalFingerChain(f, theta, workEvalSplay, W_chain, pts);

			int firstHitSeg = -1;
			Vector firstHitN(0.0f, 0.0f, 1.0f);
			for (int seg = 0; seg < 3; ++seg)
			{
				if (testPhalanxSegment(pts[seg + 1], pts[seg + 2], kFingerPhalanxRadii[f][seg], &firstHitN))
				{
					firstHitSeg = seg;
					break;
				}
			}

			auto allSegsClearAtBio = [&](float cBio) -> bool
			{
				float d[4]{};
				evalBiomechanicalCurl(f, cBio, d);
				matrix3x4_t wTmp[4]{};
				Vector pTmp[5]{};
				evalFingerChain(f, d, workEvalSplay, wTmp, pTmp);
				for (int seg = 0; seg < 3; ++seg)
				{
					if (testPhalanxSegment(pTmp[seg + 1], pTmp[seg + 2], kFingerPhalanxRadii[f][seg]))
						return false;
				}
				return true;
			};

			float indexDorsalScale = 1.0f;
			if (firstHitSeg >= 0)
			{
				anyFingerSurfaceTouch = true;
				if (f == 0)
				{
					indexDorsalScale = ComputeIndexAxialPokeDorsalScale(
						cUser, ComputeSegmentAxialPoke(pts[firstHitSeg + 1], pts[firstHitSeg + 2], firstHitN));
				}
				const matrix3x4_t& W_hit = W_chain[firstHitSeg + 1];
				const Vector tCurl(W_hit[0][1], W_hit[1][1], W_hit[2][1]);
				if (DotProduct(tCurl, firstHitN) < 0.15f)
				{
					float lo = -0.50f * indexDorsalScale;
					float hi = cUser;
					if (!allSegsClearAtBio(lo))
					{
						evalBiomechanicalCurl(f, lo, theta);
					}
					else
					{
						for (int it = 0; it < 6; ++it)
						{
							const float mid = 0.5f * (lo + hi);
							if (allSegsClearAtBio(mid))
								lo = mid;
							else
								hi = mid;
						}
						evalBiomechanicalCurl(f, lo, theta);
					}
				}
				else
				{
					float lo = cUser;
					float hi = 1.0f;
					if (!allSegsClearAtBio(hi))
					{
						evalBiomechanicalCurl(f, hi, theta);
					}
					else
					{
						for (int it = 0; it < 6; ++it)
						{
							const float mid = 0.5f * (lo + hi);
							if (allSegsClearAtBio(mid))
								hi = mid;
							else
								lo = mid;
						}
						evalBiomechanicalCurl(f, hi, theta);
					}
				}
			}

			matrix3x4_t W_parent = evalWrist;
			{
				matrix3x4_t T_meta{}, R_meta{}, T_kin{};
				std::memcpy(&T_meta, openFingers[f][0], sizeof(matrix3x4_t));
				BuildJointDeltaRotation(theta[0], 0.0f, R_meta);
				Mul3x4(T_meta, R_meta, T_kin);
				Mul3x4(W_parent, T_kin, W_parent);
			}

			bool fingerHadDrapeHit = false;
			for (int k = 1; k <= 3; ++k)
			{
				const float r = kFingerPhalanxRadii[f][k - 1];
				const float splayK = (k == 1) ? workEvalSplay : 0.0f;
				matrix3x4_t T_base{};
				std::memcpy(&T_base, openFingers[f][k], sizeof(matrix3x4_t));

				auto evalSingleJoint = [&](float candDeg, matrix3x4_t& outWk, Vector& outP, Vector& outQ)
				{
					matrix3x4_t R_delta{}, T_kin{};
					BuildJointDeltaRotation(candDeg, splayK, R_delta);
					Mul3x4(T_base, R_delta, T_kin);
					Mul3x4(W_parent, T_kin, outWk);
					outP = Vector(outWk[0][3], outWk[1][3], outWk[2][3]);
					if (k < 3)
					{
						outQ = TransformPoint3x4(
							outWk,
							openFingers[f][k + 1][0][3],
							openFingers[f][k + 1][1][3],
							openFingers[f][k + 1][2][3]);
					}
					else
					{
						outQ = TransformPoint3x4(outWk, tipExtents[f + 1], 0.0f, 0.0f);
					}
				};

				matrix3x4_t W_k{};
				Vector P{}, Q{}, hitN{};
				evalSingleJoint(theta[k], W_k, P, Q);

				if (testPhalanxSegment(P, Q, r, &hitN))
				{
					anyFingerSurfaceTouch = true;
					const Vector tCurl(W_k[0][1], W_k[1][1], W_k[2][1]);
					const float dirSign = (DotProduct(tCurl, hitN) < 0.15f) ? -1.0f : 1.0f;
					const float jointDorsalScale = (f == 0)
						? std::min(indexDorsalScale, ComputeIndexAxialPokeDorsalScale(cUser, ComputeSegmentAxialPoke(P, Q, hitN)))
						: 1.0f;
					const float minJointDeg = kMinJointDeg[k] * jointDorsalScale;
					const float limitDeg = (dirSign < 0.0f) ? minJointDeg : kMaxJointDeg[k];

					float prevBad = theta[k];
					float goodCand = theta[k];
					bool foundClear = false;
					for (int stp = 1; stp <= 5; ++stp)
					{
						float cand = theta[k] + dirSign * (12.0f * static_cast<float>(stp));
						const bool hitLimit = (dirSign < 0.0f) ? (cand <= limitDeg) : (cand >= limitDeg);
						cand = ClampF(cand, minJointDeg, kMaxJointDeg[k]);

						matrix3x4_t wTmp{};
						Vector pTmp{}, qTmp{};
						evalSingleJoint(cand, wTmp, pTmp, qTmp);
						if (!testPhalanxSegment(pTmp, qTmp, r))
						{
							goodCand = cand;
							foundClear = true;
							break;
						}
						prevBad = cand;
						if (hitLimit)
							break;
					}

					if (foundClear)
					{
						float bad = prevBad;
						float good = goodCand;
						for (int it = 0; it < 3; ++it)
						{
							const float mid = 0.5f * (bad + good);
							matrix3x4_t wTmp{};
							Vector pTmp{}, qTmp{};
							evalSingleJoint(mid, wTmp, pTmp, qTmp);
							if (testPhalanxSegment(pTmp, qTmp, r))
								bad = mid;
							else
								good = mid;
						}
						theta[k] = good;
					}
					else
					{
						theta[k] = limitDeg;
					}
				}
				else if (drapeWeight > 0.05f && cUser < 0.85f && theta[k] < kDrapeMaxDeg[k])
				{
					const float drapeLimit = theta[k] + (kDrapeMaxDeg[k] - theta[k]) * drapeWeight;
					if (drapeLimit > theta[k] + 0.5f)
					{
						const int steps = std::max(1, static_cast<int>(std::ceil((drapeLimit - theta[k]) / 15.0f)));
						const float stepSize = (drapeLimit - theta[k]) / static_cast<float>(steps);
						float thetaA = theta[k];
						matrix3x4_t wA{};
						Vector pA{}, qA{};
						evalSingleJoint(thetaA, wA, pA, qA);
						Vector mA = (pA + qA) * 0.5f;

						bool hitDuringDrape = false;
						for (int stp = 1; stp <= steps; ++stp)
						{
							const float thetaB = (stp == steps) ? drapeLimit : (theta[k] + stepSize * static_cast<float>(stp));
							matrix3x4_t wB{};
							Vector pB{}, qB{};
							evalSingleJoint(thetaB, wB, pB, qB);
							const Vector mB = (pB + qB) * 0.5f;

							const float fQ = testSweepChord(qA, qB, r);
							const float fM = testSweepChord(mA, mB, r);
							const float earliest = std::min(fQ, fM);
							if (earliest <= 1.0f)
							{
								theta[k] = thetaA + (thetaB - thetaA) * (earliest * 0.96f);
								hitDuringDrape = true;
								fingerHadDrapeHit = true;
								anyFingerSurfaceTouch = true;
								break;
							}
							thetaA = thetaB;
							qA = qB;
							mA = mB;
						}

						if (!hitDuringDrape && k > 1 && fingerHadDrapeHit)
							theta[k] = std::min(drapeLimit, theta[k] + 12.0f * drapeWeight);
					}
				}

				matrix3x4_t wFinal{};
				Vector pFinal{}, qFinal{};
				evalSingleJoint(theta[k], wFinal, pFinal, qFinal);
				W_parent = wFinal;
			}

			for (int k = 0; k < 4; ++k)
				targetPose.fingerCurlDeg[f][k] = theta[k];

			float dPush = 0.0f;
			float pDrape = 0.0f;
			for (int k = 1; k <= 3; ++k)
			{
				dPush += std::max(0.0f, userDeg[k] - theta[k]);
				pDrape += std::max(0.0f, theta[k] - userDeg[k]);
			}
			dorsalPushDeg[f] = dPush;
			palmarDrapeDeg[f] = pDrape;
			if (dPush > 1.0f || pDrape > 1.0f)
				anyFingerDeviated = true;
		}

		const float avgDorsalPush = 0.25f * (dorsalPushDeg[0] + dorsalPushDeg[1] + dorsalPushDeg[2] + dorsalPushDeg[3]);
		const float avgPalmarDrape = 0.25f * (palmarDrapeDeg[0] + palmarDrapeDeg[1] + palmarDrapeDeg[2] + palmarDrapeDeg[3]);
		const Vector finalPalmPos = TransformPoint3x4(visualWrist, palmLocal.x, palmLocal.y, palmLocal.z);
		const float mean4Curl = 0.25f * (liveCurls[1] + liveCurls[2] + liveCurls[3] + liveCurls[4]);
		const float openHandMask = 1.0f - VRMath::SmoothStepRange(0.55f, 0.78f, mean4Curl);
		const float flatSurfaceMask = 1.0f - VRMath::SmoothStepRange(8.0f, 22.0f, avgPalmarDrape);
		const float palmPressIn = palmRes.hadPalmContact
			? std::max(0.0f, DotProduct(finalPalmPos - rawPalmPos, palmRes.contactNormal))
			: 0.0f;
		const float spreadDrive = std::max(
			ClampF(avgDorsalPush / 30.0f, 0.0f, 1.0f) * 0.70f,
			VRMath::SmoothStepRange(0.10f, 1.50f, palmPressIn) * ((palmRes.palmarSurfaceDist < 0.80f) ? 1.0f : 0.0f));
		spreadAlpha = ClampF(spreadDrive * openHandMask * flatSurfaceMask, 0.0f, 1.0f);

		for (int f = 0; f < 4; ++f)
		{
			const float cUser = ClampF(liveCurls[f + 1], 0.0f, 1.0f);
			const float baseSplay = ComputeBaseFingerSplayDeg(f, cUser, liveSplays[f], physicalLeft);
			targetPose.fingerSplayDeg[f] = baseSplay + physSpreadSign * kSplayWeights[f] * kSurfaceSpreadDeg[f] * spreadAlpha;
		}

		// Thumb (CMC k=0, MCP k=1, IP k=2)
		const float modelThumbPalmarSign = isLeftModelRig ? 1.0f : -1.0f;
		const float physThumbPalmarSign = physicalLeft ? 1.0f : -1.0f;
		const float cThumb = ClampF(liveCurls[0], 0.0f, 1.0f);
		const float physBaseThumbSplay = ComputeBaseThumbSplayDeg(liveSplays[0], physicalLeft);
		const float evalBaseThumbSplay = PhysicalSplayToEvalSplay(physBaseThumbSplay, mirrorLocalZ);
		float tCurl[3]{};
		EvalBareThumbCurlDeg(cThumb, tCurl, isLeftModelRig);
		float tPitch[2] = { 0.0f, 0.0f };

		auto evalThumbChain = [&](const float cArr[3], const float pArr[2], matrix3x4_t outW[3], Vector outPts[4])
		{
			EvalThumbWorldChainFromWrist(evalWrist, openThumb, tipExtents[0], modelThumbPalmarSign, evalBaseThumbSplay, cArr, pArr, outW, outPts);
		};

		// Thumb CMC (k = 0)
		{
			constexpr float minCmcPitch = -13.0f;
			constexpr float maxCmcPitch = 24.0f;
			matrix3x4_t wT[3]{};
			Vector pT[4]{};
			evalThumbChain(tCurl, tPitch, wT, pT);
			Vector hitN{};
			if (testPhalanxSegment(pT[0], pT[1], kThumbPhalanxRadii[0], &hitN))
			{
				anyFingerSurfaceTouch = true;
				const Vector palmarDir(
					wT[0][0][2] * (-modelThumbPalmarSign),
					wT[0][1][2] * (-modelThumbPalmarSign),
					wT[0][2][2] * (-modelThumbPalmarSign));
				const float dirSign = (DotProduct(palmarDir, hitN) < 0.15f) ? -1.0f : 1.0f;
				const float limitDeg = (dirSign < 0.0f) ? minCmcPitch : maxCmcPitch;
				float prevBad = tPitch[0];
				float goodCand = tPitch[0];
				bool foundClear = false;
				for (int stp = 1; stp <= 5; ++stp)
				{
					float cand = tPitch[0] + dirSign * (10.0f * static_cast<float>(stp));
					const bool hitLim = (dirSign < 0.0f) ? (cand <= limitDeg) : (cand >= limitDeg);
					cand = ClampF(cand, minCmcPitch, maxCmcPitch);
					const float tmpP[2] = { cand, tPitch[1] };
					evalThumbChain(tCurl, tmpP, wT, pT);
					if (!testPhalanxSegment(pT[0], pT[1], kThumbPhalanxRadii[0]))
					{
						goodCand = cand;
						foundClear = true;
						break;
					}
					prevBad = cand;
					if (hitLim)
						break;
				}
				if (foundClear)
				{
					float bad = prevBad, good = goodCand;
					for (int it = 0; it < 3; ++it)
					{
						const float mid = 0.5f * (bad + good);
						const float tmpP[2] = { mid, tPitch[1] };
						evalThumbChain(tCurl, tmpP, wT, pT);
						if (testPhalanxSegment(pT[0], pT[1], kThumbPhalanxRadii[0]))
							bad = mid;
						else
							good = mid;
					}
					tPitch[0] = good;
				}
				else
				{
					tPitch[0] = limitDeg;
				}
				anyFingerDeviated = true;
			}
			else if (drapeWeight > 0.05f && cThumb < 0.80f && tPitch[0] < maxCmcPitch)
			{
				const float drapeLim = tPitch[0] + (maxCmcPitch - tPitch[0]) * drapeWeight;
				if (drapeLim > tPitch[0] + 0.5f)
				{
					const int steps = std::max(1, static_cast<int>(std::ceil((drapeLim - tPitch[0]) / 12.0f)));
					const float stepSize = (drapeLim - tPitch[0]) / static_cast<float>(steps);
					float pA = tPitch[0];
					Vector qA = pT[1];
					Vector mA = (pT[0] + pT[1]) * 0.5f;
					for (int stp = 1; stp <= steps; ++stp)
					{
						const float pB = (stp == steps) ? drapeLim : (tPitch[0] + stepSize * static_cast<float>(stp));
						const float tmpP[2] = { pB, tPitch[1] };
						evalThumbChain(tCurl, tmpP, wT, pT);
						const Vector qB = pT[1];
						const Vector mB = (pT[0] + pT[1]) * 0.5f;
						const float fQ = testSweepChord(qA, qB, kThumbPhalanxRadii[0]);
						const float fM = testSweepChord(mA, mB, kThumbPhalanxRadii[0]);
						const float earliest = std::min(fQ, fM);
						if (earliest <= 1.0f)
						{
							tPitch[0] = pA + (pB - pA) * (earliest * 0.96f);
							anyFingerDeviated = true;
							anyFingerSurfaceTouch = true;
							break;
						}
						pA = pB;
						qA = qB;
						mA = mB;
					}
				}
			}
		}

		// Flat-surface thumb radial abduction
		if (spreadAlpha > 0.01f)
		{
			matrix3x4_t wBase[3]{};
			Vector pBase[4]{};
			evalThumbChain(tCurl, tPitch, wBase, pBase);
			const bool baseBlocked =
				testPhalanxSegment(pBase[0], pBase[1], kThumbPhalanxRadii[0]) ||
				testPhalanxSegment(pBase[1], pBase[2], kThumbPhalanxRadii[1]) ||
				testPhalanxSegment(pBase[2], pBase[3], kThumbPhalanxRadii[2]);
			if (!baseBlocked)
			{
				const float cmcAbductDeg = isLeftModelRig ? 6.0f : 12.0f;
				for (float scale : { 1.0f, 0.5f })
				{
					const float candC[3] = {
						tCurl[0] - cmcAbductDeg * spreadAlpha * scale,
						tCurl[1] - 8.0f * spreadAlpha * scale,
						tCurl[2]
					};
					matrix3x4_t wCand[3]{};
					Vector pCand[4]{};
					evalThumbChain(candC, tPitch, wCand, pCand);
					if (!testPhalanxSegment(pCand[0], pCand[1], kThumbPhalanxRadii[0]) &&
						!testPhalanxSegment(pCand[1], pCand[2], kThumbPhalanxRadii[1]) &&
						!testPhalanxSegment(pCand[2], pCand[3], kThumbPhalanxRadii[2]))
					{
						tCurl[0] = candC[0];
						tCurl[1] = candC[1];
						break;
					}
				}
			}
		}

		// Thumb MCP + distal phalanx (k = 1)
		{
			matrix3x4_t wT[3]{};
			Vector pT[4]{};
			evalThumbChain(tCurl, tPitch, wT, pT);
			Vector hitN{};
			const bool hitSeg1 = testPhalanxSegment(pT[1], pT[2], kThumbPhalanxRadii[1], &hitN);
			const bool hitSeg2 = !hitSeg1 && testPhalanxSegment(pT[2], pT[3], kThumbPhalanxRadii[2], &hitN);
			auto thumbDistalHit = [&](const float cArr[3], const float pArr[2], Vector* outN = nullptr) -> bool
			{
				matrix3x4_t wTmp[3]{};
				Vector pTmp[4]{};
				evalThumbChain(cArr, pArr, wTmp, pTmp);
				if (testPhalanxSegment(pTmp[1], pTmp[2], kThumbPhalanxRadii[1], outN))
					return true;
				return testPhalanxSegment(pTmp[2], pTmp[3], kThumbPhalanxRadii[2], outN);
			};

			if (hitSeg1 || hitSeg2)
			{
				anyFingerSurfaceTouch = true;
				const Vector palmarDir(
					wT[1][0][2] * (-modelThumbPalmarSign),
					wT[1][1][2] * (-modelThumbPalmarSign),
					wT[1][2][2] * (-modelThumbPalmarSign));
				const float dirSign = (DotProduct(palmarDir, hitN) < 0.15f) ? -1.0f : 1.0f;
				const float limitDeg = (dirSign < 0.0f) ? -9.0f : 26.0f;
				float prevBad = tPitch[1];
				float goodCand = tPitch[1];
				bool foundClear = false;
				for (int stp = 1; stp <= 5; ++stp)
				{
					float cand = tPitch[1] + dirSign * (10.0f * static_cast<float>(stp));
					const bool hitLim = (dirSign < 0.0f) ? (cand <= limitDeg) : (cand >= limitDeg);
					cand = ClampF(cand, -9.0f, 26.0f);
					const float tmpP[2] = { tPitch[0], cand };
					if (!thumbDistalHit(tCurl, tmpP))
					{
						goodCand = cand;
						foundClear = true;
						break;
					}
					prevBad = cand;
					if (hitLim)
						break;
				}
				if (foundClear)
				{
					float bad = prevBad, good = goodCand;
					for (int it = 0; it < 3; ++it)
					{
						const float mid = 0.5f * (bad + good);
						const float tmpP[2] = { tPitch[0], mid };
						if (thumbDistalHit(tCurl, tmpP))
							bad = mid;
						else
							good = mid;
					}
					tPitch[1] = good;
				}
				else
				{
					tPitch[1] = limitDeg;
					Vector postHitN{};
					if (thumbDistalHit(tCurl, tPitch, &postHitN))
					{
						evalThumbChain(tCurl, tPitch, wT, pT);
						const Vector medDir(wT[1][0][1], wT[1][1][1], wT[1][2][1]);
						if (DotProduct(medDir, postHitN) < 0.15f)
						{
							const float origC1 = tCurl[1], origC2 = tCurl[2];
							for (int stp = 1; stp <= 6; ++stp)
							{
								const float frac = static_cast<float>(stp) / 6.0f;
								const float candC[3] = {
									tCurl[0],
									origC1 + (-9.0f - origC1) * frac,
									origC2 + (-5.0f - origC2) * frac
								};
								if (!thumbDistalHit(candC, tPitch))
								{
									tCurl[1] = candC[1];
									tCurl[2] = candC[2];
									break;
								}
							}
						}
					}
				}
				anyFingerDeviated = true;
			}
			else if (drapeWeight > 0.05f && cThumb < 0.80f && tPitch[1] < 26.0f)
			{
				const float drapeLim = tPitch[1] + (26.0f - tPitch[1]) * drapeWeight;
				if (drapeLim > tPitch[1] + 0.5f)
				{
					const int steps = std::max(1, static_cast<int>(std::ceil((drapeLim - tPitch[1]) / 12.0f)));
					const float stepSize = (drapeLim - tPitch[1]) / static_cast<float>(steps);
					float pA = tPitch[1];
					Vector p2A = pT[2], p3A = pT[3], mA = (pT[2] + pT[3]) * 0.5f;
					for (int stp = 1; stp <= steps; ++stp)
					{
						const float pB = (stp == steps) ? drapeLim : (tPitch[1] + stepSize * static_cast<float>(stp));
						const float tmpP[2] = { tPitch[0], pB };
						evalThumbChain(tCurl, tmpP, wT, pT);
						const Vector p2B = pT[2], p3B = pT[3], mB = (pT[2] + pT[3]) * 0.5f;
						const float f3 = testSweepChord(p3A, p3B, kThumbPhalanxRadii[2]);
						const float f2 = testSweepChord(p2A, p2B, kThumbPhalanxRadii[1]);
						const float fM = testSweepChord(mA, mB, kThumbPhalanxRadii[2]);
						const float earliest = std::min(f3, std::min(f2, fM));
						if (earliest <= 1.0f)
						{
							tPitch[1] = pA + (pB - pA) * (earliest * 0.96f);
							anyFingerDeviated = true;
							anyFingerSurfaceTouch = true;
							break;
						}
						pA = pB;
						p2A = p2B;
						p3A = p3B;
						mA = mB;
					}
				}
			}
		}

		// Store thumb curl in physical-hand nom space when model rig differs from physical hand
		if (physicalLeft != isLeftModelRig)
		{
			float physNom[3]{}, modelNom[3]{};
			EvalBareThumbCurlDeg(cThumb, physNom, physicalLeft);
			EvalBareThumbCurlDeg(cThumb, modelNom, isLeftModelRig);
			for (int k = 0; k < 3; ++k)
				targetPose.thumbCurlDeg[k] = physNom[k] + (tCurl[k] - modelNom[k]);
		}
		else
		{
			for (int k = 0; k < 3; ++k)
				targetPose.thumbCurlDeg[k] = tCurl[k];
		}
		targetPose.thumbSplayDeg[0] = physThumbPalmarSign * tPitch[0];
		targetPose.thumbSplayDeg[1] = physBaseThumbSplay + physThumbPalmarSign * tPitch[1];

		anyActive = palmRes.hadPalmContact || palmRes.hadFingerPushback || (drapeWeight > 0.05f) || (spreadAlpha > 0.02f) || anyFingerDeviated;

		fSm.hasCachedTarget = true;
		fSm.lastSolveMs = nowMs;
		fSm.lastSolveWrist = visualWrist;
		std::memcpy(fSm.lastSolveCurls, liveCurls, sizeof(fSm.lastSolveCurls));
		std::memcpy(fSm.lastSolveSplays, liveSplays, sizeof(fSm.lastSolveSplays));
		fSm.lastSolvePalmarDist = palmRes.palmarSurfaceDist;
		fSm.lastSolveHadPalmContact = palmRes.hadPalmContact;
		fSm.lastSolveHadFingerPush = palmRes.hadFingerPushback;
		fSm.lastSolveAnyActive = anyActive;
		fSm.lastSolveAnyTouch = anyFingerSurfaceTouch;
		fSm.lastSolveSpreadAlpha = spreadAlpha;
		fSm.cachedTargetPose = targetPose;
		}

		if (!fSm.initialized)
		{
			fSm.initialized = true;
			fSm.pose = targetPose;
			fSm.pose.blendAlpha = 0.0f;
			fSm.smoothedSpreadAlpha = spreadAlpha;
		}
		else
		{
			auto smoothJoint = [&](float cur, float tgt, bool dorsalEscape) -> float
			{
				if (!std::isfinite(cur))
					return std::isfinite(tgt) ? tgt : 0.0f;
				if (!std::isfinite(tgt))
					return cur;
				const float diff = tgt - cur;
				if (std::fabs(diff) < 0.55f)
					return cur;
				const float rate = dorsalEscape ? 38.0f : 22.0f;
				return cur + diff * (1.0f - std::exp(-safeDt * rate));
			};

			for (int f = 0; f < 4; ++f)
			{
				for (int k = 0; k < 4; ++k)
				{
					const bool dorsal = (targetPose.fingerCurlDeg[f][k] < fSm.pose.fingerCurlDeg[f][k]);
					fSm.pose.fingerCurlDeg[f][k] = smoothJoint(fSm.pose.fingerCurlDeg[f][k], targetPose.fingerCurlDeg[f][k], dorsal);
				}
				fSm.pose.fingerSplayDeg[f] = smoothJoint(fSm.pose.fingerSplayDeg[f], targetPose.fingerSplayDeg[f], false);
			}
			for (int k = 0; k < 3; ++k)
			{
				const bool dorsal = (targetPose.thumbCurlDeg[k] < fSm.pose.thumbCurlDeg[k]);
				fSm.pose.thumbCurlDeg[k] = smoothJoint(fSm.pose.thumbCurlDeg[k], targetPose.thumbCurlDeg[k], dorsal);
			}
			for (int k = 0; k < 2; ++k)
				fSm.pose.thumbSplayDeg[k] = smoothJoint(fSm.pose.thumbSplayDeg[k], targetPose.thumbSplayDeg[k], false);

			fSm.smoothedSpreadAlpha += (spreadAlpha - fSm.smoothedSpreadAlpha) * (1.0f - std::exp(-safeDt * 20.0f));
		}

		const float targetAlpha = anyActive ? 1.0f : 0.0f;
		const float alphaRate = anyActive ? 32.0f : 18.0f;
		fSm.pose.blendAlpha += (targetAlpha - fSm.pose.blendAlpha) * (1.0f - std::exp(-safeDt * alphaRate));

		if (fSm.pose.blendAlpha < 0.005f)
		{
			s_SurfaceFingerSlots[handIdx].Clear();
			if (!anyActive)
				fSm.initialized = false;
		}
		else
		{
			WriteSurfaceFingerSlot(handIdx, fSm.pose, nowMs);
		}
		return anyFingerSurfaceTouch;
	}

	void ResetFingerSurfaceSmoothing(int handIdx)
	{
		if (handIdx >= 0 && handIdx < 2)
			s_FingerSmooth[handIdx] = VisualFingerSmoothState{};
	}

	void ResetFingerSurfaceSmoothing()
	{
		ResetFingerSurfaceSmoothing(0);
		ResetFingerSurfaceSmoothing(1);
	}
}
