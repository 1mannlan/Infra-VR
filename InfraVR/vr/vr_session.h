#pragma once

#include "../core/calibration_logic.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../core/seqlock.h"
#include "../core/vr_math.h"
#include "../render/controller_ghost_renderer.h"
#include "../render/d3d9_proxy.h"
#include "../render/startup_splash.h"
#include "../sdk/sdk.h"
#include "../sdk/vector.h"
#include "openvr.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

class Game;
class ITexture;
struct IDirect3DDevice9;
struct IDirect3DSurface9;
struct IDirect3DTexture9;


struct TrackedDevicePoseData
{
	Vector TrackedDevicePos{};
	Vector TrackedDeviceVel{};
	QAngle TrackedDeviceAng{};
	QAngle TrackedDeviceAngVel{};
	Vector TrackedDeviceFwd{ 1.0f, 0.0f, 0.0f };
	Vector TrackedDeviceRight{ 0.0f, -1.0f, 0.0f };
	Vector TrackedDeviceUp{ 0.0f, 0.0f, 1.0f };
	bool   HasValidBasis = false;
};

class VR
{
public:
	using CameraFlashMode = ::CameraFlashMode;
	using InventoryMode = ::InventoryMode;
	using MoveRelativeToMode = ::MoveRelativeToMode;

	Game*             m_Game = nullptr;
	vr::IVRSystem*    m_System = nullptr;
	vr::IVRInput*     m_Input = nullptr;
	vr::IVROverlay*   m_Overlay = nullptr;

	vr::VROverlayHandle_t m_MainMenuHandle = vr::k_ulOverlayHandleInvalid;
	vr::VROverlayHandle_t m_SubtitlesOverlayHandle = vr::k_ulOverlayHandleInvalid;
	vr::VROverlayHandle_t m_CalibrationOverlayHandle = vr::k_ulOverlayHandleInvalid;



	uint32_t m_RenderWidth = 0;
	uint32_t m_RenderHeight = 0;
	uint32_t m_AntiAliasing = 8;
	uint32_t m_RenderWindow = 0;
	std::atomic<float>    m_RenderScale{ 1.0f };
	std::atomic<uint32_t> m_MaxEyeResolution{ 4096u };
	float    m_Aspect = 1.0f;
	float    m_ViewModelAspect = 0.0f;
	float    m_Fov = 90.0f;
	float    m_TanHalfFovX = 1.0f;
	float    m_TanHalfFovY = 1.0f;

	vr::VRTextureBounds_t   m_TextureBounds[2]{};
	vr::TrackedDevicePose_t m_Poses[vr::k_unMaxTrackedDeviceCount]{};

	struct VRFrameData
	{
		vr::HmdMatrix34_t hmdPose{};
		bool hmdPoseValid = false;
		vr::HmdMatrix34_t leftCtrlPose{};
		bool leftCtrlValid = false;
		vr::HmdMatrix34_t rightCtrlPose{};
		bool rightCtrlValid = false;
		float eyeIpd = 0.064f;
		float eyeIpdScale = 1.0f;
		float eyeZ = 0.0f;
		bool showCalibrationControllers = false;
	};

	std::atomic<unsigned long> m_MainThreadId{ 0 };
	std::atomic<unsigned long> m_RenderThreadId{ 0 };

	bool IsQueuedRendering() const noexcept
	{
		const unsigned long r = m_RenderThreadId.load(std::memory_order_acquire);
		const unsigned long m = m_MainThreadId.load(std::memory_order_acquire);
		return r != 0 && m != 0 && r != m;
	}

	std::mutex               m_FrameMutex;
	std::deque<VRFrameData>  m_PendingFrames;
	VRFrameData              m_CurrentFrame{};
	VRFrameData              m_LastSubmittedFrame{};
	vr::TrackedDevicePose_t  m_RenderPoses[vr::k_unMaxTrackedDeviceCount]{};
	std::mutex               m_RenderPosesMutex;

	struct VRRenderSnapshot
	{
		bool     conVisible = false;
		bool     subMenuVisible = false;
		bool     computer2DOverlay = false;
		bool     inActiveGameplay = false;
		int      windowW = 1920;
		int      windowH = 1080;
		uint32_t renderWindow = 0;
		bool     mirrorFill = false;
		int      desktopWindowW = 1280;
		int      desktopWindowH = 720;
		float    subtitlesDistance = 1.25f;
		float    subtitlesHeight = -0.24f;
		float    subtitlesWidth = 0.95f;
		bool     vrPostProcessing = false;
	};

	mutable std::mutex m_RenderSnapshotMutex;
	VRRenderSnapshot   m_RenderSnapshot{};
	VRRenderSnapshot ReadRenderSnapshot() const
	{
		std::lock_guard<std::mutex> lock(m_RenderSnapshotMutex);
		return m_RenderSnapshot;
	}
	void PublishRenderSnapshot(const VRRenderSnapshot& snap)
	{
		std::lock_guard<std::mutex> lock(m_RenderSnapshotMutex);
		m_RenderSnapshot = snap;
	}

