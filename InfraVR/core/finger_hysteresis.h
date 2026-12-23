#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace VRFingerHysteresis
{
	struct FingerCurlMetrics
	{
		float meanMRP = 0.0f;
		int   count70 = 0;
	};

	inline FingerCurlMetrics ComputeFingerCurlMetrics(const float* curls) noexcept
	{
		FingerCurlMetrics m{};
		if (!curls)
			return m;
		const float m2 = std::isfinite(curls[2]) ? curls[2] : 0.0f;
		const float m3 = std::isfinite(curls[3]) ? curls[3] : 0.0f;
		const float m4 = std::isfinite(curls[4]) ? curls[4] : 0.0f;
		m.meanMRP = (m2 + m3 + m4) * (1.0f / 3.0f);
		m.count70 =
			(m2 >= 0.70f ? 1 : 0) +
			(m3 >= 0.70f ? 1 : 0) +
			(m4 >= 0.70f ? 1 : 0);
		return m;
	}

	struct FingerCurlHysteresisConfig
	{
		float armMaxMeanMRP     = 0.50f;
		float engageMinMeanMRP  = 0.76f;
		float releaseMaxMeanMRP = 0.42f;
		int   engageMinCount70  = 2;
	};

	enum class FingerCurlHysteresisEvent : uint8_t
	{
		None = 0,
		Released,
		Engaged
	};

	inline FingerCurlHysteresisEvent StepFingerCurlHysteresis(
		const FingerCurlMetrics& metrics,
		const FingerCurlHysteresisConfig& cfg,
		bool& ioArmed,
		bool& ioLatched) noexcept
	{
		if (!std::isfinite(metrics.meanMRP))
			return FingerCurlHysteresisEvent::None;

		if (ioLatched)
		{
			if (metrics.meanMRP <= cfg.releaseMaxMeanMRP)
			{
				ioLatched = false;
				ioArmed = (metrics.meanMRP <= cfg.armMaxMeanMRP);
				return FingerCurlHysteresisEvent::Released;
			}
			return FingerCurlHysteresisEvent::None;
		}

		if (metrics.meanMRP <= cfg.armMaxMeanMRP)
		{
			ioArmed = true;
		}
		else if (ioArmed && metrics.meanMRP >= cfg.engageMinMeanMRP && metrics.count70 >= cfg.engageMinCount70)
		{
			ioArmed = false;
			ioLatched = true;
			return FingerCurlHysteresisEvent::Engaged;
		}
		return FingerCurlHysteresisEvent::None;
	}
}
