#pragma once

#include "hand_mirror_math.h"
#include "vr_config_bounds.h"
#include "../sdk/vector.h"

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

enum class InventoryMode : int
{
	Holster = 0,
	Classic = 1
};

enum class CameraFlashMode : int
{
	Off = 0,
	Auto = 1,
	On = 2
};

enum class MoveRelativeToMode : int
{
	Head = 0,
	Hand = 1
};

enum class SpatialAudioMode : int
{
	SteamAudio = 0,
	Native = 1
};

enum class WaterReflectionMode : uint8_t
{
	Full = 0,
	WorldOnly = 1,
	Cheap = 2
};

// Per-controller hand & tool calibration offsets stored under [controller:<type>] in VR\config.txt.
struct VRControllerCalibration
{
	Vector rightHandPosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle rightHandAngOffset{ 0.0f, 0.0f, 0.0f };
	Vector leftHandPosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle leftHandAngOffset{ 0.0f, 0.0f, 0.0f };
	Vector cameraPosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle cameraAngOffset{ 0.0f, 0.0f, 0.0f };
	Vector flashlightPosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle flashlightAngOffset{ 0.0f, 0.0f, 0.0f };
	Vector flashlightOverhandPosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle flashlightOverhandAngOffset{ 0.0f, 0.0f, 0.0f };
	Vector phonePosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle phoneAngOffset{ 0.0f, 0.0f, 0.0f };

	bool hasRightHandPosCalibration = false;
	bool hasRightHandAngCalibration = false;
	bool hasLeftHandPosCalibration = false;
	bool hasLeftHandAngCalibration = false;
	bool hasCameraPosCalibration = false;
	bool hasCameraAngCalibration = false;
	bool hasFlashlightPosCalibration = false;
	bool hasFlashlightAngCalibration = false;
	bool hasFlashlightOverhandPosCalibration = false;
	bool hasFlashlightOverhandAngCalibration = false;
	bool hasPhonePosCalibration = false;
	bool hasPhoneAngCalibration = false;

	bool HasAnyCalibration() const noexcept
	{
		return hasRightHandPosCalibration || hasRightHandAngCalibration ||
		       hasLeftHandPosCalibration || hasLeftHandAngCalibration ||
		       hasCameraPosCalibration || hasCameraAngCalibration ||
		       hasFlashlightPosCalibration || hasFlashlightAngCalibration ||
		       hasFlashlightOverhandPosCalibration || hasFlashlightOverhandAngCalibration ||
		       hasPhonePosCalibration || hasPhoneAngCalibration;
	}
};

// Single Source of Truth for all VR configuration keys.
struct VRConfig
{
	bool  snapTurning = false;
	float snapTurnAngle = 45.0f;
	float turnSpeed = 0.15f;
	bool  leftHanded = false;
	float vrScale = 43.2f;
	float ipdScale = 1.0f;

	bool     explicitAntiAliasing = false;
	uint32_t antiAliasing = 8u;
	uint32_t effectiveAntiAliasing = 8u;
	float    renderScale = 1.0f;
	int      maxEyeResolution = 4096; // [1280..4096], per-eye max pixel dimension (SteamVR controls target resolution up to this safety ceiling)
	uint32_t renderWindow = 0u;
	bool     mirrorFill = false;      // Aspect-preserving center crop on desktop mirror
	int      desktopWindowWidth = 1280;
	int      desktopWindowHeight = 720;

	float useTipDistanceCm = 9.0f;
	float useTouchRadiusCm = 15.0f;
	bool  touchToOpenDoors = false; // Opt-in open/close doors by touching with open hand (false = Grip to toggle)
	float menuSeatHeightCm = 23.5f;
	float menuSeatForwardCm = 0.0f;
	float introSeatHeightCm = 5.0f;
	float carSeatHeightCm = 15.0f;

	bool     multiThreadedRendering = true;
	WaterReflectionMode waterReflections = WaterReflectionMode::WorldOnly;
	int      waterResolution = 2048; // [Requires restart] 512, 1024, 2048 (-reflectionTextureSize)
	bool     keepActiveInBackground = true;
	bool     vramOffload = true;
	int      dxvkTextureMemoryMB = 100;
	bool     skipIntro = false;
	bool     enableDebugLog = false;
	bool     debugFingerLog = false;

	SpatialAudioMode spatialAudioMode = SpatialAudioMode::SteamAudio;
	bool  spatialAudioOcclusion = true;
	float spatialAudioRoomSend = 1.0f;

	InventoryMode inventoryMode = InventoryMode::Holster;
	float playerHeightCm = 0.0f;
	float playerInseamCm = 0.0f;
	float measuredEyeHeightCm = 0.0f;
	bool  measurePlayerHeightRequested = false;
	bool  beltHeightOffsetAuto = true;
	float beltHeightOffsetCm = 82.0f;
	bool  showBatteryCounts = true;
	bool  showFlashlightBatteryRing = true;

	CameraFlashMode cameraFlashMode = CameraFlashMode::Auto;
	float cameraFlashBlindingStrength = 1.0f;

	// Physical real crouch (default ON; set false if playing seated)
	bool  realCrouch = true;
	float realCrouchDropCm = 35.0f;
	float realCrouchHysteresisCm = 5.0f;

	// Locomotion orientation basis
	MoveRelativeToMode moveRelativeTo = MoveRelativeToMode::Head;

