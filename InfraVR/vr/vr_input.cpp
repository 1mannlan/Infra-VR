#include "vr_session.h"

#include "../engine/game.h"
#include "../gameplay/vr_grab.h"
#include "../gameplay/vr_inventory.h"
#include "../hands/vr_hands.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>

namespace
{
	bool   s_SprintClickWasDown = false;
	bool   s_SprintClickSawOther = false;
	bool   s_SprintClickSuppressUntilRelease = false;
	bool   s_FlashClickWasDown = false;
	float  s_FlashClickHoldMs = 0.0f;
	bool   s_FlashClickSawOther = false;
	bool   s_FlashClickSuppressUntilRelease = false;
	bool   s_HasPrevStickLeftHanded = false;
	bool   s_PrevStickLeftHanded = false;

	struct TouchpadAxisFilter
	{
		float prevX = 0.0f;
		float prevY = 0.0f;
		int   unchangedFrames = 0;
	};

	struct TouchpadSwipeState
	{
		bool  wasTouching = false;
		bool  swipeTriggered = false;
		bool  wasPadPressed = false;
		float peakY = 0.0f;
		float minY = 0.0f;
		TouchpadAxisFilter axisFilter{};
		std::chrono::steady_clock::time_point lastTouchTime = std::chrono::steady_clock::now();
		std::chrono::steady_clock::time_point lastTriggerTime = std::chrono::steady_clock::now();
	};

	struct TouchpadSwipeUpState
	{
		bool wasTouching = false;
		bool hasStartY = false;
		bool swipeTriggered = false;
		int  zeroFrames = 0;
		float startY = 0.0f;
		float peakY = 0.0f;
		float prevX = 0.0f;
		float prevY = 0.0f;
		int unchangedFrames = 0;
		std::chrono::steady_clock::time_point lastTouchTime = std::chrono::steady_clock::now();
		std::chrono::steady_clock::time_point lastTriggerTime = std::chrono::steady_clock::now() - std::chrono::seconds(5);
	};

	struct RightTpZoomState
	{
		TouchpadAxisFilter axisFilter{};
		bool  wasTouching = false;
		bool  hasPrevY = false;
		float prevY = 0.0f;
		int   lastDetent = 4;
		std::chrono::steady_clock::time_point lastTouchTime{};
	};

	TouchpadSwipeUpState s_LeftTpUpState{};
	TouchpadSwipeState   s_RightTpState{};
	TouchpadSwipeState   s_LeftTpState{};
	RightTpZoomState     s_RightTpZoom{};
	std::chrono::steady_clock::time_point s_LastLeftSwipeDownTime = std::chrono::steady_clock::now() - std::chrono::seconds(5);

	bool s_WasFlashlightBtnDown = false;
	bool s_WasViveRightMenuDown = false;
	bool s_ViveLeftMenuLongHandled = false;

	const std::string& GetCachedControllerType(const VR* vr)
	{
		static const std::string kEmpty;
		if (!vr)
			return kEmpty;
		static std::string s_CachedControllerType;
		static unsigned long long s_LastQueryMs = 0ULL;
		static vr::TrackedDeviceIndex_t s_LastLeftIdx = vr::k_unTrackedDeviceIndexInvalid;
		static vr::TrackedDeviceIndex_t s_LastRightIdx = vr::k_unTrackedDeviceIndexInvalid;
		const unsigned long long nowMs = GetTickCount64();
		const bool indexChanged =
			(vr->m_LeftControllerIndex != s_LastLeftIdx) ||
			(vr->m_RightControllerIndex != s_LastRightIdx);
		if (s_CachedControllerType.empty() || indexChanged ||
		    (s_CachedControllerType == "default" && (nowMs - s_LastQueryMs) >= 1000ULL))
		{
			s_CachedControllerType = vr->QueryControllerType();
			s_LastQueryMs = nowMs;
			s_LastLeftIdx = vr->m_LeftControllerIndex;
			s_LastRightIdx = vr->m_RightControllerIndex;
		}
		return s_CachedControllerType;
	}

	bool IsCachedViveController(const VR* vr)
	{
		return GetCachedControllerType(vr) == "vive_controller";
	}

	bool IsCachedWmrController(const VR* vr)
	{
		return GetCachedControllerType(vr) == "holographic_controller";
	}

	void ReleaseAllHeldCommands(VR* vr)
	{
		if (!vr)
			return;
		if (vr->m_Game)
		{
			std::string releaseCmd;
			if (vr->m_WasSprinting)     releaseCmd += "-speed; ";
			if (vr->m_WasPrimaryAttack) releaseCmd += "-attack; ";
			if (vr->m_WasAltFireCmd)    releaseCmd += "-attack2; ";
			if (vr->m_WasJump)          releaseCmd += "-jump; ";
			if (vr->m_WasCrouch)        releaseCmd += "-duck; ";
			if (vr->m_WasUse)           releaseCmd += "-use; ";
			if (!releaseCmd.empty())
				vr->m_Game->ClientCmd_Unrestricted(releaseCmd.c_str());
		}
		vr->m_WasSprinting = false;
		vr->m_WasPrimaryAttack = false;
		vr->m_WasAltFireRaw = false;
		vr->m_WasAltFireCmd = false;
		vr->m_WasJump = false;
		vr->m_WasCrouch = false;
		vr->m_WasUse = false;
	}

	void ResetCalibrationRuntimeState(VR* vr, bool saveIfDirty)
	{
		if (!vr)
			return;
		const bool leftDown = vr->PressedDigitalAction(vr->m_ActionLeftStickClick);
		const bool rightDown = vr->PressedDigitalAction(vr->m_ActionRightStickClick);
		const bool isViveOrWmr = IsCachedViveController(vr) || IsCachedWmrController(vr);
		const bool leftFreeze = vr->PressedDigitalAction(vr->m_ActionCameraZoom) ||
		                        (isViveOrWmr && (vr->PressedDigitalAction(vr->m_ActionPause) || vr->PressedDigitalAction(vr->m_MenuSetPause)));
		const bool rightFreeze = vr->PressedDigitalAction(vr->m_ActionEquipCamera) ||
		                         (isViveOrWmr ? vr->PressedDigitalAction(vr->m_MenuSetBack) : vr->PressedDigitalAction(vr->m_MenuSetConfirm));
		const bool leftClutch = vr->PressedDigitalAction(vr->m_ActionLeftGrip) && leftFreeze;
		const bool rightClutch = vr->PressedDigitalAction(vr->m_ActionRightGrip) && rightFreeze;
		vr->m_CalibrationInput = {};
		vr->m_CalibrationInput.leftRequireStickRelease = leftDown;
		vr->m_CalibrationInput.rightRequireStickRelease = rightDown;
		vr->m_CalibrationInput.requireStickChordRelease = leftDown || rightDown;
		vr->m_CalibrationInput.requireRightClutchRelease = leftClutch;
		vr->m_CalibrationInput.requireLeftClutchRelease = rightClutch;
		vr->m_IsCalibrating = false;
		vr->m_CalibratingRight = false;
		vr->m_CalibratingLeft = false;
		vr->m_HoldingCalChordLeft = false;
		vr->m_HoldingCalChordRight = false;
		vr->m_CalRightPoseLocked = false;
		vr->m_CalLeftPoseLocked = false;
		vr->m_StickChordHoldMs = 0.0f;
		vr->m_StickChordHandled = false;
		if (saveIfDirty && vr->m_CalibrationDirty)
		{
			if (vr->SaveConfigFile())
				vr->m_CalibrationDirty = false;
		}
	}

	void TogglePauseMenu(VR* vr)
	{
		if (!vr || !vr->m_Game || !vr->m_Game->m_EngineClient)
			return;
		const float sinceOpenSec = std::chrono::duration<float>(std::chrono::steady_clock::now() - vr->m_PauseOpenedAt).count();
		const bool menuOpen = vr->m_Game->m_EngineClient->IsPaused() || (vr->m_PauseOpenRequested && sinceOpenSec < 2.0f);
		if (menuOpen)
			vr->ClosePhonePauseMenu();
		else
			vr->OpenPhonePauseMenu();
	}
	void ResetTouchpadStates(const VR* vr)
	{
		s_LeftTpUpState.wasTouching = false;
		s_LeftTpUpState.hasStartY = false;
		s_LeftTpUpState.swipeTriggered = false;
		s_LeftTpUpState.zeroFrames = 0;
		s_LeftTpUpState.prevX = 0.0f;
		s_LeftTpUpState.prevY = 0.0f;
		s_LeftTpUpState.unchangedFrames = 0;

		bool camPadDown = false;
		bool flPadDown = false;
		if (vr && IsCachedWmrController(vr))
		{
			const uint64_t padMask = vr::ButtonMaskFromId(vr::k_EButton_SteamVR_Touchpad);
			const bool leftPadDown = vr->m_HasLeftControllerState && ((vr->m_LeftControllerState.ulButtonPressed & padMask) != 0);
			const bool rightPadDown = vr->m_HasRightControllerState && ((vr->m_RightControllerState.ulButtonPressed & padMask) != 0);
			camPadDown = vr->m_LeftHanded ? leftPadDown : rightPadDown;
			flPadDown = vr->m_LeftHanded ? rightPadDown : leftPadDown;
		}

		auto resetSwipeState = [](TouchpadSwipeState& st, bool seedPadPressed) {
			st.wasTouching = false;
			st.swipeTriggered = false;
			st.wasPadPressed = seedPadPressed;
			st.axisFilter = {};
		};
		resetSwipeState(s_RightTpState, camPadDown);
		resetSwipeState(s_LeftTpState, flPadDown);
		s_RightTpZoom.wasTouching = false;
		s_RightTpZoom.hasPrevY = false;
		s_RightTpZoom.axisFilter = {};
	}
}

namespace VRInputInternal
{
	void ReleaseAllHeldCommands(VR* vr)
	{
		::ReleaseAllHeldCommands(vr);
	}

	void ResetCalibrationRuntimeState(VR* vr, bool saveIfDirty)
	{
		::ResetCalibrationRuntimeState(vr, saveIfDirty);
	}

	bool IsCachedViveController(const VR* vr)
	{
		return ::IsCachedViveController(vr);
	}

	bool IsCachedWmrController(const VR* vr)
	{
		return ::IsCachedWmrController(vr);
	}

	const std::string& GetCachedControllerType(const VR* vr)
	{
		return ::GetCachedControllerType(vr);
	}

