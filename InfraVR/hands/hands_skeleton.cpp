#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "hands_internal.h"
#include "../core/log.h"
#include "../core/seqlock.h"
#include "../vr/vr_session.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

namespace
{
	using VRHandsInternal::ClampF;

	struct FingerInputTrackState
	{
		vr::VRActionHandle_t actionHandle = vr::k_ulInvalidActionHandle;
		vr::EVRSkeletalTrackingLevel lastTrackLevel = vr::VRSkeletalTracking_Estimated;
		bool hasTrackLevel = false;
		unsigned long long lastTrackLevelQueryMs = 0ULL;
		vr::VRInputValueHandle_t lastActiveOrigin = vr::k_ulInvalidInputValueHandle;
		uint32_t lastDevIdx = vr::k_unTrackedDeviceIndexInvalid;
		std::chrono::steady_clock::time_point lastUpdateTime{};
		bool hasLastUpdateTime = false;
		float minObserved[5] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
		float steadyBaseline[5] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		float winMin[5] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
		float winMax[5] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		float steadySec[5] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		float lowRestSec[5] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		unsigned long long lastLogMs = 0ULL;
		float lastLoggedRaw[5] = { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f };
		float lastLoggedEffLo[5] = { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f };
	};

	std::atomic<uint8_t> s_Axis2GripTriggerCache[vr::k_unMaxTrackedDeviceCount]{}; // 0 = unknown, 1 = false, 2 = true

	void ResetFingerTrackCalibration(FingerInputTrackState& st)
	{
		for (int i = 0; i < 5; ++i)
		{
			st.minObserved[i] = 1.0f;
			st.steadyBaseline[i] = 0.0f;
			st.winMin[i] = 1.0f;
			st.winMax[i] = 0.0f;
			st.steadySec[i] = 0.0f;
			st.lowRestSec[i] = 0.0f;
			st.lastLoggedRaw[i] = -1.0f;
			st.lastLoggedEffLo[i] = -1.0f;
		}
		st.lastLogMs = 0ULL;
	}

	bool IsAxis2GripTrigger(uint32_t devIdx)
	{
		vr::IVRSystem* vrSys = vr::VRSystem();
		if (!vrSys)
			return true; // Unit-test fallback when OpenVR runtime is absent.
		if (devIdx >= vr::k_unMaxTrackedDeviceCount)
			return false;
		const uint8_t cached = s_Axis2GripTriggerCache[devIdx].load(std::memory_order_acquire);
		if (cached != 0u)
			return (cached == 2u);
		vr::ETrackedPropertyError propErr = vr::TrackedProp_Success;
		const int32_t axisType = vrSys->GetInt32TrackedDeviceProperty(devIdx, vr::Prop_Axis2Type_Int32, &propErr);
		const bool isTrigger = (propErr == vr::TrackedProp_Success) && (axisType == vr::k_eControllerAxis_Trigger);
		if (propErr == vr::TrackedProp_Success || propErr == vr::TrackedProp_UnknownProperty)
			s_Axis2GripTriggerCache[devIdx].store(isTrigger ? 2u : 1u, std::memory_order_release);
		return isTrigger;
	}

	struct FingerCurlLimitState
	{
		float maxCurl[5]{ 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
	};

	std::mutex s_FingerInputMutex;
	FingerInputTrackState s_FingerTracks[4]{};
	VRHandsInternal::FallbackDtTracker s_FallbackDtTracker{};
	std::atomic<bool> s_FingerDebugLogEnabled{ false };
	int s_FingerDiagLines = 0;
	bool s_FingerDiagHeaderWritten = false;
	MutexSlot<FingerCurlLimitState> s_CurlLimitSlots[2];

	int AcquireFingerTrackSlot(vr::VRActionHandle_t skelAction)
	{
		for (int i = 0; i < 4; ++i)
		{
			if (s_FingerTracks[i].actionHandle == skelAction)
				return i;
			if (s_FingerTracks[i].actionHandle == vr::k_ulInvalidActionHandle)
			{
				s_FingerTracks[i].actionHandle = skelAction;
				return i;
			}
		}
		return 0;
	}

