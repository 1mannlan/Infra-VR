#pragma once

namespace VRConfigBounds
{
	inline constexpr float kSnapTurnAngleMinDeg   = 5.0f;
	inline constexpr float kSnapTurnAngleMaxDeg   = 180.0f;
	inline constexpr float kTurnSpeedMin          = 0.01f;
	inline constexpr float kTurnSpeedMax          = 5.0f;
	inline constexpr float kVRScaleMin            = 5.0f;
	inline constexpr float kVRScaleMax            = 200.0f;
	inline constexpr float kIPDScaleMin           = 0.1f;
	inline constexpr float kIPDScaleMax           = 3.0f;

	inline constexpr float kRenderScaleMin        = 0.5f;
	inline constexpr float kRenderScaleMax        = 2.0f;
	inline constexpr int   kMaxEyeResolutionMin   = 1280;
	inline constexpr int   kMaxEyeResolutionMax   = 4096;
	inline constexpr int   kRenderWindowMin       = 0;
	inline constexpr int   kRenderWindowMax       = 1;
	inline constexpr int   kDesktopWidthMin       = 640;
	inline constexpr int   kDesktopWidthMax       = 3840;
	inline constexpr int   kDesktopHeightMin      = 480;
	inline constexpr int   kDesktopHeightMax      = 2160;

	inline constexpr float kUseTipDistanceMinCm   = 1.0f;
	inline constexpr float kUseTipDistanceMaxCm   = 35.0f;
	inline constexpr float kUseTouchRadiusMinCm   = 2.0f;
	inline constexpr float kUseTouchRadiusMaxCm   = 50.0f;
	inline constexpr float kMenuSeatHeightMinCm   = -50.0f;
	inline constexpr float kMenuSeatHeightMaxCm   = 100.0f;
	inline constexpr float kMenuSeatForwardMinCm  = -100.0f;
	inline constexpr float kMenuSeatForwardMaxCm  = 100.0f;
	inline constexpr float kIntroSeatHeightMinCm  = -50.0f;
	inline constexpr float kIntroSeatHeightMaxCm  = 100.0f;
	inline constexpr float kCarSeatHeightMinCm    = -50.0f;
	inline constexpr float kCarSeatHeightMaxCm    = 100.0f;

	inline constexpr int   kDxvkTextureMemoryMinMB = 32;
	inline constexpr int   kDxvkTextureMemoryMaxMB = 512;

	inline constexpr float kSpatialAudioRoomSendMin = 0.0f;
	inline constexpr float kSpatialAudioRoomSendMax = 1.5f;

	inline constexpr float kPlayerHeightMinCm     = 100.0f;
	inline constexpr float kPlayerHeightMaxCm     = 240.0f;
	inline constexpr float kPlayerInseamMinCm     = 45.0f;
	inline constexpr float kPlayerInseamMaxCm     = 130.0f;
	inline constexpr float kMeasuredEyeValidMinCm = 90.0f;
	inline constexpr float kMeasuredEyeMaxCm      = 230.0f;
	inline constexpr float kBeltHeightOffsetMinCm = 10.0f;
	inline constexpr float kBeltHeightOffsetMaxCm = 130.0f;

	inline constexpr float kCameraFlashStrengthMin = 0.0f;
	inline constexpr float kCameraFlashStrengthMax = 2.0f;

	inline constexpr float kRealCrouchDropMinCm   = 15.0f;
	inline constexpr float kRealCrouchDropMaxCm   = 70.0f;
	inline constexpr float kRealCrouchHystMinCm   = 1.0f;
	inline constexpr float kRealCrouchHystMaxCm   = 15.0f;

	inline constexpr float kSubtitlesDistMin        = 0.5f;
	inline constexpr float kSubtitlesDistMax        = 3.0f;
	inline constexpr float kSubtitlesHeightMin      = -0.8f;
	inline constexpr float kSubtitlesHeightMax      = 0.5f;
	inline constexpr float kSubtitlesWidthMin       = 0.3f;
	inline constexpr float kSubtitlesWidthMax       = 2.0f;
	inline constexpr float kSubtitlesMinDurationMin = 0.0f;
	inline constexpr float kSubtitlesMinDurationMax = 10.0f;

	inline constexpr float kCalibrationPosMin     = -100.0f;
	inline constexpr float kCalibrationPosMax     = 100.0f;
	inline constexpr float kCalibrationAngMin     = -180.0f;
	inline constexpr float kCalibrationAngMax     = 180.0f;
	inline constexpr float kBareHandAngleMinDeg   = -45.0f;
	inline constexpr float kBareHandAngleMaxDeg   = 45.0f;
}