	void ResetTransitionState(VR* vr, bool enteringMenu)
	{
		if (!vr)
			return;

		const auto ctlMap = vr->GetNonStickControlMapping();
		const bool isViveWands = IsCachedViveController(vr);
		const bool isWmr = IsCachedWmrController(vr);

		s_SprintClickWasDown = false;
		s_SprintClickSawOther = false;
		s_SprintClickSuppressUntilRelease = vr->PressedDigitalAction(
			ctlMap.sprintOnLeftStickClick ? vr->m_ActionLeftStickClick : vr->m_ActionRightStickClick);
		s_FlashClickWasDown = false;
		s_FlashClickHoldMs = 0.0f;
		s_FlashClickSawOther = false;
		s_FlashClickSuppressUntilRelease = vr->PressedDigitalAction(
			ctlMap.flashOnLeftStickClick ? vr->m_ActionLeftStickClick : vr->m_ActionRightStickClick);
		s_HasPrevStickLeftHanded = true;
		s_PrevStickLeftHanded = vr->m_LeftHanded;
		vr->m_StickChordHoldMs = 0.0f;
		vr->m_StickChordHandled = false;
		{
			vr::InputAnalogActionData_t turnData{};
			vr->m_WasStickDown = vr->GetAnalogActionData(vr->m_ActionTurn, turnData) && (turnData.y < -0.60f);
		}
		ResetTouchpadStates(vr);
		s_WasFlashlightBtnDown = false;
		s_WasViveRightMenuDown = false;
		s_ViveLeftMenuLongHandled = false;
		vr->m_PrevFrameTime = std::chrono::steady_clock::now();
		vr->m_MenuCursorInitialized = false;

		if (enteringMenu)
		{
			ReleaseAllHeldCommands(vr);
			ResetCalibrationRuntimeState(vr, true);

			vr->m_CameraBtnHoldMs = 0.0f;
			vr->m_CameraReloadTriggered = false;
			vr->m_FlashlightBtnHoldMs = 0.0f;
			vr->m_FlashlightReloadTriggered = false;
			vr->m_FlashlightTriggerHeld = false;
			vr->m_FlashlightTriggerTurnedOnBeam = false;
			vr->m_FlashlightBoostTriggered = false;
			vr->m_FlashlightTriggerHoldMs = 0.0f;
			vr->m_SuppressMenuSelectUntilRelease = vr->PressedDigitalAction(vr->m_MenuSetSelect);
			vr->m_SuppressMenuConfirmUntilRelease = vr->IsMenuConfirmActionDown();
			vr->m_SuppressMenuBackUntilRelease = vr->IsMenuBackActionDown() || vr->IsPauseActionDown();
			vr->m_SuppressFlashlightTriggerUntilRelease = vr->PressedDigitalAction(
				vr->m_LeftHanded ? vr->m_ActionRightTrigger : vr->m_ActionLeftTrigger);
		}
		else
		{
			ResetCalibrationRuntimeState(vr, false);
			const VRHands::PhoneScreenTouchResult phoneRel = VRHands::ResetPhoneScreenTouch();
			if (phoneRel.releasedEdge && vr->m_Game && vr->m_Game->m_VguiInput)
			{
				int sw = 1920, sh = 1080;
				if (vr->m_Game->m_VguiSurface)
					vr->m_Game->m_VguiSurface->GetScreenSize(sw, sh);
				if (sw <= 0) sw = 1920;
				if (sh <= 0) sh = 1080;
				vr->m_MenuCursorX = std::clamp(static_cast<int>(phoneRel.u * static_cast<float>(sw - 1)), 0, sw - 1);
				vr->m_MenuCursorY = std::clamp(static_cast<int>(phoneRel.v * static_cast<float>(sh - 1)), 0, sh - 1);
				vr->m_Game->m_VguiInput->SetCursorPos(vr->m_MenuCursorX, vr->m_MenuCursorY);
				vr->m_PendingVGuiMouseRelease = true;
				vr->m_Game->m_VguiInput->InternalMouseReleased(MOUSE_LEFT);
			}
			if (vr->m_WasMenuSelectDown)
			{
				vr->m_PendingVGuiMouseRelease = true;
				if (vr->m_Game && vr->m_Game->m_VguiInput)
					vr->m_Game->m_VguiInput->InternalMouseReleased(MOUSE_LEFT);
				if (vr->m_SentOsMenuMouseDown)
				{
					HWND h = static_cast<HWND>(vr->GetGameHwndRaw());
					if (h && IsWindow(h))
					{
						int screenW = 1920, screenH = 1080;
						if (vr->m_Game && vr->m_Game->m_VguiSurface)
							vr->m_Game->m_VguiSurface->GetScreenSize(screenW, screenH);
						if (screenW <= 0) screenW = 1920;
						if (screenH <= 0) screenH = 1080;
						int clientX = vr->m_MenuCursorX;
						int clientY = vr->m_MenuCursorY;
						RECT rc{};
						if (GetClientRect(h, &rc))
						{
							const int clientW = rc.right - rc.left;
							const int clientH = rc.bottom - rc.top;
							if (clientW > 0 && clientH > 0)
							{
								clientX = std::clamp(
									static_cast<int>(std::lround(static_cast<double>(vr->m_MenuCursorX) * clientW / screenW)),
									0, clientW - 1);
								clientY = std::clamp(
									static_cast<int>(std::lround(static_cast<double>(vr->m_MenuCursorY) * clientH / screenH)),
									0, clientH - 1);
							}
						}
						const LPARAM pos = MAKELPARAM(clientX, clientY);
						PostMessageW(h, WM_LBUTTONUP, 0, pos);
					}
					vr->m_SentOsMenuMouseDown = false;
				}
				vr->m_WasMenuSelectDown = false;
			}
			vr->m_CameraBtnHoldMs = 0.0f;
			vr->m_CameraReloadTriggered = false;
			vr->m_FlashlightBtnHoldMs = 0.0f;
			vr->m_FlashlightReloadTriggered = false;
			vr->m_FlashlightTriggerHeld = false;
			vr->m_FlashlightTriggerTurnedOnBeam = false;
			vr->m_FlashlightBoostTriggered = false;
			vr->m_FlashlightTriggerHoldMs = 0.0f;
			if (isViveWands)
			{
				vr->m_SuppressCameraUntilRelease = vr->m_LeftHanded ? false : vr->PressedDigitalAction(vr->m_ActionEquipCamera);
				vr->m_SuppressFlashlightUntilRelease = vr->m_LeftHanded ? vr->PressedDigitalAction(vr->m_ActionEquipCamera) : false;
			}
			else if (isWmr)
			{
				vr->m_SuppressCameraUntilRelease = vr->PressedDigitalAction(
					vr->m_LeftHanded ? vr->m_ActionEquipFlashlight : vr->m_ActionEquipCamera);
				vr->m_SuppressFlashlightUntilRelease = vr->PressedDigitalAction(
					vr->m_LeftHanded ? vr->m_ActionEquipCamera : vr->m_ActionEquipFlashlight);
			}
			else
			{
				vr->m_SuppressCameraUntilRelease = vr->PressedDigitalAction(
					vr->GetFaceButtonActionHandle(ctlMap.equipCamera));
				vr->m_SuppressFlashlightUntilRelease = vr->PressedDigitalAction(
					vr->GetFaceButtonActionHandle(ctlMap.equipOrFlipFlashlight)) ||
					(ctlMap.mirroredFaceButtons && vr->PressedDigitalAction(vr->m_MenuSetBack));
			}
			vr->m_SuppressViveRightMenuUntilRelease = vr->PressedDigitalAction(vr->m_ActionEquipCamera);
			vr->m_SuppressAltFireUntilRelease = vr->IsCameraZoomActionDown() ||
				(ctlMap.mirroredFaceButtons && vr->PressedDigitalAction(vr->m_MenuSetConfirm));
			vr->m_SuppressPauseUntilRelease = vr->IsPauseActionDown() || vr->IsMenuBackActionDown();
			const float rawTrigR = vr->m_HasRightControllerState ? vr->m_RightControllerState.rAxis[1].x : 0.0f;
			const float rawTrigL = vr->m_HasLeftControllerState  ? vr->m_LeftControllerState.rAxis[1].x  : 0.0f;
			const bool menuSelDown = vr->PressedDigitalAction(vr->m_MenuSetSelect);
			const bool rightTrigHeld = (rawTrigR >= 0.25f) || vr->PressedDigitalAction(vr->m_ActionRightTrigger);
			const bool leftTrigHeld  = (rawTrigL >= 0.25f) || vr->PressedDigitalAction(vr->m_ActionLeftTrigger);
			vr->m_SuppressPrimaryAttackUntilRelease = menuSelDown || (vr->m_LeftHanded ? leftTrigHeld : rightTrigHeld);
			vr->m_SuppressFlashlightTriggerUntilRelease = vr->m_LeftHanded ? rightTrigHeld : leftTrigHeld;
		}
	}
}

void VR::UpdateActionsAndControllers()
{
	uint32_t numSets = 0;
	if (m_BaseActionSet != vr::k_ulInvalidActionSetHandle)
	{
		m_ActiveActionSets[numSets] = {};
		m_ActiveActionSets[numSets].ulActionSet = m_BaseActionSet;
		m_ActiveActionSets[numSets].nPriority = 0;
		++numSets;
	}
	if (m_ActionSet != vr::k_ulInvalidActionSetHandle)
	{
		m_ActiveActionSets[numSets] = {};
		m_ActiveActionSets[numSets].ulActionSet = m_ActionSet;
		m_ActiveActionSets[numSets].nPriority = 0;
		++numSets;
	}
	if (ShouldUseMenuActionSet() && m_MenuActionSet != vr::k_ulInvalidActionSetHandle)
	{
		m_ActiveActionSets[numSets] = {};
		m_ActiveActionSets[numSets].ulActionSet = m_MenuActionSet;
		m_ActiveActionSets[numSets].nPriority = 1;
		++numSets;
	}
	if (m_Input && numSets > 0)
		m_Input->UpdateActionState(m_ActiveActionSets, sizeof(vr::VRActiveActionSet_t), numSets);
	m_ActionFrameGen.fetch_add(1ULL, std::memory_order_release);

	if (!m_System)
		return;

	m_LeftControllerIndex = m_System->GetTrackedDeviceIndexForControllerRole(vr::TrackedControllerRole_LeftHand);
	m_RightControllerIndex = m_System->GetTrackedDeviceIndexForControllerRole(vr::TrackedControllerRole_RightHand);
	m_HasLeftControllerState = (m_LeftControllerIndex != vr::k_unTrackedDeviceIndexInvalid) &&
	                           m_System->GetControllerState(m_LeftControllerIndex, &m_LeftControllerState, sizeof(m_LeftControllerState));
	m_HasRightControllerState = (m_RightControllerIndex != vr::k_unTrackedDeviceIndexInvalid) &&
	                            m_System->GetControllerState(m_RightControllerIndex, &m_RightControllerState, sizeof(m_RightControllerState));

	bool partialLeft = false;
	bool partialRight = false;
	bool fullLeft = false;
	bool fullRight = false;
	VRHands::UpdateFingerInput(
		m_Input, m_ActionSkeletonLeft,
		PressedDigitalAction(m_ActionLeftTrigger), PressedDigitalAction(m_ActionLeftGrip),
		m_HasLeftControllerState, m_LeftControllerState,
		m_LeftFingerCurl, m_LeftFingerSplay, &partialLeft, m_LeftControllerIndex, &fullLeft);
	VRHands::UpdateFingerInput(
		m_Input, m_ActionSkeletonRight,
		PressedDigitalAction(m_ActionRightTrigger), PressedDigitalAction(m_ActionRightGrip),
		m_HasRightControllerState, m_RightControllerState,
		m_RightFingerCurl, m_RightFingerSplay, &partialRight, m_RightControllerIndex, &fullRight);
	m_SkeletalTrackingStateLeft.store(partialLeft ? 1 : 0, std::memory_order_release);
	m_SkeletalTrackingStateRight.store(partialRight ? 1 : 0, std::memory_order_release);
	m_FullFingerTrackingLeft.store(fullLeft, std::memory_order_release);
	m_FullFingerTrackingRight.store(fullRight, std::memory_order_release);
}