	void LogFingerDiagIfUseful(
		int slotIdx,
		uint32_t devIdx,
		int trackLvl,
		const char* srcLabel,
		bool triggerPressed,
		bool gripPressed,
		bool hasDev,
		const float rawDev[5],
		bool hasAnim,
		const float rawAnim[5],
		const float effLo[5],
		const float outCurls[5],
		unsigned long long nowMs)
	{
		if (!s_FingerDebugLogEnabled.load(std::memory_order_acquire) || s_FingerDiagLines >= 64)
			return;
		FingerInputTrackState& st = s_FingerTracks[slotIdx];
		const float* activeRaw = hasDev ? rawDev : (hasAnim ? rawAnim : nullptr);
		bool changed = (st.lastLogMs == 0ULL);
		if (!changed)
		{
			if ((nowMs - st.lastLogMs) < 2500ULL)
				return;
			for (int i = 0; i < 5; ++i)
			{
				if ((activeRaw && std::fabs(activeRaw[i] - st.lastLoggedRaw[i]) >= 0.05f) ||
					std::fabs(effLo[i] - st.lastLoggedEffLo[i]) >= 0.02f)
				{
					changed = true;
					break;
				}
			}
		}
		if (!changed)
			return;

		const std::filesystem::path vrDir = VRLog::ResolveGameRelativePathW(L"VR");
		const DWORD vrAttr = GetFileAttributesW(vrDir.c_str());
		if (vrAttr == INVALID_FILE_ATTRIBUTES || (vrAttr & FILE_ATTRIBUTE_DIRECTORY) == 0)
			return;

		const std::filesystem::path logPath = VRLog::ResolveGameRelativePathW(L"VR\\finger_debug.txt");
		std::ofstream out(logPath, s_FingerDiagHeaderWritten ? std::ios::app : std::ios::trunc);
		if (!out.is_open())
			return;

		if (!s_FingerDiagHeaderWritten)
		{
			out << "# slot devIdx trackLvl src trig grip | dev[T I M R P] | anim[T I M R P] | effLo[T I M R P] | out[T I M R P]\n";
			s_FingerDiagHeaderWritten = true;
		}

		char lineBuf[512]{};
		std::snprintf(
			lineBuf,
			sizeof(lineBuf),
			"s%d dev=%u lvl=%d src=%s t=%d g=%d | dev=[%.3f %.3f %.3f %.3f %.3f] | anim=[%.3f %.3f %.3f %.3f %.3f] | lo=[%.3f %.3f %.3f %.3f %.3f] | out=[%.3f %.3f %.3f %.3f %.3f]\n",
			slotIdx,
			devIdx,
			trackLvl,
			srcLabel,
			triggerPressed ? 1 : 0,
			gripPressed ? 1 : 0,
			hasDev ? rawDev[0] : -1.0f, hasDev ? rawDev[1] : -1.0f, hasDev ? rawDev[2] : -1.0f, hasDev ? rawDev[3] : -1.0f, hasDev ? rawDev[4] : -1.0f,
			hasAnim ? rawAnim[0] : -1.0f, hasAnim ? rawAnim[1] : -1.0f, hasAnim ? rawAnim[2] : -1.0f, hasAnim ? rawAnim[3] : -1.0f, hasAnim ? rawAnim[4] : -1.0f,
			effLo[0], effLo[1], effLo[2], effLo[3], effLo[4],
			outCurls[0], outCurls[1], outCurls[2], outCurls[3], outCurls[4]);
		out << lineBuf;

		st.lastLogMs = nowMs;
		for (int i = 0; i < 5; ++i)
		{
			st.lastLoggedRaw[i] = activeRaw ? activeRaw[i] : 0.0f;
			st.lastLoggedEffLo[i] = effLo[i];
		}
		++s_FingerDiagLines;
	}
}

namespace VRHands
{
	void SetFingerDebugLogEnabled(bool enabled)
	{
		s_FingerDebugLogEnabled.store(enabled, std::memory_order_release);
	}

