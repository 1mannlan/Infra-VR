#pragma once

#include "../core/vr_math.h"
#include "../sdk/sdk.h"

#include <algorithm>
#include <cmath>

class ITexture;

namespace VRCameraFlash
{
	inline constexpr float kMaxBlindDistUnits = 85.0f; // ~2.0 m at VRScale = 43.2

	bool  EvaluateShouldFlash(void* cameraThis, bool origShouldFlash);
	void  OnPhotoTaken(void* cameraThis);
	bool  GetProjectedLightOverride(Vector& outPos, Vector& outForward, float& outIntensity);
	void  UpdateFrame(const Vector& eyeOrigin, const QAngle& eyeAngles);
	bool  IsFlashActive();
	float GetScreenWhiteoutOverride();
	void  DrawCameraFlashGlare(const CViewSetup& eyeView, ITexture* eyeTexture);
	void  Reset();

	struct GlareCurveFactors
	{
		float faceFactor = 0.0f;
		float steepFace  = 0.0f;
		float distFactor = 0.0f;
		float lookFactor = 0.0f;
	};

	inline GlareCurveFactors EvaluateGlareCurveFactors(float distUnits, float facingEye, float lookingAt) noexcept
	{
		GlareCurveFactors f{};
		if (!std::isfinite(distUnits) || !std::isfinite(facingEye) || !std::isfinite(lookingAt))
			return f;
		f.faceFactor = VRMath::SmoothStep01((facingEye - 0.35f) / (1.0f - 0.35f));
		f.steepFace  = std::pow(f.faceFactor, 0.7f);
		f.distFactor = (distUnits >= 0.0f && distUnits < kMaxBlindDistUnits)
			? (1.0f - VRMath::SmoothStep01((distUnits - 12.0f) / (kMaxBlindDistUnits - 12.0f)))
			: 0.0f;
		f.lookFactor = (lookingAt > -0.15f)
			? (0.30f + 0.70f * VRMath::SmoothStep01((lookingAt - 0.02f) / 0.85f))
			: 0.0f;
		return f;
	}

	// Photosensitive safety curve helper:
	// Computes retinal blinding exposure [0..1] respecting blindingStrength [0..2],
	// smoothed closeFloor (SmoothStep01 over 24..54u), LOS gate, and >= 600ms strobe cooldown.
	inline float EvaluateSafetyExposure(
		float flashIntensity,
		float distUnits,
		float facingEye,
		float lookingAt,
		float blindingStrength,
		bool  hasLineOfSight,
		bool  cooldownAllowsFullBlind) noexcept
	{
		const float strength = VRMath::ClampF(blindingStrength, 0.0f, 2.0f);
		if (!std::isfinite(flashIntensity) || !std::isfinite(distUnits) ||
		    !std::isfinite(facingEye) || !std::isfinite(lookingAt))
		{
			return 0.0f;
		}
		if (flashIntensity <= 0.001f || strength <= 0.001f || !hasLineOfSight)
			return 0.0f;
		if (distUnits < 0.0f || distUnits > kMaxBlindDistUnits || facingEye <= 0.35f || lookingAt <= -0.15f)
			return 0.0f;

		const GlareCurveFactors cf = EvaluateGlareCurveFactors(distUnits, facingEye, lookingAt);

		// Smooth ramp for close-range floor over 24..54 units.
		const float closeBlend = 1.0f - VRMath::SmoothStep01((distUnits - 24.0f) / (54.0f - 24.0f));
		const float closeFloor = 0.95f * closeBlend * flashIntensity * cf.steepFace * cf.lookFactor * std::min(strength, 1.0f);

		float exposure = VRMath::ClampF(
			std::max(flashIntensity * cf.steepFace * cf.distFactor * cf.lookFactor * strength, closeFloor),
			0.0f,
			1.0f);
		if (!cooldownAllowsFullBlind)
		{
			// Strobe protection: suppress repeated full blinding flashes during 600 ms cooldown.
			return 0.0f;
		}
		return exposure;
	}
}