bool VR::PressedDigitalAction(vr::VRActionHandle_t& actionHandle, bool checkIfActionChanged)
{
	if (!m_Input || actionHandle == vr::k_ulInvalidActionHandle)
		return false;

	struct DigitalCacheEntry
	{
		vr::VRActionHandle_t handle = vr::k_ulInvalidActionHandle;
		bool bState = false;
		bool bChanged = false;
	};
	struct DigitalFrameCache
	{
		const VR* owner = nullptr;
		uint64_t  gen = 0ULL;
		size_t    count = 0u;
		DigitalCacheEntry entries[32]{};
	};
	thread_local static DigitalFrameCache t_DigCache{};

	const uint64_t curGen = m_ActionFrameGen.load(std::memory_order_acquire);
	if (t_DigCache.owner != this || t_DigCache.gen != curGen)
	{
		t_DigCache.owner = this;
		t_DigCache.gen = curGen;
		t_DigCache.count = 0u;
	}
	for (size_t i = 0u; i < t_DigCache.count; ++i)
	{
		if (t_DigCache.entries[i].handle == actionHandle)
		{
			const DigitalCacheEntry& e = t_DigCache.entries[i];
			return checkIfActionChanged ? (e.bState && e.bChanged) : e.bState;
		}
	}

	vr::InputDigitalActionData_t digitalActionData{};
	const vr::EVRInputError result = m_Input->GetDigitalActionData(
		actionHandle, &digitalActionData, sizeof(digitalActionData), vr::k_ulInvalidInputValueHandle);

	if (result == vr::VRInputError_None)
	{
		if (t_DigCache.count < 32u)
			t_DigCache.entries[t_DigCache.count++] = DigitalCacheEntry{ actionHandle, digitalActionData.bState, digitalActionData.bChanged };
		return checkIfActionChanged ? (digitalActionData.bState && digitalActionData.bChanged) : digitalActionData.bState;
	}

	if (result == vr::VRInputError_WrongType || result == vr::VRInputError_NoData)
	{
		if (t_DigCache.count < 32u)
			t_DigCache.entries[t_DigCache.count++] = DigitalCacheEntry{ actionHandle, false, false };
	}
	else
	{
		static unsigned long long s_LastErrMs = 0ULL;
		const unsigned long long nowMs = GetTickCount64();
		if (nowMs - s_LastErrMs >= 5000ULL)
		{
			s_LastErrMs = nowMs;
			VRLog::Warn("IVRInput::GetDigitalActionData error %d.", static_cast<int>(result));
		}
	}
	return false;
}

bool VR::GetAnalogActionData(vr::VRActionHandle_t& actionHandle, vr::InputAnalogActionData_t& analogDataOut)
{
	if (!m_Input || actionHandle == vr::k_ulInvalidActionHandle)
		return false;

	struct AnalogCacheEntry
	{
		vr::VRActionHandle_t handle = vr::k_ulInvalidActionHandle;
		bool ok = false;
		vr::InputAnalogActionData_t data{};
	};
	struct AnalogFrameCache
	{
		const VR* owner = nullptr;
		uint64_t  gen = 0ULL;
		size_t    count = 0u;
		AnalogCacheEntry entries[12]{};
	};
	thread_local static AnalogFrameCache t_AnaCache{};

	const uint64_t curGen = m_ActionFrameGen.load(std::memory_order_acquire);
	if (t_AnaCache.owner != this || t_AnaCache.gen != curGen)
	{
		t_AnaCache.owner = this;
		t_AnaCache.gen = curGen;
		t_AnaCache.count = 0u;
	}
	for (size_t i = 0u; i < t_AnaCache.count; ++i)
	{
		if (t_AnaCache.entries[i].handle == actionHandle)
		{
			if (t_AnaCache.entries[i].ok)
				analogDataOut = t_AnaCache.entries[i].data;
			return t_AnaCache.entries[i].ok;
		}
	}

	const vr::EVRInputError result = m_Input->GetAnalogActionData(
		actionHandle, &analogDataOut, sizeof(analogDataOut), vr::k_ulInvalidInputValueHandle);
	if (result == vr::VRInputError_None)
	{
		if (t_AnaCache.count < 12u)
			t_AnaCache.entries[t_AnaCache.count++] = AnalogCacheEntry{ actionHandle, true, analogDataOut };
		return true;
	}

	if (result == vr::VRInputError_WrongType || result == vr::VRInputError_NoData)
	{
		if (t_AnaCache.count < 12u)
			t_AnaCache.entries[t_AnaCache.count++] = AnalogCacheEntry{ actionHandle, false, {} };
	}
	else
	{
		static unsigned long long s_LastErrMs = 0ULL;
		const unsigned long long nowMs = GetTickCount64();
		if (nowMs - s_LastErrMs >= 5000ULL)
		{
			s_LastErrMs = nowMs;
			VRLog::Warn("IVRInput::GetAnalogActionData error %d.", static_cast<int>(result));
		}
	}
	return false;
}

vr::VRActionHandle_t& VR::GetFaceButtonActionHandle(VRMath::FaceButtonSlot slot) noexcept
{
	switch (slot)
	{
	case VRMath::FaceButtonSlot::RightA: return m_ActionEquipCamera;
	case VRMath::FaceButtonSlot::RightB: return m_ActionPause;
	case VRMath::FaceButtonSlot::LeftA:  return m_ActionCameraZoom;
	case VRMath::FaceButtonSlot::LeftB:  return m_ActionEquipFlashlight;
	default:                             return m_ActionPause;
	}
}

VRMath::NonStickControlMapping VR::GetNonStickControlMapping() const
{
	const bool isViveOrWmr = IsCachedViveController(this) || IsCachedWmrController(this);
	return VRMath::ResolveNonStickControls(m_LeftHanded, isViveOrWmr);
}

bool VR::IsPauseActionDown(bool edgeOnly)
{
	const auto ctlMap = GetNonStickControlMapping();
	return PressedDigitalAction(GetFaceButtonActionHandle(ctlMap.pauseToggle), edgeOnly);
}

bool VR::IsCameraZoomActionDown(bool edgeOnly)
{
	const auto ctlMap = GetNonStickControlMapping();
	return PressedDigitalAction(GetFaceButtonActionHandle(ctlMap.cameraZoom), edgeOnly);
}

bool VR::IsMenuConfirmActionDown(bool edgeOnly)
{
	const auto ctlMap = GetNonStickControlMapping();
	if (ctlMap.useLeftFaceForMenuActions)
		return PressedDigitalAction(m_ActionCameraZoom, edgeOnly);
	return PressedDigitalAction(m_MenuSetConfirm, edgeOnly);
}

bool VR::IsMenuBackActionDown(bool edgeOnly)
{
	const auto ctlMap = GetNonStickControlMapping();
	if (ctlMap.useLeftFaceForMenuActions)
		return PressedDigitalAction(m_ActionEquipFlashlight, edgeOnly);
	return PressedDigitalAction(m_MenuSetBack, edgeOnly) ||
	       PressedDigitalAction(m_MenuSetPause, edgeOnly);
}

void VR::OpenPhonePauseMenu()
{
	if (!m_Game || !m_Game->m_EngineClient || !m_Game->m_VguiSurface)
		return;

	int sw = 1920, sh = 1080;
	m_Game->m_VguiSurface->GetScreenSize(sw, sh);
	if (sw <= 0) sw = 1920;
	if (sh <= 0) sh = 1080;
	m_MenuCursorX = sw / 2;
	m_MenuCursorY = static_cast<int>(sh * 0.28f);
	m_MenuCursorInitialized = false;
	m_RequestMenuOverlayReposition.store(true, std::memory_order_release);
	m_Game->ClientCmd_Unrestricted("gameui_activate");
	m_PauseOpenRequested = true;
	m_PauseOpenedAt = std::chrono::steady_clock::now();
}

void VR::ClosePhonePauseMenu()
{
	m_PauseOpenRequested = false;
	if (m_Game)
		m_Game->ClientCmd_Unrestricted("unpause; gameui_hide; use infra_hands");
}

float VR::ComputeInputDeltaTimeMs()
{
	using duration = std::chrono::duration<float, std::milli>;
	const auto currentTime = std::chrono::steady_clock::now();
	const duration elapsed = currentTime - m_PrevFrameTime;
	const float elapsedMs = elapsed.count();
	const float deltaTime = (elapsedMs > 250.0f) ? 11.1f : std::clamp(elapsedMs, 0.1f, 100.0f);
	m_PrevFrameTime = currentTime;
	return deltaTime;
}