	void ComputePhysicalTriggerAndGripCurls(
		const vr::VRControllerState_t& ctrlState,
		bool triggerPressed,
		bool gripPressed,
		bool allowAxis2Grip,
		float& outTrigVal,
		float& outGripVal,
		float* outTrigAxis = nullptr,
		float* outGripAxis = nullptr)
	{
		const float rawTrig = ctrlState.rAxis[1].x;
		const float trigAxis = std::isfinite(rawTrig) ? ClampF(rawTrig, 0.0f, 1.0f) : 0.0f;
		float trigVal = (trigAxis <= 0.04f) ? 0.0f : ((trigAxis - 0.04f) / 0.96f);
		if (triggerPressed)
			trigVal = std::max(trigVal, 0.90f);

		const float rawGrip = allowAxis2Grip ? ctrlState.rAxis[2].x : 0.0f;
		const float gripAxis = std::isfinite(rawGrip) ? ClampF(rawGrip, 0.0f, 1.0f) : 0.0f;
		float gripVal = (gripAxis <= 0.05f) ? 0.0f : ((gripAxis - 0.05f) / 0.95f);
		if (gripPressed)
			gripVal = std::max(gripVal, 0.90f);

		outTrigVal = trigVal;
		outGripVal = gripVal;
		if (outTrigAxis) *outTrigAxis = trigAxis;
		if (outGripAxis) *outGripAxis = gripAxis;
	}

	void ResetFingerInputState()
	{
		{
			std::lock_guard<std::mutex> lock(s_FingerInputMutex);
			for (auto& st : s_FingerTracks)
				st = FingerInputTrackState{};
			s_FallbackDtTracker.Reset();
			s_FingerDiagLines = 0;
			s_FingerDiagHeaderWritten = false;
		}
		for (auto& slot : s_Axis2GripTriggerCache)
			slot.store(0u, std::memory_order_release);
	}