	bool                            m_CachedSnapConVisible = false;
	bool                            m_CachedSnapSubMenuVisible = false;
	bool                            m_CachedSnapInActiveGameplay = false;
	int                             m_CachedSnapWindowW = 1920;
	int                             m_CachedSnapWindowH = 1080;
	std::atomic<unsigned long long> m_LastRenderViewTickMs{ 0 };
	std::atomic<unsigned long long> m_LastMainUpdateTickMs{ 0 };
	std::atomic<bool>               m_InRenderView{ false };
	std::atomic<bool>               m_RequestMenuOverlayReposition{ false };
	bool                            m_MultiThreadedRendering = true;
	WaterReflectionMode             m_WaterReflections = WaterReflectionMode::WorldOnly;
	Vector                          m_StereoCenterViewOrigin{ 0.0f, 0.0f, 0.0f };

	void MainThreadUpdate();
	void RenderThreadPresent(bool eyesRendered = true);
	void PushRenderedFrame();
	bool PeekNextRenderedFrame(VRFrameData& outFrame);
	bool HasPendingFrame();
	void ClearPendingFrames();
	void UpdatePredictedPoses();
	void UpdateActionsAndControllers();

	Vector m_EyeToHeadTransformPosLeft{ 0, 0, 0 };
	Vector m_EyeToHeadTransformPosRight{ 0, 0, 0 };

	Vector m_HmdForward{ 1, 0, 0 };
	Vector m_HmdRight{ 0, 1, 0 };
	Vector m_HmdUp{ 0, 0, 1 };

	Vector m_LeftControllerForward{ 1, 0, 0 };
	Vector m_LeftControllerRight{ 0, 1, 0 };
	Vector m_LeftControllerUp{ 0, 0, 1 };

	Vector m_RightControllerForward{ 1, 0, 0 };
	Vector m_RightControllerRight{ 0, 1, 0 };
	Vector m_RightControllerUp{ 0, 0, 1 };

	QAngle m_HmdAngAbs{};

	Vector m_HmdPosRelative{ 0, 0, 0 };

	Vector m_Center{ 0, 0, 0 };
	Vector m_SetupOrigin{ 0, 0, 0 };

	bool   m_RoomscaleActive = true;
	bool   m_RoomscaleSyncAllowed = false;
	bool   m_RoomscaleCmdActive = false;
	Vector m_RoomscaleStickVelXY{ 0.0f, 0.0f, 0.0f };
	Vector m_RoomscalePullVelXY{ 0.0f, 0.0f, 0.0f };

	Vector m_LeftControllerPosRel{ 0, 0, 0 };
	QAngle m_LeftControllerAngAbs{};
	Vector m_RightControllerPosRel{ 0, 0, 0 };
	QAngle m_RightControllerAngAbs{};

	Vector m_RightHandPosOffset{ -10.0f, 0.0f, -10.0f };
	QAngle m_RightHandAngOffset{ 45.0f, 0.0f, 0.0f };
	Vector m_LeftHandPosOffset{ 0.0f, 0.0f, -20.0f };
	QAngle m_LeftHandAngOffset{ -45.0f, 0.0f, 0.0f };
	Vector m_CameraPosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle m_CameraAngOffset{ 0.0f, 0.0f, 0.0f };
	Vector m_FlashlightPosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle m_FlashlightAngOffset{ 0.0f, 0.0f, 0.0f };
	Vector m_FlashlightOverhandPosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle m_FlashlightOverhandAngOffset{ 0.0f, 0.0f, 0.0f };
	Vector m_PhonePosOffset{ 0.0f, 0.0f, 0.0f };
	QAngle m_PhoneAngOffset{ 0.0f, 0.0f, 0.0f };

	bool   m_HasRightHandPosCalibration = false;
	bool   m_HasRightHandAngCalibration = false;
	bool   m_HasLeftHandPosCalibration = false;
	bool   m_HasLeftHandAngCalibration = false;
	bool   m_HasCameraPosCalibration = false;
	bool   m_HasCameraAngCalibration = false;
	bool   m_HasFlashlightPosCalibration = false;
	bool   m_HasFlashlightAngCalibration = false;
	bool   m_HasFlashlightOverhandPosCalibration = false;
	bool   m_HasFlashlightOverhandAngCalibration = false;
	bool   m_HasPhonePosCalibration = false;
	bool   m_HasPhoneAngCalibration = false;

	bool   IsHolsterMode() const noexcept { return m_InventoryMode == InventoryMode::Holster; }
	bool   IsClassicMode() const noexcept { return m_InventoryMode == InventoryMode::Classic; }
	float  m_UseTipDistanceCm = 9.0f;
	float  m_UseTouchRadiusCm = 15.0f;
	bool   m_TouchToOpenDoors = false;

	Vector m_LeftPointerPosRel{ 0.0f, 0.0f, 0.0f };
	Vector m_RightPointerPosRel{ 0.0f, 0.0f, 0.0f };
	Vector m_LeftPointerFwd{ 1.0f, 0.0f, 0.0f };
	Vector m_LeftPointerRight{ 0.0f, 1.0f, 0.0f };
	Vector m_LeftPointerUp{ 0.0f, 0.0f, 1.0f };
	Vector m_RightPointerFwd{ 1.0f, 0.0f, 0.0f };
	Vector m_RightPointerRight{ 0.0f, 1.0f, 0.0f };
	Vector m_RightPointerUp{ 0.0f, 0.0f, 1.0f };

	Vector GetLeftPointerAbsPos();
	Vector GetRightPointerAbsPos();

	float  m_BareHandPitchOffsetDeg = 0.0f;
	float  m_BareHandYawOffsetDeg = 0.0f;