bool VR::HandleCalibrationInput(float deltaTime, bool allowGameplayOnlyActions)
{
	// 1. Calibration Controls:
	//    - L3 + R3 short tap (< 0.45s)                  -> ResetPosition (recenter)
	//    - L3 + R3 hold (>= 0.8s) at hip height         -> Direct 1-step BeltHeightOffsetCm calibration
	//    - Left Grip + Left A hold (>= 1.0s)            -> Enter Right Hand calibration mode (strong buzz on Right);
	//      Right Hand freezes while Left A is held, unfreezes immediately on Left A release while calibration mode
	//      stays active as long as Left Grip remains held, and re-freezes immediately on pressing Left A again;
	//      release Left Grip to save (double buzz on Right).
	//    - Right Grip + Right A hold (>= 1.0s)          -> Enter Left Hand calibration mode (exact mirror).
	const bool leftStickClick  = allowGameplayOnlyActions && PressedDigitalAction(m_ActionLeftStickClick);
	const bool rightStickClick = allowGameplayOnlyActions && PressedDigitalAction(m_ActionRightStickClick);
	const bool leftGrip        = PressedDigitalAction(m_ActionLeftGrip);
	const bool rightGrip       = PressedDigitalAction(m_ActionRightGrip);

	// Primary lower face button ('A' on Index, 'X'/'A' on Quest/G2/Cosmos; AppMenu fallback on Vive/WMR).
	// Also read /actions/menu overrides so Grip + A works identically while the 3D in-game Phone / pause menu is open.
	const bool isViveOrWmr    = IsCachedViveController(this) || IsCachedWmrController(this);
	const bool leftFreezeBtn  = PressedDigitalAction(m_ActionCameraZoom) ||
	                            (isViveOrWmr && (PressedDigitalAction(m_ActionPause) || PressedDigitalAction(m_MenuSetPause)));
	const bool rightFreezeBtn = PressedDigitalAction(m_ActionEquipCamera) ||
	                            (isViveOrWmr ? PressedDigitalAction(m_MenuSetBack) : PressedDigitalAction(m_MenuSetConfirm));

	const bool leftBlocked  = (m_IsHoldingObject &&  m_HoldingWithLeftHand) || VRInventory::IsHandHoldingBattery(true);
	const bool rightBlocked = (m_IsHoldingObject && !m_HoldingWithLeftHand) || VRInventory::IsHandHoldingBattery(false);

	const VRCalibration::CalibrationStepEvents ev = VRCalibration::StepCalibrationInput(
		m_CalibrationInput,
		deltaTime,
		leftStickClick,
		rightStickClick,
		leftGrip,
		rightGrip,
		leftFreezeBtn,
		rightFreezeBtn,
		leftBlocked,
		rightBlocked);

	m_StickChordHoldMs     = m_CalibrationInput.stickChordHoldMs;
	m_StickChordHandled    = m_CalibrationInput.stickChordHandled;
	m_HoldingCalChordLeft  = ev.holdingCalChordLeft;
	m_HoldingCalChordRight = ev.holdingCalChordRight;

	// Proactively suppress gameplay and phone/menu bindings on calibration buttons while charging, active, or exiting,
	// so holding Grip + A (or aborting early by releasing Grip first) never fires zoom, equip/reload, or menu confirm.
	const auto ctlMap = GetNonStickControlMapping();
	if (ev.holdingCalChordLeft || ev.activeHandCalibration || ev.finishedRightHandCal)
	{
		if (PressedDigitalAction(m_ActionCameraZoom))
		{
			if (ctlMap.mirroredFaceButtons)
			{
				m_SuppressCameraUntilRelease = true;
				m_SuppressMenuConfirmUntilRelease = true;
				m_CameraBtnHoldMs = 0.0f;
				m_CameraReloadTriggered = false;
			}
			else
			{
				m_SuppressAltFireUntilRelease = true;
			}
		}
		if (isViveOrWmr && (PressedDigitalAction(m_ActionPause) || PressedDigitalAction(m_MenuSetPause)))
		{
			m_SuppressPauseUntilRelease = true;
			m_FlashlightBtnHoldMs = 0.0f;
			m_FlashlightReloadTriggered = false;
			s_ViveLeftMenuLongHandled = false;
		}
	}
	if (ev.holdingCalChordRight || ev.activeHandCalibration || ev.finishedLeftHandCal)
	{
		if (PressedDigitalAction(m_ActionEquipCamera))
		{
			if (ctlMap.mirroredFaceButtons)
			{
				m_SuppressAltFireUntilRelease = true;
			}
			else
			{
				if (m_LeftHanded)
					m_SuppressFlashlightUntilRelease = true;
				else
					m_SuppressCameraUntilRelease = true;
				m_SuppressViveRightMenuUntilRelease = true;
				m_CameraBtnHoldMs = 0.0f;
				m_CameraReloadTriggered = false;
				m_FlashlightBtnHoldMs = 0.0f;
				m_FlashlightReloadTriggered = false;
			}
		}
	}
	if (ev.holdingCalChordLeft || ev.holdingCalChordRight ||
	    ev.activeHandCalibration || ev.finishedLeftHandCal || ev.finishedRightHandCal)
	{
		if (PressedDigitalAction(m_MenuSetSelect))
			m_SuppressMenuSelectUntilRelease = true;
		if (IsMenuConfirmActionDown())
			m_SuppressMenuConfirmUntilRelease = true;
		if (IsMenuBackActionDown())
			m_SuppressMenuBackUntilRelease = true;
	}

	if (ev.triggerRecenter)
	{
		ResetPosition();
	}
	else if (ev.triggerBeltCalibrate)
	{
		UpdateTracking();
		if (!CalibrateBeltHeightFromControllers())
		{
			TriggerHapticPulseOnHand(true, 1200, 0.30f);
			TriggerHapticPulseOnHand(false, 1200, 0.30f);
		}
	}

	if (ev.startedLeftHandCal || ev.startedRightHandCal)
	{
		CaptureCalibrationUndoSnapshot();
		m_CalStudioForceRedraw = true;
		ReleaseAllHeldCommands(this);
		if (ev.startedRightHandCal)
		{
			// Strong, crisp confirmation buzz on the calibrated (Right) controller.
			TriggerHapticVibrationOnHand(false, 0.095f, 160.0f, 1.0f);
		}
		if (ev.startedLeftHandCal)
		{
			// Strong, crisp confirmation buzz on the calibrated (Left) controller.
			TriggerHapticVibrationOnHand(true, 0.095f, 160.0f, 1.0f);
		}
	}

	if (ev.freezeRightStarted && !ev.startedRightHandCal)
		TriggerHapticVibrationOnHand(false, 0.025f, 160.0f, 0.70f);
	else if (ev.freezeRightEnded)
		TriggerHapticVibrationOnHand(false, 0.015f, 160.0f, 0.45f);

	if (ev.freezeLeftStarted && !ev.startedLeftHandCal)
		TriggerHapticVibrationOnHand(true, 0.025f, 160.0f, 0.70f);
	else if (ev.freezeLeftEnded)
		TriggerHapticVibrationOnHand(true, 0.015f, 160.0f, 0.45f);

	m_CalibratingLeft  = m_CalibrationInput.freezingLeft;
	m_CalibratingRight = m_CalibrationInput.freezingRight;
	if (!m_CalibratingLeft)
		m_CalLeftPoseLocked = false;
	if (!m_CalibratingRight)
		m_CalRightPoseLocked = false;
	if (m_CalibratingLeft || m_CalibratingRight)
		m_CalibrationDirty = true;
	if (ev.freezeLeftStarted || ev.freezeLeftEnded ||
	    ev.freezeRightStarted || ev.freezeRightEnded ||
	    ev.finishedLeftHandCal || ev.finishedRightHandCal)
	{
		UpdateTracking();
	}

	if (ev.finishedLeftHandCal || ev.finishedRightHandCal)
	{
		m_CalStudioForceRedraw = true;
		bool saveOk = true;
		if (m_CalibrationDirty)
		{
			saveOk = SaveConfigFile();
			if (saveOk)
				m_CalibrationDirty = false;
		}
		if (saveOk)
		{
			if (ev.finishedRightHandCal)
			{
				// Double confirmation buzz on the calibrated (Right) controller.
				TriggerDoubleHapticPulseOnHand(false, 0.075f, 0.090f, 160.0f, 1.0f);
			}
			if (ev.finishedLeftHandCal)
			{
				// Double confirmation buzz on the calibrated (Left) controller.
				TriggerDoubleHapticPulseOnHand(true, 0.075f, 0.090f, 160.0f, 1.0f);
			}
		}
		else
		{
			TriggerHapticPulseOnHand(ev.finishedLeftHandCal && !ev.finishedRightHandCal, 1200, 0.35f);
		}

		// Suppress any still-held calibration buttons until fully released so exiting never triggers gameplay/menu actions.
		if (PressedDigitalAction(m_LeftHanded ? m_ActionLeftTrigger : m_ActionRightTrigger))
			m_SuppressPrimaryAttackUntilRelease = true;
		if (PressedDigitalAction(m_LeftHanded ? m_ActionRightTrigger : m_ActionLeftTrigger))
			m_SuppressFlashlightTriggerUntilRelease = true;
		if (IsPauseActionDown() || IsMenuBackActionDown())
			m_SuppressPauseUntilRelease = true;
	}

	if (!s_HasPrevStickLeftHanded || s_PrevStickLeftHanded != m_LeftHanded)
	{
		s_HasPrevStickLeftHanded = true;
		s_PrevStickLeftHanded = m_LeftHanded;
		s_SprintClickWasDown = false;
		s_SprintClickSawOther = false;
		s_SprintClickSuppressUntilRelease = ctlMap.sprintOnLeftStickClick ? leftStickClick : rightStickClick;
		s_FlashClickWasDown = false;
		s_FlashClickHoldMs = 0.0f;
		s_FlashClickSawOther = false;
		s_FlashClickSuppressUntilRelease = ctlMap.flashOnLeftStickClick ? leftStickClick : rightStickClick;
	}

	const bool sprintStickDown = ctlMap.sprintOnLeftStickClick ? leftStickClick : rightStickClick;
	const bool sprintSuppressEv = ctlMap.sprintOnLeftStickClick ? ev.suppressLeftStickStandalone : ev.suppressRightStickStandalone;
	if (sprintSuppressEv)
	{
		s_SprintClickWasDown = false;
		s_SprintClickSawOther = true;
		if (sprintStickDown)
			s_SprintClickSuppressUntilRelease = true;
	}

	// 2. R3 standalone tap -> Cycle Camera Flash mode (Off -> Auto -> On -> Off) and persist
	// (gameplay only; L3 stays Sprint on the movement stick in both right- and left-handed modes).
	// Block and reset whenever gameplay actions are disallowed or any Calibration UI /
	// active hand calibration is open.
	const bool flashStickDown = ctlMap.flashOnLeftStickClick ? leftStickClick : rightStickClick;
	const bool flashOtherStickDown = ctlMap.flashOnLeftStickClick ? rightStickClick : leftStickClick;
	const bool flashSuppressEv = ctlMap.flashOnLeftStickClick ? ev.suppressLeftStickStandalone : ev.suppressRightStickStandalone;
	const bool allowFlashCycle = allowGameplayOnlyActions &&
		!ev.activeHandCalibration && !m_IsCalibrating && !m_CalStudioPinned && !m_CalStudioClosedThisFrame;
	if (!allowFlashCycle)
	{
		s_FlashClickWasDown = false;
		s_FlashClickHoldMs = 0.0f;
		s_FlashClickSawOther = false;
		if (PressedDigitalAction(ctlMap.flashOnLeftStickClick ? m_ActionLeftStickClick : m_ActionRightStickClick))
			s_FlashClickSuppressUntilRelease = true;
	}
	else
	{
		if (s_FlashClickSuppressUntilRelease && !flashStickDown)
			s_FlashClickSuppressUntilRelease = false;

		if (flashSuppressEv)
		{
			s_FlashClickWasDown = false;
			s_FlashClickHoldMs = 0.0f;
			s_FlashClickSawOther = true;
			if (flashStickDown)
				s_FlashClickSuppressUntilRelease = true;
		}
		else if (!s_FlashClickSuppressUntilRelease)
		{
			if (flashStickDown)
			{
				if (!s_FlashClickWasDown)
				{
					s_FlashClickWasDown = true;
					s_FlashClickHoldMs = 0.0f;
					s_FlashClickSawOther = flashOtherStickDown;
				}
				s_FlashClickHoldMs += deltaTime;
				if (flashOtherStickDown)
					s_FlashClickSawOther = true;
			}
			else if (s_FlashClickWasDown)
			{
				if (!s_FlashClickSawOther && !flashOtherStickDown &&
					s_FlashClickHoldMs > 0.0f && s_FlashClickHoldMs < 450.0f &&
					!m_RightHandEmpty && !m_PhoneEquipped)
				{
					switch (m_CameraFlashMode)
					{
					case CameraFlashMode::Off:  m_CameraFlashMode = CameraFlashMode::Auto; break;
					case CameraFlashMode::Auto: m_CameraFlashMode = CameraFlashMode::On;   break;
					case CameraFlashMode::On:
					default:                    m_CameraFlashMode = CameraFlashMode::Off;  break;
					}

					float flashHapticAmp = 0.55f;
					if (m_CameraFlashMode == CameraFlashMode::Off)
						flashHapticAmp = 0.25f;
					else if (m_CameraFlashMode == CameraFlashMode::On)
						flashHapticAmp = 0.85f;
					TriggerHapticPulseOnHand(m_LeftHanded, 800, flashHapticAmp);

					if (m_Game && m_Game->m_EngineClient &&
						m_Game->m_EngineClient->IsInGame() &&
						!m_Game->m_EngineClient->IsLevelMainMenuBackground() &&
						!m_Game->m_EngineClient->IsPaused())
					{
						m_Game->m_EngineClient->ClientCmd_Unrestricted("play items/camera/focus.wav");
					}
					SaveConfigFile();
				}
				s_FlashClickWasDown = false;
				s_FlashClickHoldMs = 0.0f;
				s_FlashClickSawOther = false;
			}
		}
	}

	m_IsCalibrating = ev.activeHandCalibration;
	return m_IsCalibrating;
}

