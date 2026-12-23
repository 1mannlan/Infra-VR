#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "hands_internal.h"
#include "hand_pose_tables.h"
#include "../engine/game.h"
#include "../engine/sigscanner.h"
#include "../sdk/trace.h"
#include "../vr/vr_session.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

namespace
{
	using namespace VRHandsInternal;

	bool PushPalmForLimitLockedFingers(
		IEngineTrace* engineTrace,
		CHandWorldPropTraceFilter& fingerFilter,
		const Vector& rawPalmPos,
		const matrix3x4_t& rawWrist,
		bool isPhysLeft,
		bool isLeftModelRig,
		bool mirrorLocalZ,
		bool usePhoneOpen,
		bool hadPalmContact,
		const Vector& palmContactNormal,
		const float curls5[5],
		const float splays4[4],
		unsigned int traceMask,
		Vector& ioPalmPos,
		bool& outBroadphaseEvaluated,
		bool& outBroadphaseHit,
		Vector& outBroadphaseCenter)
	{
		const auto& openThumb = isLeftModelRig
			? s_OpenCamLeftThumb
			: (usePhoneOpen ? s_OpenPhoneRightThumb : s_OpenCamRightThumb);
		const auto& openFingers = isLeftModelRig
			? s_OpenCamLeftFingers
			: (usePhoneOpen ? s_OpenPhoneRightFingers : s_OpenCamRightFingers);
		const float (&tipExtents)[5] = isLeftModelRig ? kLeftTipExtent : kRightTipExtent;

		const Vector rawWristPos(rawWrist[0][3], rawWrist[1][3], rawWrist[2][3]);
		const Vector wristDistal = NormalizeSafe(
			Vector(rawWrist[0][0], rawWrist[1][0], rawWrist[2][0]), Vector(1.0f, 0.0f, 0.0f));
		const Vector initShift = ioPalmPos - rawPalmPos;
		const Vector initWristPos = rawWristPos + initShift;
		const Vector broadCenter = initWristPos + wristDistal * 4.5f;
		if (!engineTrace || !VRMath::IsFiniteVec(broadCenter))
			return false;

		if (!outBroadphaseEvaluated || VecLen3(broadCenter - outBroadphaseCenter) >= 0.05f)
		{
			Ray_t broadRay;
			std::memset(&broadRay, 0, sizeof(broadRay));
			broadRay.Init(broadCenter, broadCenter, Vector(-5.5f, -5.5f, -5.5f), Vector(5.5f, 5.5f, 5.5f));
			CGameTrace trBroad;
			std::memset(&trBroad, 0, sizeof(trBroad));
			trBroad.fraction = 1.0f;
			engineTrace->TraceRay(broadRay, traceMask, &fingerFilter, &trBroad);
			outBroadphaseEvaluated = true;
			outBroadphaseHit = trBroad.DidHit();
			outBroadphaseCenter = broadCenter;
		}
		if (!outBroadphaseHit && !hadPalmContact)
			return false;

		const Vector preFingerPalm = ioPalmPos;
		const Vector* fallbackN = hadPalmContact ? &palmContactNormal : nullptr;
		const float thumbPalmarSign = isLeftModelRig ? 1.0f : -1.0f;
		const float cThumb = ClampF(curls5[0], 0.0f, 1.0f);
		const float physThumbSplay = ComputeBaseThumbSplayDeg(splays4[0], isPhysLeft);
		const float evalThumbSplay = PhysicalSplayToEvalSplay(physThumbSplay, mirrorLocalZ);

		for (int pass = 0; pass < 2; ++pass)
		{
			const Vector passStart = ioPalmPos;
			const Vector palmShift = passStart - rawPalmPos;
			matrix3x4_t candWrist = rawWrist;
			candWrist[0][3] += palmShift.x;
			candWrist[1][3] += palmShift.y;
			candWrist[2][3] += palmShift.z;
			const matrix3x4_t evalWrist = BuildEvalWristForMirror(candWrist, mirrorLocalZ);

			struct FingerConstraint
			{
				Vector n;
				float reqPalmDist;
			};
			FingerConstraint fConstraints[8]{};
			int fConstraintCount = 0;

			auto addFConstraint = [&](const Vector& n, float reqDist)
			{
				for (int i = 0; i < fConstraintCount; ++i)
				{
					if (DotProduct(fConstraints[i].n, n) > 0.96f)
					{
						if (reqDist > fConstraints[i].reqPalmDist)
						{
							fConstraints[i].n = n;
							fConstraints[i].reqPalmDist = reqDist;
						}
						return;
					}
				}
				if (fConstraintCount < 8)
				{
					fConstraints[fConstraintCount].n = n;
					fConstraints[fConstraintCount].reqPalmDist = reqDist;
					++fConstraintCount;
				}
			};

			auto accumulateChainPushback = [&](const Vector* chainPts, const float* chainRadii, int numSegs)
			{
				for (int s = 0; s < numSegs; ++s)
				{
					CGameTrace tr;
					RunZeroedBoxTrace(engineTrace, fingerFilter, chainPts[s], chainPts[s + 1], chainRadii[s], traceMask, tr);
					if (tr.startsolid)
						break;
					if (tr.fraction < 1.0f && VecLen3(tr.plane.normal) > 0.5f)
					{
						const Vector n = NormalizeSafe(tr.plane.normal, Vector(0.0f, 0.0f, 1.0f));
						const float dSurf = ExtractExactTracePlaneDist(tr, n, chainRadii[s]);
						float maxPen = (dSurf + chainRadii[s] + kTargetSkinClearance) - DotProduct(chainPts[s + 1], n);
						for (int j = s + 2; j <= numSegs; ++j)
						{
							// Check every distal joint behind the hit surface plane (not just startsolid),
							// so tips that already poked all the way through thin glass panes/doors still push back.
							const float candPen = (dSurf + chainRadii[j - 1] + kTargetSkinClearance) - DotProduct(chainPts[j], n);
							if (candPen > maxPen)
								maxPen = candPen;
						}
						if (maxPen > 1e-4f)
						{
							maxPen = std::min(maxPen, 4.2f);
							addFConstraint(n, DotProduct(passStart, n) + maxPen);
						}
						break;
					}
				}
			};

			// 4 Fingers (Index..Pinky)
			for (int f = 0; f < 4; ++f)
			{
				const float cUser = ClampF(curls5[f + 1], 0.0f, 1.0f);
				const float evalSplay = ComputeBaseFingerSplayDeg(f, cUser, splays4[f], isLeftModelRig);
				float userDeg[4]{};
				EvalBareFingerCurlDeg(f, cUser, userDeg);

				matrix3x4_t uW[4]{};
				Vector uPts[5]{};
				EvalFingerWorldChainFromWrist(evalWrist, openFingers[f], tipExtents[f + 1], userDeg, evalSplay, uW, uPts);

				int firstHitSeg = -1;
				Vector firstHitN(0.0f, 0.0f, 1.0f);
				for (int seg = 0; seg < 3; ++seg)
				{
					if (TestPhalanxSegment(engineTrace, fingerFilter, uPts[seg + 1], uPts[seg + 2], kFingerPhalanxRadii[f][seg], traceMask, fallbackN, &firstHitN))
					{
						firstHitSeg = seg;
						break;
					}
				}
				if (firstHitSeg < 0)
					continue;

				float limitDeg[4]{ userDeg[0], userDeg[1], userDeg[2], userDeg[3] };
				if (cUser < 0.70f)
				{
					const matrix3x4_t& W_hit = uW[firstHitSeg + 1];
					const Vector tCurl(W_hit[0][1], W_hit[1][1], W_hit[2][1]);
					if (DotProduct(tCurl, firstHitN) < 0.15f)
					{
						const float dorsalScale = (f == 0)
							? ComputeIndexAxialPokeDorsalScale(
								cUser, ComputeSegmentAxialPoke(uPts[firstHitSeg + 1], uPts[firstHitSeg + 2], firstHitN))
							: 1.0f;
						for (int k = 0; k < 4; ++k)
							limitDeg[k] = kBareFingerRestDeg[k] + dorsalScale * (kDorsalBioMinDeg[k] - kBareFingerRestDeg[k]);
					}
					else
					{
						EvalBareFingerCurlDeg(f, 1.0f, limitDeg);
					}
				}

				matrix3x4_t lW[4]{};
				Vector lPts[5]{};
				EvalFingerWorldChainFromWrist(evalWrist, openFingers[f], tipExtents[f + 1], limitDeg, evalSplay, lW, lPts);

				const Vector chainPts[5] = { passStart, lPts[1], lPts[2], lPts[3], lPts[4] };
				const float chainRadii[4] = { 0.34f, kFingerPhalanxRadii[f][0], kFingerPhalanxRadii[f][1], kFingerPhalanxRadii[f][2] };
				accumulateChainPushback(chainPts, chainRadii, 4);
			}

			// Thumb
			{
				float tCurl[3]{};
				EvalBareThumbCurlDeg(cThumb, tCurl, isLeftModelRig);
				constexpr float kZeroPitch[2] = { 0.0f, 0.0f };
				matrix3x4_t uTW[3]{};
				Vector uTPts[4]{};
				EvalThumbWorldChainFromWrist(evalWrist, openThumb, tipExtents[0], thumbPalmarSign, evalThumbSplay, tCurl, kZeroPitch, uTW, uTPts);

				int firstThumbSeg = -1;
				Vector firstThumbHitN(0.0f, 0.0f, 1.0f);
				for (int seg = 0; seg < 3; ++seg)
				{
					if (TestPhalanxSegment(engineTrace, fingerFilter, uTPts[seg], uTPts[seg + 1], kThumbPhalanxRadii[seg], traceMask, fallbackN, &firstThumbHitN))
					{
						firstThumbSeg = seg;
						break;
					}
				}
				if (firstThumbSeg >= 0)
				{
					float limitPitch[2] = { 0.0f, 0.0f };
					if (cThumb < 0.70f)
					{
						const matrix3x4_t& W_tHit = uTW[std::min(firstThumbSeg, 1)];
						const Vector palmarDir(
							W_tHit[0][2] * (-thumbPalmarSign),
							W_tHit[1][2] * (-thumbPalmarSign),
							W_tHit[2][2] * (-thumbPalmarSign));
						if (DotProduct(palmarDir, firstThumbHitN) < 0.15f)
						{
							limitPitch[0] = -13.0f;
							limitPitch[1] = -9.0f;
						}
						else
						{
							limitPitch[0] = 24.0f;
							limitPitch[1] = 26.0f;
						}
					}

					matrix3x4_t lTW[3]{};
					Vector lTPts[4]{};
					EvalThumbWorldChainFromWrist(evalWrist, openThumb, tipExtents[0], thumbPalmarSign, evalThumbSplay, tCurl, limitPitch, lTW, lTPts);

					const Vector chainPts[4] = { passStart, lTPts[1], lTPts[2], lTPts[3] };
					const float chainRadii[3] = { kThumbPhalanxRadii[0], kThumbPhalanxRadii[1], kThumbPhalanxRadii[2] };
					accumulateChainPushback(chainPts, chainRadii, 3);
				}
			}

			if (fConstraintCount == 0)
				break;

			for (int iter = 0; iter < 4; ++iter)
			{
				bool anyMoved = false;
				for (int i = 0; i < fConstraintCount; ++i)
				{
					const float pen = fConstraints[i].reqPalmDist - DotProduct(ioPalmPos, fConstraints[i].n);
					if (pen > 1e-4f)
					{
						ioPalmPos = ioPalmPos + fConstraints[i].n * pen;
						anyMoved = true;
					}
				}
				if (!anyMoved)
					break;
			}

			if (VecLen3(ioPalmPos - passStart) <= 1e-4f)
				break;
		}

		ioPalmPos = preFingerPalm + ClampVectorMaxLength(ioPalmPos - preFingerPalm, 4.5f);
		if (VecLen3(ioPalmPos - preFingerPalm) > 1e-3f)
		{
			CGameTrace trFVerify;
			RunZeroedBoxTrace(engineTrace, fingerFilter, preFingerPalm, ioPalmPos, 0.24f, traceMask, trFVerify);
			if (!trFVerify.startsolid && trFVerify.fraction < 1.0f)
				ioPalmPos = trFVerify.endpos;
		}

		return (VecLen3(ioPalmPos - preFingerPalm) > 0.015f);
	}