	float  m_MenuSeatHeightCm = 23.5f;
	float  m_MenuSeatForwardCm = 0.0f;
	float  m_IntroSeatHeightCm = 5.0f;
	float  m_CarSeatHeightCm = 15.0f;

	uint32_t m_AntiAliasingConfig = 8;
	uint32_t m_AntiAliasingLocked = 0;
	bool     m_HasLockedAntiAliasing = false;

	bool   m_IsCalibrating = false;
	bool   m_CalibrationDirty = false;
	bool   m_CalibratingRight = false;
	bool   m_CalibratingLeft = false;
	bool   m_HoldingCalChordLeft = false;
	bool   m_HoldingCalChordRight = false;
	bool   m_CalRightPoseLocked = false;
	bool   m_CalLeftPoseLocked = false;

	enum class HandCalibrationTarget : uint8_t
	{
		BareHand = 0,
		Camera = 1,
		Flashlight = 2,
		Phone = 3,
		FlashlightOverhand = 4
	};

	// Hand Alignment & Mirror Overlay state
	struct HandUndoSnapshot
	{
		bool   valid = false;
		Vector rightPos{}; QAngle rightAng{};
		Vector leftPos{};  QAngle leftAng{};
		bool hasRightPos = false, hasRightAng = false;
		bool hasLeftPos = false,  hasLeftAng = false;
	};
	bool   m_CalStudioPinned = false;
	bool   m_CalStudioHasTransform = false;
	bool   m_CalStudioTransformNeedsValidHmd = false;
	bool   m_CalStudioClosedThisFrame = false;
	bool   m_CalStudioHasRayBeam = false;
	bool   m_CalStudioHasRayHit = false;
	bool   m_CalStudioActiveHandLeft = false;
	float  m_CalStudioCursorU = 0.5f;
	float  m_CalStudioCursorV = 0.5f;
	Vector m_CalStudioRayStartRel{ 0.0f, 0.0f, 0.0f };
	Vector m_CalStudioRayHitRel{ 0.0f, 0.0f, 0.0f };
	VRHandMirror::StudioAction m_CalStudioHovered = VRHandMirror::StudioAction::None;
	std::string m_CalStudioStatusMsg{};
	std::chrono::steady_clock::time_point m_CalStudioStatusUntil{};
	vr::HmdMatrix34_t m_CalStudioTransform{};
	HandUndoSnapshot m_CalStudioUndo{};
	float  m_CalStudioPauseHoldMs = 0.0f;
	bool   m_CalStudioPauseChordHandled = false;
	bool   m_CalStudioPrevPinBtnDown = false;
	bool   m_CalStudioPrevClickR = false;
	bool   m_CalStudioPrevClickL = false;
	bool   m_CalStudioAnalogTrigR = false;
	bool   m_CalStudioAnalogTrigL = false;
	bool   m_CalStudioPrevCloseDown = false;
	bool   m_CalStudioPrevF9Down = false;
	bool   m_CalStudioForceRedraw = true;
	bool   m_CalStudioShowControllers = true;
	bool   IsCalibrationUiActive() const noexcept { return m_IsCalibrating || m_CalStudioPinned; }
	HandCalibrationTarget m_CalRightTarget = HandCalibrationTarget::BareHand;
	HandCalibrationTarget m_CalLeftTarget  = HandCalibrationTarget::BareHand;
	VRCalibration::CalibrationInputState m_CalibrationInput{};
	VRCalibration::BeltAnchorRefState    m_BeltAnchorRef{};
	Vector m_CalRightLockedPosRel{ 0.0f, 0.0f, 0.0f };
	Vector m_CalRightLockedFwd{ 1.0f, 0.0f, 0.0f };
	Vector m_CalRightLockedRight{ 0.0f, 1.0f, 0.0f };
	Vector m_CalRightLockedUp{ 0.0f, 0.0f, 1.0f };
	Vector m_CalLeftLockedPosRel{ 0.0f, 0.0f, 0.0f };
	Vector m_CalLeftLockedFwd{ 1.0f, 0.0f, 0.0f };
	Vector m_CalLeftLockedRight{ 0.0f, 1.0f, 0.0f };
	Vector m_CalLeftLockedUp{ 0.0f, 0.0f, 1.0f };

	float  m_StickChordHoldMs = 0.0f;
	bool   m_StickChordHandled = false;
	bool   m_SprintActive = false;
	bool   m_StickJumpActive = false;
	bool   m_StickCrouchActive = false;

	// F3: Physical real crouch
	bool                     m_RealCrouch = true;
	float                    m_RealCrouchDropCm = 35.0f;
	float                    m_RealCrouchHysteresisCm = 5.0f;
	VRMath::RealCrouchState  m_RealCrouchState{};
	bool IsRealCrouchActive() const noexcept { return m_RealCrouchState.isCrouched; }
	bool IsAnyCrouchActive() const noexcept { return m_StickCrouchActive || m_RealCrouchState.isCrouched; }
	void ResetRealCrouchBaseline();

	// F4: Locomotion orientation basis
	MoveRelativeToMode m_MoveRelativeTo = MoveRelativeToMode::Head;