void VR::HandleMovementAndToolInput(float deltaTime)
{
	const bool leftStickClick = PressedDigitalAction(m_ActionLeftStickClick);
	const bool rightStickClick = PressedDigitalAction(m_ActionRightStickClick);

	vr::InputAnalogActionData_t analogActionData{};
	bool stickJump = false;
	bool stickDownNow = false;

	if (GetAnalogActionData(m_ActionTurn, analogActionData))
	{
		float yawDelta = 0.0f;
		if (m_SnapTurning)
		{
			if (!m_PressedTurn && analogActionData.x > 0.55f)
			{
				yawDelta = -m_SnapTurnAngle;
				m_PressedTurn = true;
			}
			else if (!m_PressedTurn && analogActionData.x < -0.55f)
			{
				yawDelta = m_SnapTurnAngle;
				m_PressedTurn = true;
			}
			else if (analogActionData.x < 0.3f && analogActionData.x > -0.3f)
			{
				m_PressedTurn = false;
			}
		}
		else
		{
			constexpr float deadzone = 0.22f;
			if (std::fabs(analogActionData.x) > deadzone)
			{
				const float xNormalized = (std::fabs(analogActionData.x) - deadzone) / (1.0f - deadzone);
				yawDelta = ((analogActionData.x > deadzone) ? -1.0f : 1.0f) * m_TurnSpeed * deltaTime * xNormalized;
			}
		}

		if (yawDelta != 0.0f)
		{
			RotateYawAroundHmd(yawDelta);
		}
		else
		{
			m_RotationOffset.y -= 360.0f * std::floor(m_RotationOffset.y / 360.0f);
		}

		if (analogActionData.y > 0.60f)
			stickJump = true;
		else if (analogActionData.y < -0.60f)
			stickDownNow = true;
	}

	m_StickJumpActive = stickJump;

	if (stickDownNow && !m_WasStickDown)
		m_StickCrouchActive = !m_StickCrouchActive;
	m_WasStickDown = stickDownNow;

	const auto ctlMap = GetNonStickControlMapping();
	const bool sprintStickClick = ctlMap.sprintOnLeftStickClick ? leftStickClick : rightStickClick;
	const bool otherStickForSprint = ctlMap.sprintOnLeftStickClick ? rightStickClick : leftStickClick;
	if (s_SprintClickSuppressUntilRelease && !sprintStickClick)
		s_SprintClickSuppressUntilRelease = false;
	if (!s_SprintClickSuppressUntilRelease)
	{
		if (sprintStickClick)
		{
			if (!s_SprintClickWasDown)
			{
				s_SprintClickWasDown = true;
				s_SprintClickSawOther = otherStickForSprint || m_StickChordHandled || (m_StickChordHoldMs > 0.0f);
			}
			else if (otherStickForSprint || m_StickChordHandled || (m_StickChordHoldMs > 0.0f))
			{
				s_SprintClickSawOther = true;
			}
		}
		else if (s_SprintClickWasDown)
		{
			if (!s_SprintClickSawOther && !otherStickForSprint && !m_StickChordHandled)
				m_SprintActive = !m_SprintActive;
			s_SprintClickWasDown = false;
			s_SprintClickSawOther = false;
		}
	}

	vr::InputAnalogActionData_t walkData{};
	if (GetAnalogActionData(m_ActionWalk, walkData))
	{
		if (std::fabs(walkData.x) < 0.20f && std::fabs(walkData.y) < 0.20f)
			m_SprintActive = false;
	}

	auto updateHoldCommand = [&](bool isDown, bool& wasDown, const char* downCmd, const char* upCmd) {
		if (isDown != wasDown)
		{
			m_Game->ClientCmd_Unrestricted(isDown ? downCmd : upCmd);
			wasDown = isDown;
		}
	};

	updateHoldCommand(m_SprintActive, m_WasSprinting, "+speed", "-speed");

	// Tool triggers follow the hand carrying the tool (Camera/Phone vs Flashlight).
	vr::VRActionHandle_t& camTrigAct = m_LeftHanded ? m_ActionLeftTrigger : m_ActionRightTrigger;
	const bool camCalCharging = m_LeftHanded ? m_HoldingCalChordLeft : m_HoldingCalChordRight;
	const float camTrigAnalog = m_LeftHanded
		? (m_HasLeftControllerState ? m_LeftControllerState.rAxis[1].x : 0.0f)
		: (m_HasRightControllerState ? m_RightControllerState.rAxis[1].x : 0.0f);
	const bool rawPrimaryAttackDown = PressedDigitalAction(camTrigAct);
	if (m_SuppressPrimaryAttackUntilRelease && !rawPrimaryAttackDown && camTrigAnalog < 0.25f)
		m_SuppressPrimaryAttackUntilRelease = false;
	const bool primaryAttackDown = !m_SuppressPrimaryAttackUntilRelease && !camCalCharging && rawPrimaryAttackDown;
	updateHoldCommand(primaryAttackDown, m_WasPrimaryAttack, "+attack", "-attack");

	const bool holsterMode = IsHolsterMode();
	const bool isViveWands = IsCachedViveController(this);
	const bool isWmr = IsCachedWmrController(this);

	const bool cameraActiveForZoom = (!m_RightHandEmpty && !m_PhoneEquipped);
	if (!cameraActiveForZoom)
	{
		m_CameraZoomTarget = 1.0f;
		m_CameraZoomFactor = 1.0f;
	}

	auto stepCameraZoom = [&]() {
		if (m_CameraZoomTarget < 1.35f)
			m_CameraZoomTarget = 1.6f;
		else if (m_CameraZoomTarget < 2.10f)
			m_CameraZoomTarget = 2.5f;
		else
			m_CameraZoomTarget = 1.0f;

		const float tickAmp = (m_CameraZoomTarget > 2.0f) ? 0.65f : ((m_CameraZoomTarget > 1.2f) ? 0.48f : 0.32f);
		TriggerHapticPulseOnHand(m_LeftHanded, 650, tickAmp);
	};

	const bool rawAltFireDown = IsCameraZoomActionDown();
	if (m_SuppressAltFireUntilRelease && !rawAltFireDown)
		m_SuppressAltFireUntilRelease = false;
	const bool altFireCalCharging = ctlMap.mirroredFaceButtons ? m_HoldingCalChordRight : m_HoldingCalChordLeft;
	const bool altFireDown = !m_SuppressAltFireUntilRelease && !altFireCalCharging && rawAltFireDown;
	if (cameraActiveForZoom)
	{
		if (altFireDown && !m_WasAltFireRaw)
			stepCameraZoom();
		updateHoldCommand(false, m_WasAltFireCmd, "+attack2", "-attack2");
	}
	else
	{
		updateHoldCommand(altFireDown, m_WasAltFireCmd, "+attack2", "-attack2");
	}
	m_WasAltFireRaw = altFireDown;

	updateHoldCommand(stickJump, m_WasJump, "+jump", "-jump");
	updateHoldCommand(IsAnyCrouchActive(), m_WasCrouch, "+duck", "-duck");

	if (isViveWands && !holsterMode)
	{
		// Vive Wands (Classic Mode): Left App-Menu (m_ActionPause) short tap (> 0s, < 0.45s on release) triggers Pause;
		// long hold (>= 0.45s) toggles the physical Left hand's tool (Flashlight when right-handed, Camera when left-handed).
		s_WasFlashlightBtnDown = false;
		m_FlashlightReloadTriggered = false;
		const bool rawViveLeftMenuDown = PressedDigitalAction(m_ActionPause);
		if (m_SuppressPauseUntilRelease && !rawViveLeftMenuDown)
			m_SuppressPauseUntilRelease = false;
		const bool viveLeftMenuDown = !m_SuppressPauseUntilRelease && rawViveLeftMenuDown;
		if (viveLeftMenuDown)
		{
			m_FlashlightBtnHoldMs += deltaTime;
			if (!s_ViveLeftMenuLongHandled && m_FlashlightBtnHoldMs >= 450.0f)
			{
				s_ViveLeftMenuLongHandled = true;
				if (m_LeftHanded)
				{
					if (m_RightHandEmpty)
						m_Game->ClientCmd_Unrestricted("use infra_camera");
					else
						m_Game->ClientCmd_Unrestricted("use infra_hands");
				}
				else
				{
					m_FlashlightEquipped = !m_FlashlightEquipped;
					m_FlashlightBeamOn = false;
				}
				TriggerHapticPulseOnHand(true, 1200, 0.6f);
			}
		}
		else
		{
			if (!m_SuppressPauseUntilRelease && m_FlashlightBtnHoldMs > 0.0f && !s_ViveLeftMenuLongHandled)
				TogglePauseMenu(this);
			m_FlashlightBtnHoldMs = 0.0f;
			s_ViveLeftMenuLongHandled = false;
		}
	}
	else
	{
		vr::VRActionHandle_t& equipFlashlightAct = isWmr
			? (m_LeftHanded ? m_ActionEquipCamera : m_ActionEquipFlashlight)
			: GetFaceButtonActionHandle(ctlMap.equipOrFlipFlashlight);
		const bool flashlightStickConflict = m_LeftHanded ? rightStickClick : leftStickClick;
		const bool rawFlashlightDown = PressedDigitalAction(equipFlashlightAct) && !flashlightStickConflict;
		if (m_SuppressFlashlightUntilRelease && !rawFlashlightDown)
			m_SuppressFlashlightUntilRelease = false;
		const bool flashlightBtnDown = !m_SuppressFlashlightUntilRelease && rawFlashlightDown;
		const bool flashlightEdgePressed = flashlightBtnDown && !s_WasFlashlightBtnDown;
		s_WasFlashlightBtnDown = flashlightBtnDown;

		if (holsterMode)
		{
			if (!isViveWands && flashlightEdgePressed && m_FlashlightEquipped)
			{
				m_FlashlightOverhandGrip = !m_FlashlightOverhandGrip;
				TriggerHapticPulseOnHand(!m_LeftHanded, 800, 0.55f);
			}
			m_FlashlightBtnHoldMs = 0.0f;
			m_FlashlightReloadTriggered = false;
			s_ViveLeftMenuLongHandled = false;
		}
		else
		{
			if (flashlightBtnDown)
			{
				m_FlashlightBtnHoldMs += deltaTime;
				if (!m_FlashlightReloadTriggered && m_FlashlightBtnHoldMs >= 450.0f)
				{
					m_FlashlightReloadTriggered = true;
					m_PendingFlashlightReload = true;
					TriggerHapticPulseOnHand(!m_LeftHanded, 2500, 0.7f);
				}
			}
			else
			{
				if (!m_SuppressFlashlightUntilRelease && m_FlashlightBtnHoldMs > 0.0f && !m_FlashlightReloadTriggered)
				{
					m_FlashlightEquipped = !m_FlashlightEquipped;
					m_FlashlightBeamOn = false;
				}
				m_FlashlightBtnHoldMs = 0.0f;
				m_FlashlightReloadTriggered = false;
			}
		}
	}

	vr::VRActionHandle_t& flashlightTrigAct = m_LeftHanded ? m_ActionRightTrigger : m_ActionLeftTrigger;
	const bool flCalCharging = m_LeftHanded ? m_HoldingCalChordRight : m_HoldingCalChordLeft;
	const float flTrigAnalog = m_LeftHanded
		? (m_HasRightControllerState ? m_RightControllerState.rAxis[1].x : 0.0f)
		: (m_HasLeftControllerState ? m_LeftControllerState.rAxis[1].x : 0.0f);
	const bool rawLeftTrigDown = PressedDigitalAction(flashlightTrigAct);
	if (m_SuppressFlashlightTriggerUntilRelease && !rawLeftTrigDown && flTrigAnalog < 0.25f)
		m_SuppressFlashlightTriggerUntilRelease = false;
	const bool leftTrigDown = !m_SuppressFlashlightTriggerUntilRelease && !flCalCharging && rawLeftTrigDown;

	if (!m_FlashlightEquipped)
	{
		m_FlashlightTriggerHeld = false;
		m_FlashlightTriggerTurnedOnBeam = false;
		m_FlashlightBoostTriggered = false;
		m_FlashlightTriggerHoldMs = 0.0f;
	}
	else if (!m_HasSuperFlashlight)
	{
		if (leftTrigDown && !m_FlashlightTriggerHeld)
			m_FlashlightBeamOn = !m_FlashlightBeamOn;
		m_FlashlightTriggerHeld = leftTrigDown;
		m_FlashlightTriggerTurnedOnBeam = false;
		m_FlashlightBoostTriggered = false;
		m_FlashlightTriggerHoldMs = 0.0f;
	}
	else
	{
		if (leftTrigDown)
		{
			if (!m_FlashlightTriggerHeld)
			{
				m_FlashlightTriggerHeld = true;
				m_FlashlightTriggerHoldMs = 0.0f;
				m_FlashlightBoostTriggered = false;
				if (!m_FlashlightBeamOn)
				{
					m_FlashlightBeamOn = true;
					m_FlashlightTriggerTurnedOnBeam = true;
				}
				else
				{
					m_FlashlightTriggerTurnedOnBeam = false;
				}
			}
			m_FlashlightTriggerHoldMs += deltaTime;
			if (!m_FlashlightBoostTriggered && m_FlashlightTriggerHoldMs >= 1000.0f)
			{
				m_FlashlightBoostTriggered = true;
				m_PendingFlashlightBoost = true;
			}
		}
		else if (m_FlashlightTriggerHeld)
		{
			if (!m_FlashlightBoostTriggered && !m_FlashlightTriggerTurnedOnBeam)
				m_FlashlightBeamOn = false;
			m_FlashlightTriggerHeld = false;
			m_FlashlightTriggerTurnedOnBeam = false;
			m_FlashlightBoostTriggered = false;
			m_FlashlightTriggerHoldMs = 0.0f;
		}
	}

	const bool leftGripDown  = PressedDigitalAction(m_ActionLeftGrip);
	const bool rightGripDown = PressedDigitalAction(m_ActionRightGrip);
	if (!m_IsHoldingObject)
	{
		if (leftGripDown && !rightGripDown)
			m_UseWithLeftHand = !m_LeftHanded;
		else if (rightGripDown && !leftGripDown)
			m_UseWithLeftHand = m_LeftHanded;
	}

	const bool debouncedUseDown = !(m_HoldingCalChordLeft || m_HoldingCalChordRight) && VRGrab::IsDebouncedUseGripDown(this);
	updateHoldCommand(debouncedUseDown, m_WasUse, "+use", "-use");

	if (isViveWands && holsterMode)
	{
		const bool rawViveRightMenuDown = PressedDigitalAction(m_ActionEquipCamera);
		if (m_SuppressViveRightMenuUntilRelease && !rawViveRightMenuDown)
			m_SuppressViveRightMenuUntilRelease = false;
		const bool viveRightMenuDown = !m_SuppressViveRightMenuUntilRelease && rawViveRightMenuDown;
		if (viveRightMenuDown && !s_WasViveRightMenuDown)
		{
			if (cameraActiveForZoom)
			{
				stepCameraZoom();
			}
			else if (m_FlashlightEquipped)
			{
				m_FlashlightOverhandGrip = !m_FlashlightOverhandGrip;
				TriggerHapticPulseOnHand(!m_LeftHanded, 800, 0.55f);
			}
		}
		s_WasViveRightMenuDown = viveRightMenuDown;
		m_CameraBtnHoldMs = 0.0f;
		m_CameraReloadTriggered = false;
	}
	else if (isViveWands && !holsterMode)
	{
		// Vive Wands (Classic Mode): Right App-Menu (m_ActionEquipCamera) short tap toggles physical Right hand's tool;
		// hold >= 0.45s smart-reloads whichever tool(s) are currently equipped (fallback: physical Right hand's tool).
		s_WasViveRightMenuDown = false;
		const bool rawRightMenuDown = PressedDigitalAction(m_ActionEquipCamera);
		bool& rightMenuSuppress = m_LeftHanded ? m_SuppressFlashlightUntilRelease : m_SuppressCameraUntilRelease;
		if (rightMenuSuppress && !rawRightMenuDown)
			rightMenuSuppress = false;
		const bool rightMenuDown = !rightMenuSuppress && rawRightMenuDown;
		if (rightMenuDown)
		{
			m_CameraBtnHoldMs += deltaTime;
			if (!m_CameraReloadTriggered && m_CameraBtnHoldMs >= 450.0f)
			{
				m_CameraReloadTriggered = true;
				bool triggeredAny = false;
				if (cameraActiveForZoom)
				{
					m_PendingCameraReload = true;
					m_CameraReloadTicks = 10;
					TriggerHapticPulseOnHand(m_LeftHanded, 2500, 0.7f);
					triggeredAny = true;
				}
				if (m_FlashlightEquipped)
				{
					m_PendingFlashlightReload = true;
					TriggerHapticPulseOnHand(!m_LeftHanded, 2500, 0.7f);
					triggeredAny = true;
				}
				if (!triggeredAny)
				{
					if (m_LeftHanded)
					{
						m_PendingFlashlightReload = true;
						TriggerHapticPulseOnHand(false, 2500, 0.7f);
					}
					else
					{
						m_PendingCameraReload = true;
						m_CameraReloadTicks = 10;
						TriggerHapticPulseOnHand(false, 2500, 0.7f);
					}
				}
			}
		}
		else
		{
			if (!rightMenuSuppress && m_CameraBtnHoldMs > 0.0f && !m_CameraReloadTriggered)
			{
				if (m_LeftHanded)
				{
					m_FlashlightEquipped = !m_FlashlightEquipped;
					m_FlashlightBeamOn = false;
				}
				else
				{
					if (m_RightHandEmpty)
						m_Game->ClientCmd_Unrestricted("use infra_camera");
					else
						m_Game->ClientCmd_Unrestricted("use infra_hands");
				}
			}
			m_CameraBtnHoldMs = 0.0f;
			m_CameraReloadTriggered = false;
		}
	}
	else
	{
		s_WasViveRightMenuDown = false;
		vr::VRActionHandle_t& equipCameraAct = isWmr
			? (m_LeftHanded ? m_ActionEquipFlashlight : m_ActionEquipCamera)
			: GetFaceButtonActionHandle(ctlMap.equipCamera);
		const bool equipCamCalCharging = ctlMap.mirroredFaceButtons ? m_HoldingCalChordLeft : m_HoldingCalChordRight;
		const bool physicalCameraBtnDown = PressedDigitalAction(equipCameraAct);
		if (m_SuppressCameraUntilRelease && !physicalCameraBtnDown)
			m_SuppressCameraUntilRelease = false;

		if (holsterMode)
		{
			m_CameraBtnHoldMs = 0.0f;
			m_CameraReloadTriggered = false;
		}
		else
		{
			bool wmrZoomSuppress = false;
			if (isWmr && m_LeftHanded && cameraActiveForZoom)
			{
				vr::InputAnalogActionData_t leftTpData{};
				if (GetAnalogActionData(m_ActionLeftTrackpad, leftTpData) && leftTpData.bActive &&
				    std::fabs(leftTpData.y) > 0.25f)
				{
					wmrZoomSuppress = true;
				}
			}
			const bool rawCameraBtnDown = physicalCameraBtnDown && !wmrZoomSuppress && !equipCamCalCharging;
			const bool cameraBtnDown = !m_SuppressCameraUntilRelease && rawCameraBtnDown;
			if (cameraBtnDown)
			{
				m_CameraBtnHoldMs += deltaTime;
				if (!m_CameraReloadTriggered && m_CameraBtnHoldMs >= 450.0f)
				{
					m_CameraReloadTriggered = true;
					m_PendingCameraReload = true;
					m_CameraReloadTicks = 10;
					TriggerHapticPulseOnHand(m_LeftHanded, 2500, 0.7f);
				}
			}
			else
			{
				if (!m_SuppressCameraUntilRelease && !wmrZoomSuppress && m_CameraBtnHoldMs > 0.0f && !m_CameraReloadTriggered)
				{
					if (m_RightHandEmpty)
						m_Game->ClientCmd_Unrestricted("use infra_camera");
					else
						m_Game->ClientCmd_Unrestricted("use infra_hands");
				}
				m_CameraBtnHoldMs = 0.0f;
				m_CameraReloadTriggered = false;
			}
		}
	}
}