	// VR subtitles placement & timing (always active when captions are enabled in INFRA's Audio menu)
	float subtitlesDistance = 1.25f;
	float subtitlesHeight = -0.24f;
	float subtitlesWidth = 0.95f;
	float subtitlesMinDuration = 3.0f;
	// Optional features (default OFF)
	bool  vrPostProcessing = false;
	float bareHandPitchOffsetDeg = 0.0f;
	float bareHandYawOffsetDeg = 0.0f;

	// Explicit calibration overrides (has* flags preserve explicit (0,0,0) across SaveConfigFile)
	Vector rightHandPosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle rightHandAngOffset{ 0.0f, 0.0f, 0.0f };
	Vector leftHandPosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle leftHandAngOffset{ 0.0f, 0.0f, 0.0f };
	Vector cameraPosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle cameraAngOffset{ 0.0f, 0.0f, 0.0f };
	Vector flashlightPosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle flashlightAngOffset{ 0.0f, 0.0f, 0.0f };
	Vector flashlightOverhandPosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle flashlightOverhandAngOffset{ 0.0f, 0.0f, 0.0f };
	Vector phonePosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle phoneAngOffset{ 0.0f, 0.0f, 0.0f };

	bool hasRightHandPosCalibration = false;
	bool hasRightHandAngCalibration = false;
	bool hasLeftHandPosCalibration = false;
	bool hasLeftHandAngCalibration = false;
	bool hasCameraPosCalibration = false;
	bool hasCameraAngCalibration = false;
	bool hasFlashlightPosCalibration = false;
	bool hasFlashlightAngCalibration = false;
	bool hasFlashlightOverhandPosCalibration = false;
	bool hasFlashlightOverhandAngCalibration = false;
	bool hasPhonePosCalibration = false;
	bool hasPhoneAngCalibration = false;

	// Per-controller saved calibration profiles ([controller:<type>] sections in VR\config.txt).
	std::string activeControllerType = "default";
	std::map<std::string, VRControllerCalibration> controllerCalibrations;
};

namespace VRConfigUtil
{
	std::string Trim(const std::string& s);
	std::string ToLowerAscii(const std::string& s);
	std::string NormalizeControllerType(const std::string& raw);

	void ExtractActiveControllerCalibration(const VRConfig& cfg, VRControllerCalibration& outCal) noexcept;
	void ApplyControllerCalibrationToConfig(const VRControllerCalibration& cal, VRConfig& cfg) noexcept;
	void MergeControllerCalibration(const VRControllerCalibration& incoming, VRControllerCalibration& target) noexcept;
	void CommitActiveControllerCalibration(VRConfig& snapshot, bool upgradedFromDefault) noexcept;

	float ParseLengthToCm(const std::string& raw, float defaultCm, bool allowBareMeters);
	std::string FormatCmCompact(float cm);
	std::string FormatInchesCompact(float cm);

	InventoryMode ParseInventoryMode(const std::string& val);
	const char* InventoryModeToString(InventoryMode mode);

	CameraFlashMode ParseCameraFlashMode(const std::string& val);
	const char* CameraFlashModeToString(CameraFlashMode mode);

	MoveRelativeToMode ParseMoveRelativeToMode(const std::string& val);
	const char* MoveRelativeToModeToString(MoveRelativeToMode mode);

	SpatialAudioMode ParseSpatialAudioMode(const std::string& val);
	const char* SpatialAudioModeToString(SpatialAudioMode mode);

	WaterReflectionMode ParseWaterReflectionMode(const std::string& val);
	const char* WaterReflectionModeToString(WaterReflectionMode mode);

	// Strips UTF-8 BOM if present and parses key=value lines (# starts comments).
	void ParseKeyValueStream(std::istream& in, std::unordered_map<std::string, std::string>& outMap);

	// Parses controller_profiles.txt [section] blocks and fills missing keys in outMap.
	void MergeControllerProfilesStream(
		std::istream& in,
		const std::string& controllerType,
		std::unordered_map<std::string, std::string>& inOutMap);

	// Returns true when controller_profiles.txt defines a dedicated non-default section for controllerType.
	bool HasControllerProfileSection(
		std::istream& in,
		const std::string& controllerType);

	// Parses key/value map into cfg with NaN/Inf rejection and strict range clamping.
	void ApplyConfigMap(const std::unordered_map<std::string, std::string>& kv, VRConfig& cfg);

	// Convenience helper for unit tests: parses stream directly into VRConfig.
	void ParseConfigStream(std::istream& in, VRConfig& cfg);

	// Loads config.txt + controller_profiles.txt + optional video.txt MSAA floor from game root.
	VRConfig LoadFromGameDirectory(
		const std::string& controllerType = "default",
		const std::filesystem::path& gameRootOverride = {});

	// Atomic file replacement via temp file + MoveFileExW.
	bool SaveConfigToFile(const std::filesystem::path& configPath, const VRConfig& cfg);

	// Enforces windowed VR video.txt settings atomically (backing up video.txt once to video.txt.vr_bak).
	bool EnsureVRWindowedVideoConfig(const VRConfig& cfg, const std::filesystem::path& gameRootOverride = {});

	// Thread-safe shared configuration snapshot (used by d3d9_proxy before VR init and across threads).
	VRConfig GetEarlyOrGlobalConfig();
	void SetGlobalConfigSnapshot(const VRConfig& cfg);

	// Canonical list of all supported VR/config.txt keys (used for sync validation tests).
	const std::vector<const char*>& GetKnownConfigKeys();
}