	bool   m_FlashlightEquipped = false;
	bool   m_FlashlightBeamOn = false;
	bool   m_RightHandEmpty = true;
	bool   m_PhoneEquipped = false;
	float  m_CameraZoomTarget = 1.0f;
	float  m_CameraZoomFactor = 1.0f;
	bool   m_UseWithLeftHand = false;
	bool   m_InPickupUpdate = false;
	bool   m_PendingCameraReload = false;
	bool   m_PendingFlashlightReload = false;
	bool   m_AllowFlashlightReload = false;
	int    m_CameraReloadTicks = 0;
	bool   m_PendingInstantCameraReload = false;
	bool   m_PendingInstantFlashlightReload = false;
	bool   m_HasSuperFlashlight = false;
	bool   m_PendingFlashlightBoost = false;
	bool   m_FlashlightTriggerHeld = false;
	bool   m_FlashlightTriggerTurnedOnBeam = false;
	bool   m_FlashlightBoostTriggered = false;
	float  m_FlashlightTriggerHoldMs = 0.0f;
	bool   m_SuppressFlashlightTriggerUntilRelease = false;
	bool   m_FlashlightOverhandGrip = false;
	float  m_LeftHandSpeedMps = 0.0f;
	float  m_RightHandSpeedMps = 0.0f;
	bool   m_IsHoldingObject = false;
	bool   m_HoldingWithLeftHand = false;
	std::chrono::steady_clock::time_point m_LastGrabUpdateTime{};

	float  m_Ipd = 0.0f;
	float  m_EyeZ = 0.0f;

	enum TextureID
	{
		Texture_None = -1,
		Texture_LeftEye,
		Texture_RightEye,
		Texture_Blank,
		Texture_Subtitles
	};

	ITexture*          m_LeftEyeTexture = nullptr;
	ITexture*          m_RightEyeTexture = nullptr;
	ITexture*          m_BlankTexture = nullptr;
	ITexture*          m_SubtitlesTexture = nullptr;

	IDirect3DSurface9* m_D9LeftEyeSurface = nullptr;
	IDirect3DSurface9* m_D9RightEyeSurface = nullptr;
	IDirect3DSurface9* m_D9BlankSurface = nullptr;
	IDirect3DTexture9* m_D9SubtitlesRawTexture = nullptr;

	SharedTextureHolder m_VKLeftEye{};
	SharedTextureHolder m_VKRightEye{};
	SharedTextureHolder m_VKBlankTexture{};

	std::atomic<bool> m_IsVREnabled{ false };
	std::atomic<bool> m_IsInitialized{ false };
	std::atomic<bool> m_RenderedNewFrame{ false };
	std::atomic<bool> m_CreatedVRTextures{ false };
	std::atomic<int>  m_CreatingTextureID{ Texture_None };
	int               m_ActiveEyePass = 0;

	bool m_PressedTurn = false;


	vr::VRActionSetHandle_t m_ActionSet = vr::k_ulInvalidActionSetHandle;
	vr::VRActionSetHandle_t m_MenuActionSet = vr::k_ulInvalidActionSetHandle;
	vr::VRActionSetHandle_t m_BaseActionSet = vr::k_ulInvalidActionSetHandle;
	vr::VRActiveActionSet_t m_ActiveActionSets[3]{};

	// /actions/main
	vr::VRActionHandle_t m_ActionWalk = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionTurn = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionLeftTrigger = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionRightTrigger = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionLeftGrip = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionRightGrip = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionEquipCamera = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionEquipFlashlight = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionCameraZoom = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionPause = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionLeftStickClick = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionRightStickClick = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionLeftTrackpad = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionRightTrackpad = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionReloadFlashlight = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionReloadCamera = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionFlipFlashlightGrip = vr::k_ulInvalidActionHandle;

	// /actions/menu (layered at higher nPriority when UI / pause / phone menu is active)
	vr::VRActionHandle_t m_MenuSetSelect = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_MenuSetConfirm = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_MenuSetBack = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_MenuSetPause = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_MenuSetNavigate = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_MenuSetNavigateAlt = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_MenuSetUp = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_MenuSetDown = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_MenuSetLeft = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_MenuSetRight = vr::k_ulInvalidActionHandle;

	// /actions/base
	vr::VRActionHandle_t m_ActionSkeletonLeft = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionSkeletonRight = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionVibrationLeft = vr::k_ulInvalidActionHandle;
	vr::VRActionHandle_t m_ActionVibrationRight = vr::k_ulInvalidActionHandle;
	std::atomic<uint64_t> m_ActionFrameGen{ 1ULL };