void VR::SyncTouchpadInteractions(float deltaTime)
{
	const auto currentTime = std::chrono::steady_clock::now();
	const bool cameraActiveForZoom = (!m_RightHandEmpty && !m_PhoneEquipped);

	const bool isWmr = IsCachedWmrController(this);
	const bool holsterMode = IsHolsterMode();

	// Camera touchpad (zoom + quick reload) and Flashlight touchpad (battery reload + overhand grip) follow tool hands.
	const vr::ETrackedControllerRole camTpRole = m_LeftHanded
		? vr::TrackedControllerRole_LeftHand
		: vr::TrackedControllerRole_RightHand;
	vr::VRActionHandle_t& camTpAct = m_LeftHanded ? m_ActionLeftTrackpad : m_ActionRightTrackpad;
	vr::VRActionHandle_t& camReloadAct = m_LeftHanded ? m_ActionReloadFlashlight : m_ActionReloadCamera;
	const vr::ETrackedControllerRole flTpRole = m_LeftHanded
		? vr::TrackedControllerRole_RightHand
		: vr::TrackedControllerRole_LeftHand;
	vr::VRActionHandle_t& flTpAct = m_LeftHanded ? m_ActionRightTrackpad : m_ActionLeftTrackpad;
	vr::VRActionHandle_t& flReloadAct = m_LeftHanded ? m_ActionReloadCamera : m_ActionReloadFlashlight;

	auto readTouchpadAxis = [&](vr::ETrackedControllerRole role, vr::VRActionHandle_t tpAction,
	                            TouchpadAxisFilter& filter,
	                            float& outX, float& outY, bool& outTouching, bool& outPadPressed, bool& outNonZero) {
		outX = 0.0f;
		outY = 0.0f;
		outTouching = false;
		outPadPressed = false;
		outNonZero = false;

		if (tpAction != vr::k_ulInvalidActionHandle)
		{
			vr::InputAnalogActionData_t tpData{};
			if (GetAnalogActionData(tpAction, tpData) && tpData.bActive)
			{
				const bool hasCtrlState = (role == vr::TrackedControllerRole_LeftHand) ? m_HasLeftControllerState : m_HasRightControllerState;
				const vr::VRControllerState_t& ctrlState = (role == vr::TrackedControllerRole_LeftHand) ? m_LeftControllerState : m_RightControllerState;
				bool hwPadTouched = false;
				if (hasCtrlState && isWmr)
				{
					const uint64_t padMask = vr::ButtonMaskFromId(vr::k_EButton_SteamVR_Touchpad);
					outPadPressed = ((ctrlState.ulButtonPressed & padMask) != 0);
					hwPadTouched  = ((ctrlState.ulButtonTouched & padMask) != 0);
				}

				if (std::fabs(tpData.x) > 0.001f || std::fabs(tpData.y) > 0.001f)
				{
					outX = tpData.x;
					outY = tpData.y;
					outNonZero = true;
					if (std::fabs(outX - filter.prevX) < 0.0002f && std::fabs(outY - filter.prevY) < 0.0002f)
						filter.unchangedFrames++;
					else
						filter.unchangedFrames = 0;
					filter.prevX = outX;
					filter.prevY = outY;
					if (hwPadTouched || filter.unchangedFrames <= 10)
						outTouching = true;
				}
				else
				{
					filter.unchangedFrames = 0;
					if (hwPadTouched)
					{
						outX = tpData.x;
						outY = tpData.y;
						outTouching = true;
					}
				}
			}
			else
			{
				filter.unchangedFrames = 0;
			}
		}
	};

	static bool s_PrevTpLeftHanded = m_LeftHanded;
	static InventoryMode s_PrevTpInvMode = m_InventoryMode;
	if (s_PrevTpLeftHanded != m_LeftHanded || s_PrevTpInvMode != m_InventoryMode)
	{
		s_PrevTpLeftHanded = m_LeftHanded;
		s_PrevTpInvMode = m_InventoryMode;
		ResetTouchpadStates(this);
	}

	auto checkTouchpadSwipeDown = [&](vr::ETrackedControllerRole role, vr::VRActionHandle_t tpAction, vr::VRActionHandle_t discreteAction,
	                                  TouchpadSwipeState& st) -> bool {
		float tpX = 0.0f, tpY = 0.0f;
		bool touching = false;
		bool padPressed = false;
		bool nonZero = false;
		readTouchpadAxis(role, tpAction, st.axisFilter, tpX, tpY, touching, padPressed, nonZero);

		const bool padJustPressed = padPressed && !st.wasPadPressed;
		st.wasPadPressed = padPressed;

		const bool camZoomActiveOnPad = cameraActiveForZoom && (role == camTpRole);
		if (discreteAction != vr::k_ulInvalidActionHandle && PressedDigitalAction(discreteAction, true) &&
		    (!camZoomActiveOnPad || tpY <= -0.55f))
		{
			st.swipeTriggered = true;
			st.minY = tpY;
			st.lastTriggerTime = currentTime;
			TriggerHapticPulseOnHand(role == vr::TrackedControllerRole_LeftHand, 2200, 0.65f);
			return true;
		}

		const bool suppressCenterClick = (role == vr::TrackedControllerRole_LeftHand) && (isWmr || !holsterMode);
		const float clickMaxY = camZoomActiveOnPad ? -0.55f : (suppressCenterClick ? -0.35f : 0.20f);
		if (padJustPressed && tpY <= clickMaxY)
		{
			st.swipeTriggered = true;
			st.minY = tpY;
			st.lastTriggerTime = currentTime;
			TriggerHapticPulseOnHand(role == vr::TrackedControllerRole_LeftHand, 2200, 0.65f);
			return true;
		}

		// When the DSLR Camera is actively held in Classic Mode, reserve trackpad touch-slides
		// exclusively for smooth LCD zooming so zooming out never triggers IN_RELOAD.
		// Quick-reloading the Camera remains available via bottom-third trackpad click (<= -0.55)
		// or holding the Camera equip button (A / Right App-Menu) for 0.45s.
		if (camZoomActiveOnPad)
		{
			st.wasTouching = false;
			st.swipeTriggered = false;
			return false;
		}

		if (touching)
		{
			st.lastTouchTime = currentTime;
			if (!st.wasTouching)
			{
				st.wasTouching = true;
				st.peakY = tpY;
				st.minY = tpY;
				st.swipeTriggered = false;
			}
			else if (st.swipeTriggered)
			{
				if (tpY < st.minY)
					st.minY = tpY;
				const float msSinceTrigger = std::chrono::duration<float, std::milli>(currentTime - st.lastTriggerTime).count();
				if ((tpY - st.minY) >= 0.06f || (msSinceTrigger > 300.0f && tpY > st.peakY))
				{
					st.swipeTriggered = false;
					st.peakY = tpY;
					st.minY = tpY;
				}
			}
			else
			{
				if (tpY > st.peakY)
					st.peakY = tpY;
				if ((st.peakY - tpY) >= 0.12f)
				{
					st.swipeTriggered = true;
					st.minY = tpY;
					st.lastTriggerTime = currentTime;
					TriggerHapticPulseOnHand(role == vr::TrackedControllerRole_LeftHand, 2200, 0.65f);
					return true;
				}
			}
		}
		else if (st.wasTouching)
		{
			const float msSinceTouch = std::chrono::duration<float, std::milli>(currentTime - st.lastTouchTime).count();
			if (msSinceTouch > 180.0f)
			{
				st.wasTouching = false;
				st.swipeTriggered = false;
			}
		}
		return false;
	};

	const bool quickReloadActive = IsClassicMode();
	bool reloadedThisFrame = false;
	if (quickReloadActive && checkTouchpadSwipeDown(camTpRole, camTpAct, camReloadAct, s_RightTpState))
	{
		m_PendingCameraReload = true;
		m_CameraReloadTicks = 10;
		reloadedThisFrame = true;
		if (isWmr && camTpRole == vr::TrackedControllerRole_LeftHand)
			m_CameraReloadTriggered = true;
	}

	{
		if (cameraActiveForZoom && !reloadedThisFrame)
		{
			float tpX = 0.0f, tpY = 0.0f;
			bool touching = false;
			bool padPressed = false;
			bool nonZero = false;
			readTouchpadAxis(camTpRole, camTpAct, s_RightTpZoom.axisFilter, tpX, tpY, touching, padPressed, nonZero);

			const float dtSec = std::clamp(deltaTime * 0.001f, 0.0f, 0.05f);
			const float prevZoom = m_CameraZoomTarget;

			if (touching)
			{
				s_RightTpZoom.lastTouchTime = currentTime;
				if (!s_RightTpZoom.wasTouching)
				{
					s_RightTpZoom.wasTouching = true;
					s_RightTpZoom.hasPrevY = nonZero;
					s_RightTpZoom.prevY = tpY;
					s_RightTpZoom.lastDetent = static_cast<int>(std::floor(m_CameraZoomTarget * 4.0f + 0.001f));
				}
				else if (!s_RightTpZoom.hasPrevY)
				{
					if (nonZero)
					{
						s_RightTpZoom.hasPrevY = true;
						s_RightTpZoom.prevY = tpY;
					}
				}
				else if (padPressed && std::fabs(tpY) > 0.25f)
				{
					const float dir = (tpY > 0.0f) ? 1.0f : -1.0f;
					m_CameraZoomTarget = std::clamp(m_CameraZoomTarget + dir * 1.45f * dtSec, 1.0f, 3.0f);
					s_RightTpZoom.prevY = tpY;
				}
				else
				{
					const float dy = tpY - s_RightTpZoom.prevY;
					if (std::fabs(dy) >= 0.004f && std::fabs(dy) < 0.65f)
					{
						m_CameraZoomTarget = std::clamp(m_CameraZoomTarget + dy * 1.65f, 1.0f, 3.0f);
						s_RightTpZoom.prevY = tpY;
					}
					else if (std::fabs(dy) >= 0.65f)
					{
						s_RightTpZoom.prevY = tpY;
					}
				}
			}
			else if (s_RightTpZoom.wasTouching)
			{
				const float msSinceTouch = std::chrono::duration<float, std::milli>(currentTime - s_RightTpZoom.lastTouchTime).count();
				if (msSinceTouch > 180.0f)
				{
					s_RightTpZoom.wasTouching = false;
					s_RightTpZoom.hasPrevY = false;
				}
			}

			if (std::fabs(m_CameraZoomTarget - prevZoom) > 1e-4f)
			{
				const int detent = static_cast<int>(std::floor(m_CameraZoomTarget * 4.0f + 0.001f));
				if (detent != s_RightTpZoom.lastDetent)
				{
					s_RightTpZoom.lastDetent = detent;
					TriggerHapticPulseOnHand(m_LeftHanded, 420, 0.28f);
				}
			}
		}
		else
		{
			s_RightTpZoom.wasTouching = false;
			s_RightTpZoom.hasPrevY = false;
		}

		if (cameraActiveForZoom)
		{
			const float dtSec = std::clamp(deltaTime * 0.001f, 0.0f, 0.05f);
			const float blend = 1.0f - std::exp(-16.0f * dtSec);
			m_CameraZoomFactor += (m_CameraZoomTarget - m_CameraZoomFactor) * blend;
			if (std::fabs(m_CameraZoomTarget - m_CameraZoomFactor) < 0.002f)
				m_CameraZoomFactor = m_CameraZoomTarget;
		}
	}

	if (quickReloadActive && checkTouchpadSwipeDown(flTpRole, flTpAct, flReloadAct, s_LeftTpState))
	{
		m_PendingFlashlightReload = true;
		s_LastLeftSwipeDownTime = currentTime;
		if (isWmr && flTpRole == vr::TrackedControllerRole_LeftHand)
			m_FlashlightReloadTriggered = true;
	}

	{
		float tpX = 0.0f, tpY = 0.0f;
		bool touching = false;
		bool padPressed = false;
		bool nonZero = false;
		TouchpadAxisFilter upFilter{ s_LeftTpUpState.prevX, s_LeftTpUpState.prevY, s_LeftTpUpState.unchangedFrames };
		readTouchpadAxis(flTpRole, flTpAct, upFilter, tpX, tpY, touching, padPressed, nonZero);
		s_LeftTpUpState.prevX = upFilter.prevX;
		s_LeftTpUpState.prevY = upFilter.prevY;
		s_LeftTpUpState.unchangedFrames = upFilter.unchangedFrames;

		if (touching)
		{
			s_LeftTpUpState.lastTouchTime = currentTime;
			if (!s_LeftTpUpState.wasTouching)
			{
				s_LeftTpUpState.wasTouching = true;
				s_LeftTpUpState.swipeTriggered = false;
				s_LeftTpUpState.hasStartY = nonZero;
				s_LeftTpUpState.zeroFrames = nonZero ? 0 : 1;
				s_LeftTpUpState.startY = tpY;
				s_LeftTpUpState.peakY = tpY;
			}
			else if (!s_LeftTpUpState.hasStartY)
			{
				if (nonZero || ++s_LeftTpUpState.zeroFrames >= 2)
				{
					s_LeftTpUpState.hasStartY = true;
					s_LeftTpUpState.startY = tpY;
					s_LeftTpUpState.peakY = tpY;
				}
			}
			else
			{
				if (tpY > s_LeftTpUpState.peakY)
					s_LeftTpUpState.peakY = tpY;

				const float msSinceUp   = std::chrono::duration<float, std::milli>(currentTime - s_LeftTpUpState.lastTriggerTime).count();
				const float msSinceDown = std::chrono::duration<float, std::milli>(currentTime - s_LastLeftSwipeDownTime).count();
				if (!s_LeftTpUpState.swipeTriggered)
				{
					if (m_FlashlightEquipped && (tpY - s_LeftTpUpState.startY) > 0.45f &&
						msSinceUp >= 350.0f && msSinceDown >= 350.0f)
					{
						m_FlashlightOverhandGrip = !m_FlashlightOverhandGrip;
						TriggerHapticPulseOnHand(!m_LeftHanded, 800, 0.55f);
						s_LeftTpUpState.swipeTriggered = true;
						s_LeftTpUpState.lastTriggerTime = currentTime;
					}
				}
				else if (msSinceUp >= 350.0f && (s_LeftTpUpState.peakY - tpY) >= 0.35f)
				{
					s_LeftTpUpState.swipeTriggered = false;
					s_LeftTpUpState.startY = tpY;
					s_LeftTpUpState.peakY = tpY;
				}
			}
		}
		else if (s_LeftTpUpState.wasTouching)
		{
			const float msSinceTouch = std::chrono::duration<float, std::milli>(currentTime - s_LeftTpUpState.lastTouchTime).count();
			if (msSinceTouch > 180.0f)
			{
				s_LeftTpUpState.wasTouching = false;
				s_LeftTpUpState.hasStartY = false;
				s_LeftTpUpState.swipeTriggered = false;
				s_LeftTpUpState.zeroFrames = 0;
			}
		}
	}
	if (m_FlashlightEquipped && PressedDigitalAction(m_ActionFlipFlashlightGrip, true))
	{
		m_FlashlightOverhandGrip = !m_FlashlightOverhandGrip;
		TriggerHapticPulseOnHand(!m_LeftHanded, 800, 0.55f);
	}
}