	void UpdateFingerInput(
		vr::IVRInput* input,
		vr::VRActionHandle_t skelAction,
		bool triggerPressed,
		bool gripPressed,
		bool hasCtrlState,
		const vr::VRControllerState_t& ctrlState,
		float (&curls)[5],
		float (&splays)[4],
		bool* outHasPartialOrFullSkeletal,
		uint32_t fallbackDevIdx,
		bool* outIsFullSkeletal)
	{
		float targetCurls[5] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		float targetSplays[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		bool gotSkeletal = false;

		vr::EVRSkeletalTrackingLevel trackLevel = vr::VRSkeletalTracking_Estimated;
		bool hasDev = false;
		bool hasAnim = false;
		float rawDev[5] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		float rawAnim[5] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		float effLo[5] = { 0.08f, 0.16f, 0.16f, 0.16f, 0.16f };
		uint32_t devIdx = vr::k_unTrackedDeviceIndexInvalid;
		const char* srcLabel = "none";

		const auto steadyNow = std::chrono::steady_clock::now();
		float safeDt = 1.0f / 90.0f;
		if (input && skelAction != vr::k_ulInvalidActionHandle)
		{
			const unsigned long long queryNowMs = GetTickCount64();
			vr::InputSkeletalActionData_t skelData{};
			const bool skelActive =
				(input->GetSkeletalActionData(skelAction, &skelData, sizeof(skelData)) == vr::VRInputError_None) &&
				skelData.bActive;

			bool needTrackLevelQuery = false;
			bool needOriginQuery = false;
			uint32_t cachedLastDevIdx = vr::k_unTrackedDeviceIndexInvalid;
			{
				std::lock_guard<std::mutex> lock(s_FingerInputMutex);
				const int slotIdx = AcquireFingerTrackSlot(skelAction);
				const FingerInputTrackState& st = s_FingerTracks[slotIdx];
				const bool originChanged = skelActive && (skelData.activeOrigin != st.lastActiveOrigin);
				needTrackLevelQuery = !st.hasTrackLevel || originChanged ||
					(queryNowMs >= st.lastTrackLevelQueryMs && (queryNowMs - st.lastTrackLevelQueryMs) >= 2000ULL);
				needOriginQuery = skelActive && (originChanged || st.lastDevIdx >= vr::k_unMaxTrackedDeviceCount);
				if (st.hasTrackLevel)
					trackLevel = st.lastTrackLevel;
				cachedLastDevIdx = st.lastDevIdx;
				if (!needOriginQuery && skelActive)
					devIdx = st.lastDevIdx;
			}

			vr::EVRSkeletalTrackingLevel queriedTrackLevel = vr::VRSkeletalTracking_Estimated;
			vr::EVRInputError lvlErr = vr::VRInputError_NoData;
			if (needTrackLevelQuery)
				lvlErr = input->GetSkeletalTrackingLevel(skelAction, &queriedTrackLevel);

			if (needOriginQuery)
			{
				vr::InputOriginInfo_t originInfo{};
				if (input->GetOriginTrackedDeviceInfo(skelData.activeOrigin, &originInfo, sizeof(originInfo)) == vr::VRInputError_None)
					devIdx = originInfo.trackedDeviceIndex;
			}

			{
				std::lock_guard<std::mutex> lock(s_FingerInputMutex);
				const int slotIdx = AcquireFingerTrackSlot(skelAction);
				FingerInputTrackState& st = s_FingerTracks[slotIdx];
				if (needTrackLevelQuery)
					st.lastTrackLevelQueryMs = queryNowMs;
				if (lvlErr == vr::VRInputError_None)
				{
					if (st.hasTrackLevel && st.lastTrackLevel != queriedTrackLevel)
						ResetFingerTrackCalibration(st);
					st.lastTrackLevel = queriedTrackLevel;
					st.hasTrackLevel = true;
				}
				if (st.hasTrackLevel)
					trackLevel = st.lastTrackLevel;

				if (skelActive)
					st.lastActiveOrigin = skelData.activeOrigin;

				if (devIdx < vr::k_unMaxTrackedDeviceCount)
				{
					if (st.lastDevIdx != vr::k_unTrackedDeviceIndexInvalid && st.lastDevIdx != devIdx)
						ResetFingerTrackCalibration(st);
					st.lastDevIdx = devIdx;
				}
				cachedLastDevIdx = st.lastDevIdx;

				if (st.hasLastUpdateTime)
				{
					const float rawDt = std::chrono::duration<float>(steadyNow - st.lastUpdateTime).count();
					if (std::isfinite(rawDt) && rawDt > 0.0f && rawDt <= 0.25f)
						safeDt = ClampF(rawDt, 0.0005f, 0.05f);
				}
				st.lastUpdateTime = steadyNow;
				st.hasLastUpdateTime = true;
			}

			const uint32_t effectiveDevIdx = (devIdx < vr::k_unMaxTrackedDeviceCount)
				? devIdx
				: ((fallbackDevIdx < vr::k_unMaxTrackedDeviceCount) ? fallbackDevIdx : cachedLastDevIdx);
			const bool allowAxis2 = hasCtrlState ? IsAxis2GripTrigger(effectiveDevIdx) : false;

			if (skelActive)
			{
				vr::VRSkeletalSummaryData_t summaryDev{};
				vr::VRSkeletalSummaryData_t summaryAnim{};
				hasDev = (input->GetSkeletalSummaryData(skelAction, vr::VRSummaryType_FromDevice, &summaryDev) == vr::VRInputError_None);

				auto summaryFinite = [](const vr::VRSkeletalSummaryData_t& s) -> bool
				{
					for (int i = 0; i < 5; ++i)
					{
						if (!std::isfinite(s.flFingerCurl[i]))
							return false;
					}
					return true;
				};

				if (hasDev && !summaryFinite(summaryDev))
					hasDev = false;
				// Only query FromAnimation when FromDevice is unavailable (or finger debug logging is enabled).
				if (!hasDev || s_FingerDebugLogEnabled.load(std::memory_order_relaxed))
				{
					hasAnim = (input->GetSkeletalSummaryData(skelAction, vr::VRSummaryType_FromAnimation, &summaryAnim) == vr::VRInputError_None);
					if (hasAnim && !summaryFinite(summaryAnim))
						hasAnim = false;
				}

				if (hasDev)
				{
					for (int i = 0; i < 5; ++i)
						rawDev[i] = ClampF(summaryDev.flFingerCurl[i], 0.0f, 1.0f);
				}
				if (hasAnim)
				{
					for (int i = 0; i < 5; ++i)
						rawAnim[i] = ClampF(summaryAnim.flFingerCurl[i], 0.0f, 1.0f);
				}

				if (hasDev || hasAnim)
				{
					const vr::VRSkeletalSummaryData_t& activeSummary = hasDev ? summaryDev : summaryAnim;
					srcLabel = hasDev ? "dev" : "anim";
					const unsigned long long nowMs = GetTickCount64();

					std::lock_guard<std::mutex> lock(s_FingerInputMutex);
					const int slotIdx = AcquireFingerTrackSlot(skelAction);
					FingerInputTrackState& st = s_FingerTracks[slotIdx];

					for (int i = 0; i < 5; ++i)
					{
						const float raw = ClampF(activeSummary.flFingerCurl[i], 0.0f, 1.0f);
						const float defaultLo = (i == 0)
							? 0.08f
							: ((trackLevel >= vr::VRSkeletalTracking_Partial) ? 0.16f : 0.06f);
						const float hi = (i == 0)
							? 0.94f
							: ((trackLevel >= vr::VRSkeletalTracking_Partial) ? 0.92f : 0.95f);

						if (trackLevel >= vr::VRSkeletalTracking_Partial && i >= 1)
						{
							if (raw <= defaultLo)
							{
								st.steadySec[i] = 0.0f;
								st.winMin[i] = 1.0f;
								st.winMax[i] = 0.0f;
								st.lowRestSec[i] = std::min(st.lowRestSec[i] + safeDt, 1.0f);
								if (st.lowRestSec[i] >= 0.167f)
								{
									st.minObserved[i] = std::min(st.minObserved[i], raw);
									st.steadyBaseline[i] = 0.0f;
								}
							}
							else
							{
								st.lowRestSec[i] = 0.0f;
								if (st.minObserved[i] <= defaultLo)
								{
									st.steadyBaseline[i] = 0.0f;
									st.steadySec[i] = 0.0f;
								}
								else
								{
									st.minObserved[i] = std::min(st.minObserved[i], raw);
									if (st.steadyBaseline[i] > st.minObserved[i] + 0.02f)
										st.steadyBaseline[i] = ClampF(st.minObserved[i] + 0.02f, defaultLo, 0.38f);

									if (!gripPressed && !triggerPressed && raw <= 0.38f)
									{
										st.winMin[i] = std::min(st.winMin[i], raw);
										st.winMax[i] = std::max(st.winMax[i], raw);
										if ((st.winMax[i] - st.winMin[i]) > 0.045f)
										{
											st.steadySec[i] = safeDt;
											st.winMin[i] = raw;
											st.winMax[i] = raw;
										}
										else
										{
											st.steadySec[i] = std::min(st.steadySec[i] + safeDt, 2.0f);
											if (st.steadySec[i] >= 0.50f)
												st.steadyBaseline[i] = ClampF(st.winMin[i] + 0.02f, defaultLo, 0.38f);
										}
									}
									else
									{
										st.steadySec[i] = 0.0f;
										st.winMin[i] = 1.0f;
										st.winMax[i] = 0.0f;
									}
								}
							}
							effLo[i] = std::max(defaultLo, st.steadyBaseline[i]);
						}
						else
						{
							effLo[i] = defaultLo;
						}

						targetCurls[i] = (raw <= effLo[i])
							? 0.0f
							: ClampF((raw - effLo[i]) / std::max(hi - effLo[i], 0.15f), 0.0f, 1.0f);
					}
					for (int i = 0; i < 4; ++i)
					{
						const float s = activeSummary.flFingerSplay[i];
						targetSplays[i] = std::isfinite(s) ? ClampF(s, -1.0f, 1.0f) : 0.0f;
					}
					if (trackLevel < vr::VRSkeletalTracking_Partial && hasCtrlState)
					{
						float trigVal = 0.0f;
						float gripVal = 0.0f;
						ComputePhysicalTriggerAndGripCurls(ctrlState, triggerPressed, gripPressed, allowAxis2, trigVal, gripVal);
						targetCurls[1] = trigVal;
						targetCurls[2] = gripVal;
						targetCurls[3] = gripVal;
						targetCurls[4] = gripVal;
						srcLabel = hasDev ? "dev+ctrl" : "anim+ctrl";
					}
					gotSkeletal = true;
					LogFingerDiagIfUseful(
						slotIdx, effectiveDevIdx, static_cast<int>(trackLevel), srcLabel,
						triggerPressed, gripPressed,
						hasDev, rawDev, hasAnim, rawAnim, effLo, targetCurls, nowMs);
				}
			}
		}
		else
		{
			std::lock_guard<std::mutex> lock(s_FingerInputMutex);
			safeDt = s_FallbackDtTracker.Step(&curls[0], steadyNow, safeDt);
		}

		if (!gotSkeletal && hasCtrlState)
		{
			const uint32_t effectiveDevIdx = (devIdx < vr::k_unMaxTrackedDeviceCount) ? devIdx : fallbackDevIdx;
			const bool allowAxis2 = IsAxis2GripTrigger(effectiveDevIdx);

			const uint64_t thumbMask =
				vr::ButtonMaskFromId(vr::k_EButton_SteamVR_Touchpad) |
				vr::ButtonMaskFromId(vr::k_EButton_IndexController_JoyStick) |
				vr::ButtonMaskFromId(vr::k_EButton_IndexController_A) |
				vr::ButtonMaskFromId(vr::k_EButton_IndexController_B) |
				vr::ButtonMaskFromId(vr::k_EButton_ApplicationMenu);
			if ((ctrlState.ulButtonPressed & thumbMask) != 0)
				targetCurls[0] = 0.85f;
			else if ((ctrlState.ulButtonTouched & thumbMask) != 0)
				targetCurls[0] = 0.50f;

			float trigVal = 0.0f, gripVal = 0.0f, trigAxis = 0.0f, gripAxis = 0.0f;
			ComputePhysicalTriggerAndGripCurls(
				ctrlState, triggerPressed, gripPressed, allowAxis2, trigVal, gripVal, &trigAxis, &gripAxis);
			targetCurls[1] = trigVal;
			targetCurls[2] = gripVal;
			targetCurls[3] = gripVal;
			targetCurls[4] = gripVal;

			if (input && skelAction != vr::k_ulInvalidActionHandle)
			{
				std::lock_guard<std::mutex> lock(s_FingerInputMutex);
				const int slotIdx = AcquireFingerTrackSlot(skelAction);
				const float ctrlRaw[5] = {
					targetCurls[0], trigAxis, gripAxis, gripAxis, gripAxis
				};
				LogFingerDiagIfUseful(
					slotIdx, effectiveDevIdx, static_cast<int>(trackLevel), "ctrl",
					triggerPressed, gripPressed,
					true, ctrlRaw, false, rawAnim, effLo, targetCurls, GetTickCount64());
			}
		}

		const float smoothAlpha = 1.0f - std::exp(-safeDt * 39.0f);
		for (int i = 0; i < 5; ++i)
		{
			const float cur = std::isfinite(curls[i]) ? ClampF(curls[i], 0.0f, 1.0f) : 0.0f;
			float next = cur + (targetCurls[i] - cur) * smoothAlpha;
			if (!std::isfinite(next) || (next < 0.002f && targetCurls[i] == 0.0f))
				next = 0.0f;
			curls[i] = ClampF(next, 0.0f, 1.0f);
		}
		for (int i = 0; i < 4; ++i)
		{
			const float cur = std::isfinite(splays[i]) ? ClampF(splays[i], -1.0f, 1.0f) : 0.0f;
			const float next = cur + (targetSplays[i] - cur) * smoothAlpha;
			splays[i] = std::isfinite(next) ? ClampF(next, -1.0f, 1.0f) : 0.0f;
		}
		if (outHasPartialOrFullSkeletal)
			*outHasPartialOrFullSkeletal = (gotSkeletal && trackLevel >= vr::VRSkeletalTracking_Partial);
		if (outIsFullSkeletal)
			*outIsFullSkeletal = (gotSkeletal && trackLevel >= vr::VRSkeletalTracking_Full);
	}

	void SetFingerCurlLimits(bool physicalLeftHand, const float maxCurls[5])
	{
		if (!maxCurls)
		{
			ClearFingerCurlLimits(physicalLeftHand);
			return;
		}
		FingerCurlLimitState state{};
		for (int i = 0; i < 5; ++i)
			state.maxCurl[i] = VRMath::ClampFinite(maxCurls[i], 0.0f, 1.0f, 1.0f);
		s_CurlLimitSlots[physicalLeftHand ? 1 : 0].Write(state);
	}

	void ClearFingerCurlLimits(bool physicalLeftHand)
	{
		s_CurlLimitSlots[physicalLeftHand ? 1 : 0].Clear();
	}

	bool GetFingerCurlLimits(bool physicalLeftHand, float outMaxCurls[5])
	{
		FingerCurlLimitState state{};
		if (!s_CurlLimitSlots[physicalLeftHand ? 1 : 0].Read(state))
		{
			if (outMaxCurls)
			{
				for (int i = 0; i < 5; ++i)
					outMaxCurls[i] = 1.0f;
			}
			return false;
		}
		if (outMaxCurls)
		{
			for (int i = 0; i < 5; ++i)
				outMaxCurls[i] = state.maxCurl[i];
		}
		return true;
	}
}