	Vector ResolveSlideSweep(
		IEngineTrace* engineTrace,
		CTraceFilter& filter,
		const Vector& targetPos,
		const Vector& hitPos,
		const Vector& n1,
		float hullRadius,
		unsigned int traceMask,
		float minSlideLen)
	{
		if (!VRMath::IsFiniteVec(hitPos))
			return Vector(0.0f, 0.0f, 0.0f);
		if (!engineTrace || !VRMath::IsFiniteVec(targetPos) || !VRMath::IsFiniteVec(n1) ||
		    !std::isfinite(hullRadius) || hullRadius < 0.0f)
		{
			return hitPos;
		}
		const Vector rem = targetPos - hitPos;
		const float vn = DotProduct(rem, n1);
		if (!std::isfinite(vn) || vn >= 0.0f)
			return hitPos;

		const Vector slideRem = rem - n1 * vn;
		const float slideLen = VecLen3(slideRem);
		if (!std::isfinite(slideLen) || slideLen <= minSlideLen)
			return hitPos;

		CGameTrace trSlide;
		RunZeroedBoxTrace(engineTrace, filter, hitPos + n1 * 0.015f, hitPos + slideRem + n1 * 0.015f, hullRadius, traceMask, trSlide);
		if (trSlide.startsolid)
			RunZeroedBoxTrace(engineTrace, filter, hitPos, hitPos + slideRem, hullRadius, traceMask, trSlide);

		if (trSlide.startsolid)
			return hitPos;
		if (trSlide.fraction >= 1.0f)
			return trSlide.endpos;

		const Vector hit2 = trSlide.endpos;
		const float n2Len = VecLen3(trSlide.plane.normal);
		if (n2Len > 0.5f)
		{
			const Vector n2 = trSlide.plane.normal * (1.0f / n2Len);
			Vector crease = CrossProduct(n1, n2);
			const float cLen = VecLen3(crease);
			if (cLen > 0.1f)
			{
				crease = crease * (1.0f / cLen);
				const float proj = DotProduct(targetPos - hit2, crease);
				if (std::isfinite(proj) && std::fabs(proj) > minSlideLen)
				{
					const Vector creaseEnd = hit2 + crease * proj;
					CGameTrace trCrease;
					RunZeroedBoxTrace(engineTrace, filter, hit2 + (n1 + n2) * 0.015f, creaseEnd + (n1 + n2) * 0.015f, hullRadius, traceMask, trCrease);
					if (trCrease.startsolid)
						RunZeroedBoxTrace(engineTrace, filter, hit2, creaseEnd, hullRadius, traceMask, trCrease);
					if (!trCrease.startsolid)
						return trCrease.endpos;
				}
			}
		}
		return hit2;
	}
}