void VR::HandlePauseAndMenuToggleInput()
{
	const bool isViveBufferedPause = IsCachedViveController(this) && IsClassicMode();
	const bool rawPauseDown = IsPauseActionDown();
	if (m_SuppressPauseUntilRelease && !rawPauseDown)
		m_SuppressPauseUntilRelease = false;
	if (!isViveBufferedPause && !m_SuppressPauseUntilRelease && !m_InGameComputerActive && IsPauseActionDown(true))
		TogglePauseMenu(this);

	const bool calBlocksPhone = IsCalibrationUiActive() || m_HoldingCalChordLeft || m_HoldingCalChordRight;
	const bool canPollPhoneTouch = !calBlocksPhone && m_PhoneEquipped && !m_In3DViewControlMenu && !Is2DSubMenuVisible() &&
		m_Game && m_Game->m_VguiInput && m_Game->m_VguiSurface;
	const VRHands::PhoneScreenTouchResult phoneTouch = canPollPhoneTouch
		? VRHands::PollPhoneScreenTouch(this, m_SetupOrigin)
		: VRHands::ResetPhoneScreenTouch();
	if ((phoneTouch.hovering || phoneTouch.pressedEdge || phoneTouch.releasedEdge) &&
		m_Game && m_Game->m_VguiInput && m_Game->m_VguiSurface)
	{
		int sw = 1920, sh = 1080;
		m_Game->m_VguiSurface->GetScreenSize(sw, sh);
		if (sw <= 0) sw = 1920;
		if (sh <= 0) sh = 1080;
		if (phoneTouch.hovering)
		{
			m_MenuCursorX = std::clamp(static_cast<int>(phoneTouch.u * static_cast<float>(sw - 1)), 0, sw - 1);
			m_MenuCursorY = std::clamp(static_cast<int>(phoneTouch.v * static_cast<float>(sh - 1)), 0, sh - 1);
		}
		m_Game->m_VguiInput->SetCursorPos(m_MenuCursorX, m_MenuCursorY);
		if (phoneTouch.pressedEdge)
		{
			m_PendingVGuiMousePress = true;
			m_Game->m_VguiInput->InternalMousePressed(MOUSE_LEFT);
		}
		if (phoneTouch.releasedEdge)
		{
			m_PendingVGuiMouseRelease = true;
			m_Game->m_VguiInput->InternalMouseReleased(MOUSE_LEFT);
		}
	}
}