	float m_LeftFingerCurl[5]  = { 0.35f, 0.35f, 0.35f, 0.35f, 0.35f };
	float m_RightFingerCurl[5] = { 0.35f, 0.35f, 0.35f, 0.35f, 0.35f };
	float m_LeftFingerSplay[4]  = { 0.0f, 0.0f, 0.0f, 0.0f };
	float m_RightFingerSplay[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

	TrackedDevicePoseData m_HmdPose{};
	TrackedDevicePoseData m_LeftControllerPose{};
	TrackedDevicePoseData m_RightControllerPose{};

	vr::TrackedDeviceIndex_t m_LeftControllerIndex = vr::k_unTrackedDeviceIndexInvalid;
	vr::TrackedDeviceIndex_t m_RightControllerIndex = vr::k_unTrackedDeviceIndexInvalid;
	vr::VRControllerState_t  m_LeftControllerState{};
	vr::VRControllerState_t  m_RightControllerState{};
	bool m_HasLeftControllerState = false;
	bool m_HasRightControllerState = false;

	QAngle m_RotationOffset{ 0, 0, 0 };
	bool   m_OverrideEyeAngles = false;
	bool   m_OverrideClientEyeAngles = false;
	bool   m_OverrideFlashlightEyeAngles = false;
	bool   m_HasCenteredHMD = false;
	bool   m_In3DViewControlMenu = false;
	Vector m_MenuViewOrigin{ 35.0f, 98.0f, 40.0f };
	QAngle m_MenuViewAngles{ 13.0f, 270.0f, 0.0f };
	float  m_MenuViewFov = 42.0f;
	bool   m_InGameViewEntity = false;
	Vector m_ComputerViewOrigin{ 0.0f, 0.0f, 0.0f };
	QAngle m_ComputerViewAngles{ 0.0f, 0.0f, 0.0f };
	float  m_ComputerViewFov = 75.0f;
	Vector m_MenuAnchorOrigin{ 35.0f, 98.0f, 40.0f };
	float  m_MenuAnchorYaw = 270.0f;

	int  m_MenuCursorX = 960;
	int  m_MenuCursorY = 540;
	bool m_MenuCursorInitialized = false;
	bool m_WasInMenuInput = false;
	bool m_WasMenuSelectDown = false;
	bool m_SentOsMenuMouseDown = false;
	bool m_SuppressMenuSelectUntilRelease = false;
	bool m_SuppressMenuConfirmUntilRelease = false;
	bool m_SuppressMenuBackUntilRelease = false;
	bool m_SuppressCameraUntilRelease = false;
	bool m_SuppressFlashlightUntilRelease = false;
	bool m_SuppressAltFireUntilRelease = false;
	bool m_SuppressPauseUntilRelease = false;
	bool m_SuppressPrimaryAttackUntilRelease = false;
	bool m_SuppressViveRightMenuUntilRelease = false;
	bool m_WasStickDown = false;
	bool m_WasSprinting = false;
	bool m_WasPrimaryAttack = false;
	bool m_WasAltFireRaw = false;
	bool m_WasAltFireCmd = false;
	bool m_WasJump = false;
	bool m_WasCrouch = false;
	bool m_WasUse = false;
	float m_CameraBtnHoldMs = 0.0f;
	bool  m_CameraReloadTriggered = false;
	float m_FlashlightBtnHoldMs = 0.0f;
	bool  m_FlashlightReloadTriggered = false;
	bool  m_PauseOpenRequested = false;
	std::chrono::steady_clock::time_point m_PauseOpenedAt{};
	void* m_ActiveVGuiScreen = nullptr;
	bool  m_PendingVGuiMousePress = false;
	bool  m_PendingVGuiMouseRelease = false;
	bool  m_ForceCenterCursor = false;
	std::chrono::steady_clock::time_point m_PrevFrameTime = std::chrono::steady_clock::now();

	float m_TurnSpeed = 0.15f;
	bool  m_SnapTurning = false;
	float m_SnapTurnAngle = 45.0f;
	bool  m_LeftHanded = false;
	float m_VRScale = 43.2f;
	float m_IpdScale = 1.0f;

	mutable std::mutex m_ConfigMutex;
	VRConfig           m_ActiveConfig{};
	std::filesystem::file_time_type m_LastConfigMtime{};
	std::string        m_LoadedControllerType{ "default" };
	unsigned long long m_LastConfigPollMs = 0ULL;

	InfraRender::StartupSplashController m_SplashController;
	InfraRender::ControllerGhostRenderer m_ControllerGhostRenderer;
	bool m_SkipIntro = false;
	bool IsStartupSplashActive() const noexcept { return m_SplashController.IsActive(); }
	void InitStartupSplash();
	void RenderStartupSplashDirect(IDirect3DDevice9* dev);
	void ReleaseStartupSplashGpuResources();
	void RenderCalibrationControllersDirect(IDirect3DDevice9* dev, const VRFrameData& frame);
	void ReleaseCalibrationControllerGpuResources();
	void DestroyStartupSplash();
	bool PeekPendingFramePose(vr::HmdMatrix34_t& outPose);

	VR() = default;
	explicit VR(Game* game);
	~VR();

	bool SetActionManifest(const char* fileName);
	void InstallApplicationManifest(const char* fileName);
	bool Is2DSubMenuVisible() const;
	void InstallBackgroundFocus();
	bool UninstallBackgroundFocus();
	bool DrainBackgroundFocusHook();
	void ShutdownDestructiveResources();
	bool IsGameForeground() const;
	void* GetGameHwndRaw() const;

	InventoryMode m_InventoryMode = InventoryMode::Holster;
	float m_BeltHeightOffsetCm = 82.0f;
	bool  m_BeltHeightOffsetAuto = true;
	float m_PlayerHeightCm = 0.0f;
	float m_PlayerInseamCm = 0.0f;
	float m_MeasuredEyeHeightCm = 0.0f;
	std::atomic<float> m_EffectiveBeltHeightOffsetCm{ 82.0f };
	std::atomic<bool>  m_MeasureHeightRequested{ false };
	bool  m_ShowBatteryCounts = true;
	bool  m_ShowFlashlightBatteryRing = true;
	float m_CameraFlashBlindingStrength = 1.0f;
	CameraFlashMode m_CameraFlashMode = CameraFlashMode::Auto;

	bool  m_KeepActiveInBackground = true;
	bool  m_DebugFingerLog = false;
	SpatialAudioMode m_SpatialAudioMode = SpatialAudioMode::SteamAudio;
	bool  m_SpatialAudioOcclusion = true;
	float m_SpatialAudioRoomSend = 1.0f;
	std::atomic<int>  m_SkeletalTrackingStateLeft{ -1 };
	std::atomic<int>  m_SkeletalTrackingStateRight{ -1 };
	std::atomic<bool> m_FullFingerTrackingLeft{ false };
	std::atomic<bool> m_FullFingerTrackingRight{ false };
	std::atomic<bool> m_TriggerButtonUseActive{ false };
	bool              m_InGameComputerActive = false;
	int               m_PendingComputerExitUseTicks = 0;
	bool              m_ComputerHasQuad = false;
	bool              m_ComputerLaserActive = false;
	bool              m_ComputerLaserLeftHand = false;
	float             m_ComputerCursorU = 0.5f;
	float             m_ComputerCursorV = 0.5f;
	unsigned long long m_ComputerStickUntilMs = 0ULL;
	Vector            m_ComputerLaserStart{ 0.0f, 0.0f, 0.0f };
	Vector            m_ComputerCursorWorldPos{ 0.0f, 0.0f, 0.0f };
	int   m_DesktopWindowWidth = 1280;
	int   m_DesktopWindowHeight = 720;
	bool  m_MirrorFill = false;
	float m_SubtitlesDistance = 1.25f;
	float m_SubtitlesHeight = -0.24f;
	float m_SubtitlesWidth = 0.95f;
	float m_SubtitlesMinDuration = 3.0f;
	bool  m_VRPostProcessing = false;

	static inline bool IsFiniteHmdMatrix34(const vr::HmdMatrix34_t& m) noexcept
	{
		for (int r = 0; r < 3; ++r)
		{
			for (int c = 0; c < 4; ++c)
			{
				if (!std::isfinite(m.m[r][c]))
					return false;
			}
		}
		return true;
	}

	// Builds an upright OpenVR overlay transform at worldPos facing opposite to forwardDir (toward user).
	static inline vr::HmdMatrix34_t BuildOverlayBillboardTransform(
		const Vector& worldPos,
		const Vector& forwardDir) noexcept
	{
		Vector zAxis(-forwardDir.x, -forwardDir.y, -forwardDir.z);
		if (!VRMath::IsFiniteVec(zAxis) || VectorLength(zAxis) < 0.001f)
			zAxis = Vector(0.0f, 0.0f, 1.0f);
		else
			VectorNormalize(zAxis);

		Vector xAxis{};
		CrossProduct(Vector(0.0f, 1.0f, 0.0f), zAxis, xAxis);
		if (!VRMath::IsFiniteVec(xAxis) || VectorLength(xAxis) < 0.001f)
			xAxis = Vector(1.0f, 0.0f, 0.0f);
		else
			VectorNormalize(xAxis);

		Vector yAxis{};
		CrossProduct(zAxis, xAxis, yAxis);
		VectorNormalize(yAxis);

		vr::HmdMatrix34_t out{};
		out.m[0][0] = xAxis.x; out.m[0][1] = yAxis.x; out.m[0][2] = zAxis.x; out.m[0][3] = worldPos.x;
		out.m[1][0] = xAxis.y; out.m[1][1] = yAxis.y; out.m[1][2] = zAxis.y; out.m[1][3] = worldPos.y;
		out.m[2][0] = xAxis.z; out.m[2][1] = yAxis.z; out.m[2][2] = zAxis.z; out.m[2][3] = worldPos.z;
		return out;
	}

	static inline bool ComputeProjectionBounds(
		float l_left, float l_right, float l_top, float l_bottom,
		float r_left, float r_right, float r_top, float r_bottom,
		vr::VRTextureBounds_t outBounds[2],
		float& outTanHalfFovX,
		float& outTanHalfFovY) noexcept
	{
		const bool rawProjFinite =
			std::isfinite(l_left) && std::isfinite(l_right) && std::isfinite(l_top) && std::isfinite(l_bottom) &&
			std::isfinite(r_left) && std::isfinite(r_right) && std::isfinite(r_top) && std::isfinite(r_bottom);
		const bool rawProjOrdered = rawProjFinite &&
			(l_left < l_right) && (r_left < r_right) &&
			(l_top < l_bottom) && (r_top < r_bottom);
		float tanHalfFovX = 0.0f;
		float tanHalfFovY = 0.0f;
		if (rawProjOrdered)
		{
			tanHalfFovX = (std::max)((std::max)(-l_left, l_right), (std::max)(-r_left, r_right));
			tanHalfFovY = (std::max)((std::max)(-l_top, l_bottom), (std::max)(-r_top, r_bottom));
		}
		bool valid = rawProjOrdered &&
		             std::isfinite(tanHalfFovX) && tanHalfFovX > 1e-4f && tanHalfFovX < 100.0f &&
		             std::isfinite(tanHalfFovY) && tanHalfFovY > 1e-4f && tanHalfFovY < 100.0f;
		if (valid)
		{
			outBounds[0].uMin = 0.5f + 0.5f * l_left / tanHalfFovX;
			outBounds[0].uMax = 0.5f + 0.5f * l_right / tanHalfFovX;
			outBounds[0].vMin = 0.5f - 0.5f * l_bottom / tanHalfFovY;
			outBounds[0].vMax = 0.5f - 0.5f * l_top / tanHalfFovY;

			outBounds[1].uMin = 0.5f + 0.5f * r_left / tanHalfFovX;
			outBounds[1].uMax = 0.5f + 0.5f * r_right / tanHalfFovX;
			outBounds[1].vMin = 0.5f - 0.5f * r_bottom / tanHalfFovY;
			outBounds[1].vMax = 0.5f - 0.5f * r_top / tanHalfFovY;

			auto boundsOk = [](const vr::VRTextureBounds_t& b) noexcept {
				return std::isfinite(b.uMin) && std::isfinite(b.uMax) &&
				       std::isfinite(b.vMin) && std::isfinite(b.vMax) &&
				       b.uMin >= 0.0f && b.uMax <= 1.0f && b.uMin < b.uMax &&
				       b.vMin >= 0.0f && b.vMax <= 1.0f && b.vMin < b.vMax;
			};
			if (!boundsOk(outBounds[0]) || !boundsOk(outBounds[1]))
				valid = false;
		}
		if (!valid)
		{
			tanHalfFovX = 1.0f;
			tanHalfFovY = 1.0f;
			outBounds[0] = { 0.0f, 0.0f, 1.0f, 1.0f };
			outBounds[1] = { 0.0f, 0.0f, 1.0f, 1.0f };
		}

		outTanHalfFovX = tanHalfFovX;
		outTanHalfFovY = tanHalfFovY;
		return valid;
	}

	static inline float ComputeImpactHapticAmplitude(float speedMps, float minAmp, float maxSpeedMps = 2.3f)
	{
		if (maxSpeedMps <= 0.05f) maxSpeedMps = 2.3f;
		float t = speedMps / maxSpeedMps;
		if (t < 0.0f) t = 0.0f;
		if (t > 1.0f) t = 1.0f;
		const float curved = t * (0.45f + 0.55f * t);
		float amp = minAmp + (1.0f - minAmp) * curved;
		if (amp < minAmp) amp = minAmp;
		if (amp > 1.0f) amp = 1.0f;
		return amp;
	}

	struct PendingHapticPulse
	{
		bool active = false;
		std::chrono::steady_clock::time_point fireAt{};
		float durationSec = 0.0f;
		float frequencyHz = 160.0f;
		float amplitude = 1.0f;
	};
	PendingHapticPulse m_PendingHapticLeft{};
	PendingHapticPulse m_PendingHapticRight{};

	inline void TriggerHapticVibrationOnHand(
		bool physicalLeftHand,
		float durationSec,
		float frequencyHz = 160.0f,
		float amplitude = 1.0f)
	{
		const float clampedDur = std::clamp(durationSec, 0.005f, 1.0f);
		const float clampedFreq = std::clamp(frequencyHz, 20.0f, 320.0f);
		const float clampedAmp = std::clamp(amplitude, 0.0f, 1.0f);
		const vr::VRActionHandle_t vibAct = physicalLeftHand ? m_ActionVibrationLeft : m_ActionVibrationRight;
		if (m_Input && vibAct != vr::k_ulInvalidActionHandle)
		{
			if (m_Input->TriggerHapticVibrationAction(
				vibAct, 0.0f, clampedDur, clampedFreq, clampedAmp, vr::k_ulInvalidInputValueHandle) == vr::VRInputError_None)
			{
				return;
			}
		}
		if (m_System)
		{
			const vr::TrackedDeviceIndex_t devIdx = m_System->GetTrackedDeviceIndexForControllerRole(
				physicalLeftHand ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
			if (devIdx < vr::k_unMaxTrackedDeviceCount)
			{
				const unsigned short legacyUs = static_cast<unsigned short>(
					std::clamp(clampedDur * 1e6f / 8.0f, 500.0f, 3999.0f));
				m_System->TriggerHapticPulse(devIdx, 0, legacyUs);
			}
		}
	}

	inline void TriggerDoubleHapticPulseOnHand(
		bool physicalLeftHand,
		float pulseDurationSec = 0.075f,
		float gapSec = 0.090f,
		float frequencyHz = 160.0f,
		float amplitude = 1.0f)
	{
		TriggerHapticVibrationOnHand(physicalLeftHand, pulseDurationSec, frequencyHz, amplitude);
		PendingHapticPulse& slot = physicalLeftHand ? m_PendingHapticLeft : m_PendingHapticRight;
		slot.active = true;
		slot.fireAt = std::chrono::steady_clock::now() +
			std::chrono::milliseconds(static_cast<int>(std::lround((pulseDurationSec + gapSec) * 1000.0f)));
		slot.durationSec = pulseDurationSec;
		slot.frequencyHz = frequencyHz;
		slot.amplitude = amplitude;
	}

	inline void UpdatePendingHaptics()
	{
		if (!m_PendingHapticLeft.active && !m_PendingHapticRight.active)
			return;
		const auto now = std::chrono::steady_clock::now();
		if (m_PendingHapticLeft.active && now >= m_PendingHapticLeft.fireAt)
		{
			m_PendingHapticLeft.active = false;
			TriggerHapticVibrationOnHand(true, m_PendingHapticLeft.durationSec, m_PendingHapticLeft.frequencyHz, m_PendingHapticLeft.amplitude);
		}
		if (m_PendingHapticRight.active && now >= m_PendingHapticRight.fireAt)
		{
			m_PendingHapticRight.active = false;
			TriggerHapticVibrationOnHand(false, m_PendingHapticRight.durationSec, m_PendingHapticRight.frequencyHz, m_PendingHapticRight.amplitude);
		}
	}

	inline void TriggerHapticPulseOnHand(bool physicalLeftHand, unsigned short legacyDurationUs, float amplitude = 0.6f)
	{
		const vr::VRActionHandle_t vibAct = physicalLeftHand ? m_ActionVibrationLeft : m_ActionVibrationRight;
		if (m_Input && vibAct != vr::k_ulInvalidActionHandle)
		{
			const float rawDur = static_cast<float>(legacyDurationUs) * 1e-6f * 8.0f;
			const float durSec = (rawDur > 0.005f) ? rawDur : 0.005f;
			if (m_Input->TriggerHapticVibrationAction(
				vibAct, 0.0f, durSec, 160.0f, amplitude, vr::k_ulInvalidInputValueHandle) == vr::VRInputError_None)
			{
				return;
			}
		}
		if (m_System)
		{
			const vr::TrackedDeviceIndex_t devIdx = m_System->GetTrackedDeviceIndexForControllerRole(
				physicalLeftHand ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
			if (devIdx < vr::k_unMaxTrackedDeviceCount)
				m_System->TriggerHapticPulse(devIdx, 0, legacyDurationUs);
		}
	}


	void CreateVRTextures();
	void SubmitVRTextures(bool renderedNewFrame, const VRFrameData& frame, const VRFrameData& lastSubmittedFrame);
	void RepositionOverlays(const vr::TrackedDevicePose_t& hmdPose);
	void ProcessInput();
	void ProcessMenuInput();
	void OpenPhonePauseMenu();
	void ClosePhonePauseMenu();
	void GetPoses();
	void GetViewParameters();

	QAngle  GetLeftControllerAbsAngle();
	QAngle& GetLeftControllerAbsAngleConst();
	Vector  GetLeftControllerAbsPos(Vector eyePosition = { 0, 0, 0 });
	QAngle  GetRightControllerAbsAngle();
	QAngle& GetRightControllerAbsAngleConst();
	Vector  GetRightControllerAbsPos(Vector eyePosition = { 0, 0, 0 });
	float   GetSafeVRScale() const noexcept { return (m_VRScale > 1.0f && m_VRScale < 300.0f) ? m_VRScale : 43.2f; }
	bool    ResolvePhysicalHand(bool useToolHand) const noexcept { return m_LeftHanded ? useToolHand : !useToolHand; }
	bool    IsPhysicalHandBare(bool physicalLeft) const noexcept
	{
		const bool isToolHand = (physicalLeft == m_LeftHanded);
		return isToolHand ? (m_RightHandEmpty && !m_PhoneEquipped) : !m_FlashlightEquipped;
	}
	void    RotateYawAroundHmd(float deltaYawDeg);
	void    UpdateHMDAngles();
	void    UpdateTracking();
	Vector  GetViewAngle();
	Vector  GetViewOrigin(Vector setupOrigin);
	Vector  GetViewOriginLeft(Vector setupOrigin);
	Vector  GetViewOriginRight(Vector setupOrigin);
	bool    PressedDigitalAction(vr::VRActionHandle_t& actionHandle, bool checkIfActionChanged = false);
	bool    GetAnalogActionData(vr::VRActionHandle_t& actionHandle, vr::InputAnalogActionData_t& analogDataOut);
	vr::VRActionHandle_t& GetFaceButtonActionHandle(VRMath::FaceButtonSlot slot) noexcept;
	VRMath::NonStickControlMapping GetNonStickControlMapping() const;
	bool    IsPauseActionDown(bool edgeOnly = false);
	bool    IsCameraZoomActionDown(bool edgeOnly = false);
	bool    IsMenuConfirmActionDown(bool edgeOnly = false);
	bool    IsMenuBackActionDown(bool edgeOnly = false);
	bool    ShouldUseMenuActionSet() const;
	void    ResetPosition();
	void    ApplyAutoRecenter(bool setYaw = false, float targetYaw = 0.0f);
	void    GetPoseData(vr::TrackedDevicePose_t& poseRaw, TrackedDevicePoseData& poseOut);
	void    RecomputeEffectiveBeltHeight();
	float   GetEffectiveBeltHeightOffsetCm() const noexcept { return m_EffectiveBeltHeightOffsetCm.load(std::memory_order_acquire); }
	bool    MeasureStandingPlayerHeight();
	bool    CalibrateBeltHeightFromControllers();
	void    ParseConfigFile();
	void    ApplyConfigOnMainThread(const VRConfig& cfg);
	bool    SaveConfigFile();
	void    PollConfigReload();

	void    CaptureCalibrationUndoSnapshot();
	bool    RestoreCalibrationUndoSnapshot();
	void    OpenCalibrationStudio();
	void    CloseCalibrationStudio(bool saveConfig, bool keepOpenOnSaveError = false);
	void    ResetCalibrationOnLevelTransition();
	void    ExecuteCalibrationStudioAction(VRHandMirror::StudioAction action);
	void    UpdateCalibrationStudio(float deltaTimeMs, bool inMenuInput, bool allowStudio);

	std::string QueryControllerType() const;

private:
	float ComputeInputDeltaTimeMs();
	void HandlePauseAndMenuToggleInput();
	bool HandleCalibrationInput(float deltaTime, bool allowGameplayOnlyActions = true);
	void HandleMovementAndToolInput(float deltaTime);
	void SyncTouchpadInteractions(float deltaTime);
};