namespace VRHandsInternal
{
	namespace
	{
		bool IsPtrInCachedClientReadable(const void* ptr, size_t len) noexcept
		{
			return SigScanner::ClientRanges().IsReadable(ptr, len, true);
		}
	}

	bool IsPtrInCachedClientCode(const void* ptr, size_t len) noexcept
	{
		return SigScanner::ClientRanges().IsCode(ptr, len, true);
	}

	bool IsClientRvaInCachedCode(uintptr_t clientBase, uintptr_t rva, size_t len) noexcept
	{
		return SigScanner::ClientRanges().IsRvaInCode(clientBase, rva, len);
	}

	void UpdateCachedClientModuleBounds(uintptr_t clientBase)
	{
		SigScanner::ClientRanges().Update(clientBase);
	}

	bool CHandWorldPropTraceFilter::RememberClass(IHandleEntity* ent, HandTraceEntityClass cls)
	{
		m_SharedCache.Insert(ent, cls);
		switch (cls)
		{
		case HandTraceEntityClass::AlwaysIgnore: return false;
		case HandTraceEntityClass::PhysicsProp:  return m_IncludePhysicsProps;
		case HandTraceEntityClass::AlwaysSolid:
		default:                                 return true;
		}
	}

	bool CHandWorldPropTraceFilter::ShouldHitEntity(IHandleEntity* pServerEntity, int contentsMask)
	{
		(void)contentsMask;
		if (!pServerEntity)
			return true;

		if (pServerEntity == m_LocalPass ||
			(m_Skip1 && pServerEntity == m_Skip1) ||
			(m_Skip2 && pServerEntity == m_Skip2) ||
			(m_Skip3 && pServerEntity == m_Skip3))
		{
			return false;
		}
		if (!m_CheckNPCs)
			return true;

		// Per-frame shared 1024-slot O(1) hash cache avoids repeated vtable + strcmp + VirtualQuery walks.
		HandTraceEntityClass cachedCls = HandTraceEntityClass::AlwaysSolid;
		if (m_SharedCache.Lookup(pServerEntity, cachedCls))
		{
			switch (cachedCls)
			{
			case HandTraceEntityClass::AlwaysIgnore: return false;
			case HandTraceEntityClass::PhysicsProp:  return m_IncludePhysicsProps;
			case HandTraceEntityClass::AlwaysSolid:
			default:                                 return true;
			}
		}

		if (!SigScanner::IsPlausibleUserPtr(pServerEntity, sizeof(void*)))
			return RememberClass(pServerEntity, HandTraceEntityClass::AlwaysSolid);
		const auto cliSnap = SigScanner::ClientRanges().ReadSnapshot();
		void* const* entVt = *reinterpret_cast<void* const* const*>(pServerEntity);
		if (!entVt || !cliSnap.IsReadable(entVt, sizeof(void*) * 8u))
			return RememberClass(pServerEntity, HandTraceEntityClass::AlwaysSolid);

		typedef void* (__thiscall *tNoArgPtrFn)(void* thisptr);
		auto fnGetBaseEntity = reinterpret_cast<tNoArgPtrFn>(entVt[7]);
		void* baseEnt = (fnGetBaseEntity && cliSnap.IsCode(reinterpret_cast<const void*>(fnGetBaseEntity), 4u))
			? fnGetBaseEntity(pServerEntity)
			: nullptr;
		if (!baseEnt)
			return RememberClass(pServerEntity, HandTraceEntityClass::AlwaysSolid);

		if (baseEnt == m_LocalPass ||
			(m_Skip1 && baseEnt == m_Skip1) ||
			(m_Skip2 && baseEnt == m_Skip2) ||
			(m_Skip3 && baseEnt == m_Skip3))
		{
			return false;
		}

		if (!SigScanner::IsPlausibleUserPtr(baseEnt, 0x358u))
			return RememberClass(pServerEntity, HandTraceEntityClass::AlwaysSolid);
		void* const* baseVt = *reinterpret_cast<void* const* const*>(baseEnt);
		if (!baseVt || !cliSnap.IsReadable(baseVt, sizeof(void*) * 153u))
			return RememberClass(pServerEntity, HandTraceEntityClass::AlwaysSolid);

		typedef bool (__thiscall *tEntityFlagFn)(void* thisptr);
		auto fnIsPlayer = reinterpret_cast<tEntityFlagFn>(baseVt[149]);
		auto fnIsNPC    = reinterpret_cast<tEntityFlagFn>(baseVt[152]);
		if ((fnIsPlayer && cliSnap.IsCode(reinterpret_cast<const void*>(fnIsPlayer), 4u) && fnIsPlayer(baseEnt)) ||
		    (fnIsNPC    && cliSnap.IsCode(reinterpret_cast<const void*>(fnIsNPC), 4u)    && fnIsNPC(baseEnt)))
		{
			return RememberClass(pServerEntity, HandTraceEntityClass::AlwaysIgnore);
		}

		const char* netName = nullptr;
		auto fnGetClientNetworkable = reinterpret_cast<tNoArgPtrFn>(entVt[4]);
		void* clientNet = (fnGetClientNetworkable && cliSnap.IsCode(reinterpret_cast<const void*>(fnGetClientNetworkable), 4u))
			? fnGetClientNetworkable(pServerEntity)
			: nullptr;
		if (SigScanner::IsPlausibleUserPtr(clientNet, sizeof(void*)))
		{
			void* const* netVt = *reinterpret_cast<void* const* const*>(clientNet);
			if (netVt && cliSnap.IsReadable(netVt, sizeof(void*) * 3u) &&
			    netVt[2] && cliSnap.IsCode(netVt[2], 4u))
			{
				auto fnGetClientClass = reinterpret_cast<tNoArgPtrFn>(netVt[2]);
				void* clientClass = fnGetClientClass(clientNet);
				if (clientClass && cliSnap.IsReadable(clientClass, 0x0Cu))
				{
					const char* candName = *reinterpret_cast<const char* const*>(reinterpret_cast<uintptr_t>(clientClass) + 0x08);
					if (candName && cliSnap.IsReadable(candName, 1u))
						netName = candName;
				}
			}
		}

		if (netName && netName[0] != '\0')
		{
			if (std::strcmp(netName, "CBaseButton") == 0 ||
				std::strcmp(netName, "CINFRAButton") == 0 ||
				std::strcmp(netName, "CMomentaryRotButton") == 0 ||
				std::strncmp(netName, "CFunc", 5) == 0)
			{
				// Ignore invisible BSP trigger/use volumes (e.g. computer_button_2 *61 with TOOLS/TOOLSNODRAW / 0 visible faces)
				// so bare hands never snag on giant invisible interaction boxes in front of monitors or panels.
				auto fnGetClientRenderable = reinterpret_cast<tNoArgPtrFn>(entVt[5]);
				void* pRend = (fnGetClientRenderable && cliSnap.IsCode(reinterpret_cast<const void*>(fnGetClientRenderable), 4u))
					? fnGetClientRenderable(pServerEntity)
					: nullptr;
				if (SigScanner::IsPlausibleUserPtr(pRend, sizeof(void*)))
				{
					void* const* rendVt = *reinterpret_cast<void* const* const*>(pRend);
					if (rendVt && cliSnap.IsReadable(rendVt, sizeof(void*) * 9u))
					{
						using tShouldDraw = bool(__thiscall*)(void*);
						using tGetModel = void* (__thiscall*)(void*);
						auto fnShouldDraw = reinterpret_cast<tShouldDraw>(rendVt[3]);
						if (fnShouldDraw && cliSnap.IsCode(reinterpret_cast<const void*>(fnShouldDraw), 4u) &&
						    !fnShouldDraw(pRend))
						{
							return false;
						}
						auto fnGetModel = reinterpret_cast<tGetModel>(rendVt[8]);
						void* pModel = (fnGetModel && cliSnap.IsCode(reinterpret_cast<const void*>(fnGetModel), 4u))
							? fnGetModel(pRend)
							: nullptr;
						Game* game = Game::Get();
						if (pModel && game && game->m_ModelInfo)
						{
							const char* mdlName = game->m_ModelInfo->GetModelName(pModel);
							if (mdlName && mdlName[0] == '*')
							{
								using tGetMatCount = int(__thiscall*)(void*, const void*);
								using tGetMats = void(__thiscall*)(void*, const void*, int, IMaterial**);
								static SigScanner::VtableSlotCache<> s_MatCountCache;
								static SigScanner::VtableSlotCache<> s_GetMatsCache;
								auto fnMatCount = s_MatCountCache.Resolve<tGetMatCount>(game->m_ModelInfo, 16u, 4u);
								if (fnMatCount)
								{
									const int matCount = fnMatCount(game->m_ModelInfo, pModel);
									if (matCount <= 0)
										return RememberClass(pServerEntity, HandTraceEntityClass::AlwaysIgnore);
									if (matCount <= 8)
									{
										if (auto fnGetMats = s_GetMatsCache.Resolve<tGetMats>(game->m_ModelInfo, 17u, 4u))
										{
											IMaterial* mats[8]{};
											fnGetMats(game->m_ModelInfo, pModel, matCount, mats);
											bool allToolInvisible = true;
											for (int m = 0; m < matCount; ++m)
											{
												const char* mn = mats[m] ? mats[m]->GetName() : nullptr;
												if (!mn || _strnicmp(mn, "tools/tools", 11) != 0)
												{
													allToolInvisible = false;
													break;
												}
											}
											if (allToolInvisible)
												return RememberClass(pServerEntity, HandTraceEntityClass::AlwaysIgnore);
										}
									}
								}
							}
						}
					}
				}
				return RememberClass(pServerEntity, HandTraceEntityClass::AlwaysSolid);
			}

			if (std::strcmp(netName, "CWorld") == 0 ||
				std::strstr(netName, "Door") != nullptr ||
				std::strcmp(netName, "CDynamicProp") == 0 ||
				std::strcmp(netName, "CStatueProp") == 0 ||
				std::strcmp(netName, "CBreakableSurface") == 0 ||
				std::strcmp(netName, "CINFRACrane") == 0 ||
				std::strcmp(netName, "CINFRABoat") == 0)
			{
				return RememberClass(pServerEntity, HandTraceEntityClass::AlwaysSolid);
			}

			if (std::strcmp(netName, "CINFRADocument") == 0 ||
				std::strcmp(netName, "CINFRA_Document") == 0 ||
				std::strcmp(netName, "CINFRAGeocache") == 0 ||
				std::strcmp(netName, "CINFRA_Geocache") == 0 ||
				std::strcmp(netName, "CINFRACamera") == 0 ||
				std::strcmp(netName, "C_INFRACamera") == 0 ||
				std::strcmp(netName, "CINFRAPhone") == 0 ||
				std::strcmp(netName, "CINFRAHands") == 0 ||
				std::strcmp(netName, "C_INFRAHands") == 0 ||
				std::strcmp(netName, "CINFRA_ViewModel") == 0 ||
				std::strcmp(netName, "CPredictedViewModel") == 0 ||
				std::strcmp(netName, "CBaseViewModel") == 0 ||
				std::strcmp(netName, "CRagdollProp") == 0 ||
				std::strcmp(netName, "CRagdollPropAttached") == 0 ||
				std::strcmp(netName, "C_ClientRagdoll") == 0 ||
				std::strcmp(netName, "CClientRagdoll") == 0 ||
				std::strncmp(netName, "CWeapon", 7) == 0 ||
				std::strncmp(netName, "C_Weapon", 8) == 0 ||
				std::strncmp(netName, "CBaseCombatWeapon", 17) == 0 ||
				std::strncmp(netName, "CItem", 5) == 0)
			{
				return RememberClass(pServerEntity, HandTraceEntityClass::AlwaysIgnore);
			}

			if (std::strcmp(netName, "CPhysicsProp") == 0 ||
				std::strcmp(netName, "CPhysicsPropMultiplayer") == 0 ||
				std::strcmp(netName, "CPhysBox") == 0 ||
				std::strcmp(netName, "CPhysBoxMultiplayer") == 0 ||
				std::strcmp(netName, "CBreakableProp") == 0)
			{
				return RememberClass(pServerEntity, HandTraceEntityClass::PhysicsProp);
			}
		}

		const uint8_t moveType = *reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(baseEnt) + 0x354);
		if (moveType == 6u || moveType == 5u)
		{
			if (!netName || netName[0] == '\0')
				return RememberClass(pServerEntity, HandTraceEntityClass::AlwaysIgnore);
			return RememberClass(pServerEntity, HandTraceEntityClass::PhysicsProp);
		}