void VR::RotateYawAroundHmd(float deltaYawDeg)
{
	if (!std::isfinite(deltaYawDeg) || deltaYawDeg == 0.0f)
		return;
	if (!m_In3DViewControlMenu)
	{
		const Vector hmdPosLocal = m_HmdPose.TrackedDevicePos;
		Vector offset = hmdPosLocal - m_Center;
		offset.z = 0.0f;
		VectorPivotXY(offset, { 0, 0, 0 }, -deltaYawDeg);
		m_Center.x = hmdPosLocal.x - offset.x;
		m_Center.y = hmdPosLocal.y - offset.y;
	}
	m_RotationOffset.y += deltaYawDeg;
	m_RotationOffset.y -= 360.0f * std::floor(m_RotationOffset.y / 360.0f);
	UpdateTracking();
}

void VR::ProcessInput()
{
	if (!m_IsVREnabled)
		return;

	if (m_MeasureHeightRequested.load(std::memory_order_acquire))
		MeasureStandingPlayerHeight();

	const float deltaTime = ComputeInputDeltaTimeMs();

	if (HandleCalibrationInput(deltaTime, true))
		return;

	HandleMovementAndToolInput(deltaTime);
	SyncTouchpadInteractions(deltaTime);
	HandlePauseAndMenuToggleInput();
}