		return RememberClass(pServerEntity, HandTraceEntityClass::AlwaysSolid);
	}

	Vector GetPalmCenterInWristLocal(HandSkinPreset preset)
	{
		switch (preset)
		{
		case HandSkinPreset::LeftPhone:
			return Vector(3.25f, 0.02f, -0.20f); // Exact mirror of RightPhone (+0.20)
		case HandSkinPreset::LeftLight:
		case HandSkinPreset::LeftSuper:
			return Vector(3.30f, -0.42f, -0.42f);
		case HandSkinPreset::RightPhone:
			return Vector(3.25f, 0.02f, 0.20f);
		case HandSkinPreset::RightCam:
		case HandSkinPreset::RightSuper:
		default:
			return Vector(3.25f, -0.30f, 0.20f);
		}
	}

	Vector ComputeSafeElbowAnchor(const Vector& safeShoulder, const Vector& palmPos, const Vector& wristDistal)
	{
		if (!VRMath::IsFiniteVec(safeShoulder) || !VRMath::IsFiniteVec(palmPos))
			return VRMath::IsFiniteVec(safeShoulder) ? safeShoulder : Vector(0.0f, 0.0f, 0.0f);

		const Vector armVec = palmPos - safeShoulder;
		const float armLen = VecLen3(armVec);
		if (!std::isfinite(armLen) || armLen <= 1e-4f)
			return safeShoulder;

		const Vector armDir = armVec * (1.0f / armLen);
		const Vector safeDistal = VRMath::IsFiniteVec(wristDistal) ? wristDistal : armDir;
		const float align = ClampF(DotProduct(safeDistal, armDir), 0.0f, 1.0f);
		const Vector foreDir = NormalizeSafe(
			armDir * (1.0f - 0.45f * align) + safeDistal * (0.45f * align),
			armDir);
		const float backDist = std::min(11.5f, armLen * 0.65f);
		Vector elbow = palmPos - foreDir * backDist;

		const float projFromPalm = DotProduct(elbow - palmPos, armDir);
		if (projFromPalm > 0.0f)
			elbow = elbow - armDir * projFromPalm;
		return elbow;
	}

	Vector SweepHandPalmHullWithSlide(
		IEngineTrace* engineTrace,
		CHandWorldPropTraceFilter& filter,
		const Vector& headAnchor,
		const Vector& safeShoulder,
		const Vector& elbowAnchor,
		const Vector& desiredPalm,
		float hullRadius,
		unsigned int traceMask)
	{
		if (!engineTrace)
			return desiredPalm;

		auto runBoxTrace = [&](const Vector& start, const Vector& end, float r, unsigned int mask, CGameTrace& tr)
		{
			RunZeroedBoxTrace(engineTrace, filter, start, end, r, mask, tr);
		};

		auto resolveHitSlide = [&](const Vector& hitPos, const Vector& rawNormal) -> Vector
		{
			const float n1Len = VecLen3(rawNormal);
			if (n1Len <= 0.5f)
				return hitPos;
			const Vector n1 = rawNormal * (1.0f / n1Len);
			return ResolveSlideSweep(engineTrace, filter, desiredPalm, hitPos, n1, hullRadius, traceMask, 0.05f);
		};

		CGameTrace trElbow;
		runBoxTrace(safeShoulder, elbowAnchor, hullRadius, traceMask, trElbow);
		if (!trElbow.startsolid)
		{
			if (trElbow.fraction < 1.0f)
				return resolveHitSlide(trElbow.endpos, trElbow.plane.normal);

			CGameTrace trPalm;
			runBoxTrace(elbowAnchor, desiredPalm, hullRadius, traceMask, trPalm);
			if (!trPalm.startsolid)
			{
				if (trPalm.fraction >= 1.0f)
					return desiredPalm;
				return resolveHitSlide(trPalm.endpos, trPalm.plane.normal);
			}
		}

		CGameTrace trHeadHull;
		runBoxTrace(headAnchor, desiredPalm, hullRadius, traceMask, trHeadHull);
		if (!trHeadHull.startsolid)
		{
			if (trHeadHull.fraction >= 1.0f)
				return desiredPalm;
			return resolveHitSlide(trHeadHull.endpos, trHeadHull.plane.normal);
		}

		CGameTrace trLine;
		runBoxTrace(headAnchor, desiredPalm, 0.0f, traceMask, trLine);
		if (!trLine.startsolid && trLine.fraction < 1.0f)
			return trLine.endpos;

		return desiredPalm;
	}

	PalmContactResult ResolveOpenHandPalmContact(
		IEngineTrace* engineTrace,
		CHandWorldPropTraceFilter& palmFilter,
		CHandWorldPropTraceFilter& fingerFilter,
		const Vector& headAnchor,
		const Vector& safeShoulder,
		const Vector& rawPalmPos,
		const matrix3x4_t& rawWrist,
		HandSkinPreset preset,
		bool isPhysLeft,
		bool isLeftModelRig,
		bool mirrorLocalZ,
		const float curls5[5],
		const float splays4[4],
		bool isBareHand,
		bool usePhoneOpen,
		bool hasPrevVisualPalm,
		const Vector& prevVisualPalm,
		unsigned int traceMask)
	{
		PalmContactResult out{};
		out.resolvedPalm = rawPalmPos;
		out.hardSafePalm = rawPalmPos;
		if (!engineTrace || !VRMath::IsFiniteVec(rawPalmPos) || !VRMath::IsFiniteMatrix3x4(rawWrist) ||
		    !VRMath::IsFiniteVec(headAnchor) || !VRMath::IsFiniteVec(safeShoulder))
		{
			return out;
		}

		auto sweepAndSlideCore = [&](const Vector& startPt, Vector& outPalm, bool& outHit, Vector& outN) -> bool
		{
			CGameTrace tr;
			RunZeroedBoxTrace(engineTrace, palmFilter, startPt, rawPalmPos, kPalmCoreRadius, traceMask, tr);
			if (tr.startsolid)
				return false;
			if (tr.fraction >= 1.0f)
			{
				outPalm = rawPalmPos;
				outHit = false;
				outN = Vector(0.0f, 0.0f, 0.0f);
				return true;
			}

			const Vector hit1 = tr.endpos;
			if (VecLen3(tr.plane.normal) <= 0.5f)
			{
				outPalm = hit1;
				outHit = false;
				outN = Vector(0.0f, 0.0f, 0.0f);
				return true;
			}

			const Vector n1 = NormalizeSafe(tr.plane.normal, Vector(0.0f, 0.0f, 1.0f));
			outHit = true;
			outN = n1;
			outPalm = ResolveSlideSweep(engineTrace, palmFilter, rawPalmPos, hit1, n1, kPalmCoreRadius, traceMask, 0.04f);
			return true;
		};

		Vector palmPos = rawPalmPos;
		bool coreOk = false;
		if (hasPrevVisualPalm && VecLen3(rawPalmPos - prevVisualPalm) <= 14.0f)
			coreOk = sweepAndSlideCore(prevVisualPalm, palmPos, out.hadPalmContact, out.contactNormal);
		if (!coreOk)
			coreOk = sweepAndSlideCore(safeShoulder, palmPos, out.hadPalmContact, out.contactNormal);
		if (!coreOk)
			coreOk = sweepAndSlideCore(headAnchor, palmPos, out.hadPalmContact, out.contactNormal);
		if (!coreOk)
		{
			CGameTrace trLine;
			RunZeroedBoxTrace(engineTrace, palmFilter, headAnchor, rawPalmPos, 0.0f, traceMask, trLine);
			if (!trLine.startsolid && trLine.fraction < 1.0f)
			{
				palmPos = trLine.endpos;
				if (VecLen3(trLine.plane.normal) > 0.5f)
				{
					out.hadPalmContact = true;
					out.contactNormal = NormalizeSafe(trLine.plane.normal, Vector(0.0f, 0.0f, 1.0f));
				}
			}
		}

		out.hardSafePalm = palmPos;

		float palmSkinY = 0.76f;
		float dorsalSkinY = 0.75f;
		switch (preset)
		{
		case HandSkinPreset::RightPhone:
		case HandSkinPreset::LeftPhone:
			palmSkinY = 0.73f;
			dorsalSkinY = 0.75f;
			break;
		case HandSkinPreset::LeftLight:
		case HandSkinPreset::LeftSuper:
			palmSkinY = 0.90f;
			dorsalSkinY = 0.78f;
			break;
		case HandSkinPreset::RightCam:
		case HandSkinPreset::RightSuper:
		default:
			palmSkinY = 0.76f;
			dorsalSkinY = 0.75f;
			break;
		}

		const float meanCurl = 0.25f * (curls5[1] + curls5[2] + curls5[3] + curls5[4]);
		const float fistFactor = VRMath::SmoothStepRange(0.65f, 0.90f, meanCurl);
		const float effPalmY = palmSkinY + 0.42f * fistFactor;
		const float distalX  = 1.25f + 0.55f * fistFactor;
		const float sideZ    = 1.25f;
		const float thumbSign = isPhysLeft ? -1.0f : 1.0f;

		if (!VRMath::IsFiniteVec(palmPos))
			palmPos = rawPalmPos;

		// For bare hands in open air, run a single +/-5.5u superset broadphase box around the hand
		// (using fingerFilter, which is a strict superset of palmFilter) so open-air frames avoid
		// both the +/-2.4u palm broadphase and the +/-5.5u finger broadphase + proximity traces.
		if (isBareHand && !out.hadPalmContact)
		{
			const Vector rawWristPos(rawWrist[0][3], rawWrist[1][3], rawWrist[2][3]);
			const Vector wristDistal = NormalizeSafe(
				Vector(rawWrist[0][0], rawWrist[1][0], rawWrist[2][0]), Vector(1.0f, 0.0f, 0.0f));
			const Vector handBroadCenter = (rawWristPos + (palmPos - rawPalmPos)) + wristDistal * 4.5f;
			if (VRMath::IsFiniteVec(handBroadCenter))
			{
				Ray_t handBroadRay;
				std::memset(&handBroadRay, 0, sizeof(handBroadRay));
				handBroadRay.Init(handBroadCenter, handBroadCenter, Vector(-5.5f, -5.5f, -5.5f), Vector(5.5f, 5.5f, 5.5f));
				CGameTrace trHandBroad;
				std::memset(&trHandBroad, 0, sizeof(trHandBroad));
				trHandBroad.fraction = 1.0f;
				engineTrace->TraceRay(handBroadRay, traceMask, &fingerFilter, &trHandBroad);
				out.broadphaseEvaluated = true;
				out.broadphaseHit = trHandBroad.DidHit();
				out.broadphaseCenter = handBroadCenter;
				if (!out.broadphaseHit)
				{
					out.resolvedPalm = palmPos;
					return out;
				}
			}
		}

		Ray_t broadRay;
		std::memset(&broadRay, 0, sizeof(broadRay));
		broadRay.Init(palmPos, palmPos, Vector(-2.4f, -2.4f, -2.4f), Vector(2.4f, 2.4f, 2.4f));
		CGameTrace trBroad;
		std::memset(&trBroad, 0, sizeof(trBroad));
		trBroad.fraction = 1.0f;
		engineTrace->TraceRay(broadRay, traceMask, &palmFilter, &trBroad);

		if (trBroad.DidHit() || out.hadPalmContact)
		{
			struct LocalConstraint
			{
				Vector n;
				float reqPalmDist;
			};
			LocalConstraint constraints[6]{};
			int constraintCount = 0;

			auto addConstraint = [&](const Vector& n, float reqDist)
			{
				for (int i = 0; i < constraintCount; ++i)
				{
					if (DotProduct(constraints[i].n, n) > 0.985f)
					{
						if (reqDist > constraints[i].reqPalmDist)
						{
							constraints[i].n = n;
							constraints[i].reqPalmDist = reqDist;
						}
						return;
					}
				}
				if (constraintCount < 6)
				{
					constraints[constraintCount].n = n;
					constraints[constraintCount].reqPalmDist = reqDist;
					++constraintCount;
				}
			};

			constexpr float kProbeRadius = 0.10f;
			for (int pass = 0; pass < 2; ++pass)
			{
				const Vector passStartPalm = palmPos;
				const int prevCount = constraintCount;

				struct LocalProbeSpec
				{
					Vector localA;
					Vector localB;
					bool hasAnchor;
				};
				const LocalProbeSpec specs[8] = {
					{ Vector(0.0f, 0.0f, 0.0f),                 Vector(0.0f,  effPalmY, 0.0f),                   false },
					{ Vector(-0.85f, 0.0f, 0.0f),               Vector(-0.85f, effPalmY * 0.95f, 0.0f),          true  },
					{ Vector( 0.95f, 0.0f,  0.60f * thumbSign), Vector( 0.95f, effPalmY * 0.95f,  0.60f * thumbSign), true },
					{ Vector( 0.95f, 0.0f, -0.60f * thumbSign), Vector( 0.95f, effPalmY * 0.95f, -0.60f * thumbSign), true },
					{ Vector(0.0f, 0.0f, 0.0f),                 Vector(0.0f, -dorsalSkinY, 0.0f),                false },
					{ Vector(0.0f, 0.0f, 0.0f),                 Vector(distalX, 0.0f, 0.0f),                     false },
					{ Vector(0.0f, 0.0f, 0.0f),                 Vector(0.0f, 0.0f,  sideZ * thumbSign),          false },
					{ Vector(0.0f, 0.0f, 0.0f),                 Vector(0.0f, 0.0f, -sideZ * thumbSign),          false }
				};

				for (int si = 0; si < 8; ++si)
				{
					Vector segStart = passStartPalm;
					Vector segEnd = passStartPalm + RotateVec3x4(rawWrist, specs[si].localB);

					if (specs[si].hasAnchor)
					{
						const Vector anchorWorld = passStartPalm + RotateVec3x4(rawWrist, specs[si].localA);
						CGameTrace trA;
						RunZeroedBoxTrace(engineTrace, palmFilter, passStartPalm, anchorWorld, kProbeRadius, traceMask, trA);
						if (trA.startsolid)
							continue;
						if (trA.fraction < 1.0f)
						{
							if (VecLen3(trA.plane.normal) > 0.5f)
							{
								const Vector n = NormalizeSafe(trA.plane.normal, Vector(0.0f, 0.0f, 1.0f));
								const float dSurf = ExtractExactTracePlaneDist(trA, n, kProbeRadius);
								const float pen = (dSurf + kTargetSkinClearance) - DotProduct(anchorWorld, n);
								if (pen > 1e-4f)
								{
									const float maxPush = std::max(VecLen3(anchorWorld - passStartPalm), 0.15f);
									addConstraint(n, DotProduct(passStartPalm, n) + std::min(pen, maxPush));
								}
							}
							continue;
						}
						segStart = anchorWorld;
					}

					CGameTrace trB;
					RunZeroedBoxTrace(engineTrace, palmFilter, segStart, segEnd, kProbeRadius, traceMask, trB);
					if (!trB.startsolid && trB.fraction < 1.0f && VecLen3(trB.plane.normal) > 0.5f)
					{
						const Vector n = NormalizeSafe(trB.plane.normal, Vector(0.0f, 0.0f, 1.0f));
						const float dSurf = ExtractExactTracePlaneDist(trB, n, kProbeRadius);
						const float pen = (dSurf + kTargetSkinClearance) - DotProduct(segEnd, n);
						if (pen > 1e-4f)
						{
							const float maxPush = std::max(VecLen3(segEnd - segStart), 0.15f);
							addConstraint(n, DotProduct(passStartPalm, n) + std::min(pen, maxPush));
						}
					}
				}

				if (constraintCount == 0)
					break;

				for (int iter = 0; iter < 4; ++iter)
				{
					bool anyMoved = false;
					for (int i = 0; i < constraintCount; ++i)
					{
						const float pen = constraints[i].reqPalmDist - DotProduct(palmPos, constraints[i].n);
						if (pen > 1e-4f)
						{
							palmPos = palmPos + constraints[i].n * pen;
							anyMoved = true;
						}
					}
					if (!anyMoved)
						break;
				}

				if (constraintCount == prevCount && VecLen3(palmPos - passStartPalm) <= 1e-4f)
					break;
			}

			const Vector step2Delta = palmPos - out.hardSafePalm;
			const float step2Len = VecLen3(step2Delta);
			if (step2Len > 1.6f)
				palmPos = out.hardSafePalm + step2Delta * (1.6f / step2Len);

			if (VecLen3(palmPos - out.hardSafePalm) > 1e-3f)
			{
				CGameTrace trVerify;
				RunZeroedBoxTrace(engineTrace, palmFilter, out.hardSafePalm, palmPos, 0.24f, traceMask, trVerify);
				if (!trVerify.startsolid && trVerify.fraction < 1.0f)
					palmPos = trVerify.endpos;
			}

			const Vector netStep2 = palmPos - out.hardSafePalm;
			if (VecLen3(netStep2) > 0.02f && constraintCount > 0)
			{
				int bestIdx = 0;
				float bestProj = -1e30f;
				for (int i = 0; i < constraintCount; ++i)
				{
					const float proj = DotProduct(netStep2, constraints[i].n);
					if (proj > bestProj)
					{
						bestProj = proj;
						bestIdx = i;
					}
				}
				if (bestProj > 0.005f)
				{
					out.hadPalmContact = true;
					out.contactNormal = constraints[bestIdx].n;
				}
			}
		}

		if (isBareHand)
		{
			out.hadFingerPushback = PushPalmForLimitLockedFingers(
				engineTrace,
				fingerFilter,
				rawPalmPos,
				rawWrist,
				isPhysLeft,
				isLeftModelRig,
				mirrorLocalZ,
				usePhoneOpen,
				out.hadPalmContact,
				out.contactNormal,
				curls5,
				splays4,
				traceMask,
				palmPos,
				out.broadphaseEvaluated,
				out.broadphaseHit,
				out.broadphaseCenter);
		}

		out.resolvedPalm = palmPos;

		// Skip the 3 palmar proximity traces when the +/-5.5u bare-hand broadphase already proved
		// there is no nearby world/prop geometry around the hand.
		if (out.broadphaseEvaluated && !out.broadphaseHit && !out.hadPalmContact)
			return out;

		const Vector palmOutwardNormal = NormalizeSafe(
			Vector(rawWrist[0][1], rawWrist[1][1], rawWrist[2][1]), Vector(0.0f, 0.0f, 1.0f));
		const Vector proxOffsets[3] = {
			Vector(0.0f, 0.0f, 0.0f),
			RotateVec3x4(rawWrist, Vector(-0.80f, 0.0f, 0.0f)),
			RotateVec3x4(rawWrist, Vector( 0.90f, 0.0f, 0.0f))
		};
		constexpr float kProxRadius = 0.16f;
		const float raySpan = effPalmY + 1.85f;
		for (int pi = 0; pi < 3; ++pi)
		{
			const Vector a = palmPos + proxOffsets[pi];
			const Vector b = a + palmOutwardNormal * raySpan;
			CGameTrace trProx;
			RunZeroedBoxTrace(engineTrace, fingerFilter, a, b, kProxRadius, traceMask, trProx);
			if (!trProx.startsolid && trProx.fraction < 1.0f && VecLen3(trProx.plane.normal) > 0.5f)
			{
				const Vector n = NormalizeSafe(trProx.plane.normal, Vector(0.0f, 0.0f, 1.0f));
				const float denom = DotProduct(palmOutwardNormal, n);
				if (denom < -0.20f)
				{
					const float dSurf = ExtractExactTracePlaneDist(trProx, n, kProxRadius);
					const float hitAlongPalm = ClampF((dSurf - DotProduct(a, n)) / denom, 0.0f, raySpan);
					const float surfDist = std::max(0.0f, hitAlongPalm - effPalmY);
					if (surfDist < out.palmarSurfaceDist)
					{
						out.palmarSurfaceDist = surfDist;
					}
				}
			}
		}

		return out;
	}
}
