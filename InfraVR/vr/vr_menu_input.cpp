#include "vr_session.h"

#include "../engine/game.h"
#include "../hands/vr_hands.h"

#include <algorithm>
#include <chrono>
#include <cmath>

void VR::ProcessMenuInput()
{
	if (!m_Game || !m_Game->m_EngineClient)
		return;

	auto sendKeyTap = [this](WORD vk) {
		HWND h = static_cast<HWND>(GetGameHwndRaw());
		if (!h || !IsWindow(h))
			return;
		const UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) & 0xFFu;
		const bool isExtended = (vk == VK_UP || vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT ||
		                         vk == VK_INSERT || vk == VK_DELETE || vk == VK_HOME || vk == VK_END ||
		                         vk == VK_PRIOR || vk == VK_NEXT);
		if (!IsGameForeground() || GetForegroundWindow() != h)
		{
			const LPARAM extBit = isExtended ? static_cast<LPARAM>(1u << 24) : 0;
			PostMessageW(h, WM_KEYDOWN, vk, static_cast<LPARAM>(1u | (sc << 16)) | extBit);
			PostMessageW(h, WM_KEYUP, vk, static_cast<LPARAM>(1u | (sc << 16) | (1u << 30) | (1u << 31)) | extBit);
			return;
		}
		INPUT inputs[2]{};
		inputs[0].type = INPUT_KEYBOARD;
		inputs[0].ki.wVk = vk;
		inputs[0].ki.wScan = static_cast<WORD>(sc);
		inputs[0].ki.dwFlags = isExtended ? KEYEVENTF_EXTENDEDKEY : 0u;
		inputs[1] = inputs[0];
		inputs[1].ki.dwFlags |= KEYEVENTF_KEYUP;
		SendInput(2, inputs, sizeof(INPUT));
	};

	int screenW = 1920, screenH = 1080;
	if (m_Game && m_Game->m_VguiSurface)
		m_Game->m_VguiSurface->GetScreenSize(screenW, screenH);
	if (screenW <= 0) screenW = 1920;
	if (screenH <= 0) screenH = 1080;

	auto sendMouseClick = [this, screenW, screenH](bool down) {
		HWND h = static_cast<HWND>(GetGameHwndRaw());
		if (!h || !IsWindow(h))
			return;
		int clientX = m_MenuCursorX;
		int clientY = m_MenuCursorY;
		RECT rc{};
		if (GetClientRect(h, &rc))
		{
			const int clientW = rc.right - rc.left;
			const int clientH = rc.bottom - rc.top;
			if (clientW > 0 && clientH > 0)
			{
				clientX = std::clamp(
					static_cast<int>(std::lround(static_cast<double>(m_MenuCursorX) * clientW / screenW)),
					0, clientW - 1);
				clientY = std::clamp(
					static_cast<int>(std::lround(static_cast<double>(m_MenuCursorY) * clientH / screenH)),
					0, clientH - 1);
			}
		}
		const LPARAM pos = MAKELPARAM(clientX, clientY);
		PostMessageW(h, WM_MOUSEMOVE, 0, pos);
		PostMessageW(h, down ? WM_LBUTTONDOWN : WM_LBUTTONUP, down ? MK_LBUTTON : 0, pos);
	};

	static auto s_PrevMenuTime = std::chrono::steady_clock::now();
	const auto now = std::chrono::steady_clock::now();
	const float rawDtSec = std::chrono::duration<float>(now - s_PrevMenuTime).count();
	const float dtSec = (rawDtSec > 0.25f) ? 0.0111f : std::clamp(rawDtSec, 0.001f, 0.1f);
	s_PrevMenuTime = now;

	static auto s_LastStickNavTime = std::chrono::steady_clock::now();
	static bool s_StickNeutral = true;

	if (IsCalibrationUiActive() || m_HoldingCalChordLeft || m_HoldingCalChordRight)
	{
		s_StickNeutral = false;
		s_LastStickNavTime = now;

		const VRHands::PhoneScreenTouchResult phoneRel = VRHands::ResetPhoneScreenTouch();
		if (phoneRel.releasedEdge && m_Game->m_VguiInput)
		{
			m_MenuCursorX = std::clamp(static_cast<int>(phoneRel.u * static_cast<float>(screenW - 1)), 0, screenW - 1);
			m_MenuCursorY = std::clamp(static_cast<int>(phoneRel.v * static_cast<float>(screenH - 1)), 0, screenH - 1);
			m_Game->m_VguiInput->SetCursorPos(m_MenuCursorX, m_MenuCursorY);
			m_PendingVGuiMouseRelease = true;
			m_Game->m_VguiInput->InternalMouseReleased(MOUSE_LEFT);
		}
		if (m_WasMenuSelectDown)
		{
			m_PendingVGuiMouseRelease = true;
			if (m_Game->m_VguiInput)
				m_Game->m_VguiInput->InternalMouseReleased(MOUSE_LEFT);
			if (m_SentOsMenuMouseDown)
			{
				sendMouseClick(false);
				m_SentOsMenuMouseDown = false;
			}
			m_WasMenuSelectDown = false;
		}
		const float trigR = m_HasRightControllerState ? m_RightControllerState.rAxis[1].x : 0.0f;
		const float trigL = m_HasLeftControllerState  ? m_LeftControllerState.rAxis[1].x  : 0.0f;
		if (PressedDigitalAction(m_MenuSetSelect) || trigR >= 0.25f || trigL >= 0.25f)
			m_SuppressMenuSelectUntilRelease = true;
		if (IsMenuConfirmActionDown())
			m_SuppressMenuConfirmUntilRelease = true;
		if (IsMenuBackActionDown())
			m_SuppressMenuBackUntilRelease = true;
		return;
	}

	// Choose the thumbstick with the stronger deflection (prevents summing stick drift from both sticks).
	vr::InputAnalogActionData_t walkData{}, turnData{};
	float stickX = 0.0f, stickY = 0.0f;
	const bool gotWalk = GetAnalogActionData(m_MenuSetNavigate, walkData) && walkData.bActive;
	const bool gotTurn = GetAnalogActionData(m_MenuSetNavigateAlt, turnData) && turnData.bActive;
	const float walkMag = gotWalk ? std::hypot(walkData.x, walkData.y) : 0.0f;
	const float turnMag = gotTurn ? std::hypot(turnData.x, turnData.y) : 0.0f;
	if (walkMag >= turnMag && gotWalk)
	{
		stickX = std::clamp(walkData.x, -1.0f, 1.0f);
		stickY = std::clamp(walkData.y, -1.0f, 1.0f);
	}
	else if (gotTurn)
	{
		stickX = std::clamp(turnData.x, -1.0f, 1.0f);
		stickY = std::clamp(turnData.y, -1.0f, 1.0f);
	}

	const bool enteringMenuSession = !m_MenuCursorInitialized;
	if (enteringMenuSession)
	{
		// Require neutral stick (or repeat interval) on menu open so walking/turning never triggers a phantom nav tap.
		s_StickNeutral = false;
		s_LastStickNavTime = now;
	}
	const float msSinceLastNav = std::chrono::duration<float, std::milli>(now - s_LastStickNavTime).count();

	bool stickUp = false, stickDown = false, stickLeft = false, stickRight = false;
	if (std::fabs(stickX) < 0.30f && std::fabs(stickY) < 0.30f)
	{
		s_StickNeutral = true;
	}
	else if (!enteringMenuSession && (s_StickNeutral || msSinceLastNav > 260.0f))
	{
		if (stickY > 0.65f)       { stickUp = true;    s_StickNeutral = false; s_LastStickNavTime = now; }
		else if (stickY < -0.65f) { stickDown = true;  s_StickNeutral = false; s_LastStickNavTime = now; }
		else if (stickX < -0.65f) { stickLeft = true;  s_StickNeutral = false; s_LastStickNavTime = now; }
		else if (stickX > 0.65f)  { stickRight = true; s_StickNeutral = false; s_LastStickNavTime = now; }
	}

	const bool navUp    = stickUp    || PressedDigitalAction(m_MenuSetUp, true);
	const bool navDown  = stickDown  || PressedDigitalAction(m_MenuSetDown, true);
	const bool navLeft  = stickLeft  || PressedDigitalAction(m_MenuSetLeft, true);
	const bool navRight = stickRight || PressedDigitalAction(m_MenuSetRight, true);

	const bool isInGamePhoneMenu = m_Game->m_EngineClient->IsInGame() &&
	                               !m_In3DViewControlMenu &&
	                               !Is2DSubMenuVisible() &&
	                               !m_InGameComputerActive;

	const float rawTrigR = m_HasRightControllerState ? m_RightControllerState.rAxis[1].x : 0.0f;
	const float rawTrigL = m_HasLeftControllerState  ? m_LeftControllerState.rAxis[1].x  : 0.0f;
	const bool rawSelectDown = PressedDigitalAction(m_MenuSetSelect);
	if (m_SuppressMenuSelectUntilRelease && !rawSelectDown && rawTrigR < 0.25f && rawTrigL < 0.25f)
		m_SuppressMenuSelectUntilRelease = false;
	const bool triggerSelectDown = !m_SuppressMenuSelectUntilRelease && rawSelectDown;
	const bool navSelect = !m_SuppressMenuSelectUntilRelease &&
	                       PressedDigitalAction(m_MenuSetSelect, true);

	const bool rawConfirmDown = IsMenuConfirmActionDown();
	if (m_SuppressMenuConfirmUntilRelease && !rawConfirmDown)
		m_SuppressMenuConfirmUntilRelease = false;
	const bool confirmDown = !m_SuppressMenuConfirmUntilRelease && rawConfirmDown;
	const bool navConfirm = !m_SuppressMenuConfirmUntilRelease &&
	                        IsMenuConfirmActionDown(true);

	const bool selectDown = triggerSelectDown ||
	                        (isInGamePhoneMenu && confirmDown) ||
	                        (m_InGameComputerActive && m_ActiveVGuiScreen != nullptr && confirmDown);

	const bool rawBackDown = IsMenuBackActionDown();
	if (m_SuppressMenuBackUntilRelease && !rawBackDown)
		m_SuppressMenuBackUntilRelease = false;

	const bool navBack = !m_SuppressMenuBackUntilRelease &&
	                     IsMenuBackActionDown(true);

	static float s_CursorFloatX = -1.0f;
	static float s_CursorFloatY = -1.0f;
	static POINT s_LastOsPt = { -1, -1 };
	static bool  s_UsingOsMouse = false;
	if (!m_MenuCursorInitialized || s_CursorFloatX < 0.0f || s_CursorFloatY < 0.0f)
	{
		if (m_MenuCursorX <= 0 || m_MenuCursorY <= 0)
		{
			m_MenuCursorX = screenW / 2;
			m_MenuCursorY = isInGamePhoneMenu ? static_cast<int>(screenH * 0.28f) : (screenH / 2);
		}
		s_CursorFloatX = static_cast<float>(m_MenuCursorX);
		s_CursorFloatY = static_cast<float>(m_MenuCursorY);
		s_LastOsPt = { -1, -1 };
		s_UsingOsMouse = false;
		m_MenuCursorInitialized = true;
	}
	if (navUp || navDown || navLeft || navRight || navConfirm ||
	    std::fabs(stickX) > 0.18f || std::fabs(stickY) > 0.18f)
		s_UsingOsMouse = false;

	bool cursorMoved = false;

	const float cursorSpeed = isInGamePhoneMenu ? 750.0f : 900.0f;
	if (std::fabs(stickX) > 0.18f)
	{
		s_CursorFloatX = std::clamp(s_CursorFloatX + stickX * cursorSpeed * dtSec, 0.0f, static_cast<float>(screenW - 1));
		if (m_InGameComputerActive)
		{
			m_ComputerCursorU = std::clamp(m_ComputerCursorU + stickX * 0.85f * dtSec, 0.01f, 0.99f);
			m_ComputerStickUntilMs = GetTickCount64() + 400ULL;
		}
		cursorMoved = true;
	}
	if (std::fabs(stickY) > 0.18f)
	{
		s_CursorFloatY = std::clamp(s_CursorFloatY - stickY * cursorSpeed * dtSec, 0.0f, static_cast<float>(screenH - 1));
		if (m_InGameComputerActive)
		{
			m_ComputerCursorV = std::clamp(m_ComputerCursorV - stickY * 0.85f * dtSec, 0.01f, 0.99f);
			m_ComputerStickUntilMs = GetTickCount64() + 400ULL;
		}
		cursorMoved = true;
	}

	POINT osPt{};
	if (!isInGamePhoneMenu && IsGameForeground() && GetCursorPos(&osPt))
	{
		if (s_LastOsPt.x != -1 && (osPt.x != s_LastOsPt.x || osPt.y != s_LastOsPt.y))
		{
			const int dOsX = osPt.x - s_LastOsPt.x;
			const int dOsY = osPt.y - s_LastOsPt.y;
			s_CursorFloatX = std::clamp(s_CursorFloatX + dOsX * 2.0f, 0.0f, static_cast<float>(screenW - 1));
			s_CursorFloatY = std::clamp(s_CursorFloatY + dOsY * 2.0f, 0.0f, static_cast<float>(screenH - 1));
			s_UsingOsMouse = true;
			cursorMoved = true;
		}
		s_LastOsPt = osPt;
	}
	else
	{
		s_LastOsPt = { -1, -1 };
	}

	VRHands::PhoneScreenTouchResult phoneTouch = (isInGamePhoneMenu && m_PhoneEquipped)
		? VRHands::PollPhoneScreenTouch(this, m_SetupOrigin)
		: VRHands::ResetPhoneScreenTouch();
	if (phoneTouch.hovering &&
		((std::fabs(stickX) <= 0.18f && std::fabs(stickY) <= 0.18f) ||
		 phoneTouch.pressedEdge || phoneTouch.releasedEdge))
	{
		s_CursorFloatX = phoneTouch.u * static_cast<float>(screenW - 1);
		s_CursorFloatY = phoneTouch.v * static_cast<float>(screenH - 1);
		cursorMoved = true;
	}

	if (cursorMoved)
	{
		m_MenuCursorX = std::clamp(static_cast<int>(s_CursorFloatX), 0, screenW - 1);
		m_MenuCursorY = std::clamp(static_cast<int>(s_CursorFloatY), 0, screenH - 1);
		if (m_Game->m_VguiInput)
			m_Game->m_VguiInput->SetCursorPos(m_MenuCursorX, m_MenuCursorY);
	}

	// When navigating the 3D Main Menu list with VR controllers (not a 2D sub-menu or OS mouse),
	// Trigger confirms via VK_RETURN below; suppress synthetic VGUI mouse press so items never double-fire.
	const bool send3DMenuSelectAsEnter = m_In3DViewControlMenu && !Is2DSubMenuVisible() && !s_UsingOsMouse;
	const bool effectiveMouseSelectDown = send3DMenuSelectAsEnter ? false : selectDown;
	if (effectiveMouseSelectDown != m_WasMenuSelectDown)
	{
		if (m_Game->m_VguiInput)
			m_Game->m_VguiInput->SetCursorPos(m_MenuCursorX, m_MenuCursorY);
		const bool vguiCursorVisible = (m_Game->m_VguiSurface && m_Game->m_VguiSurface->IsCursorVisible());
		const bool needOsClickFallback = !isInGamePhoneMenu && !m_In3DViewControlMenu &&
			(!m_Game->m_VguiInput || !vguiCursorVisible);
		if (effectiveMouseSelectDown)
		{
			m_PendingVGuiMousePress = true;
			if (m_Game->m_VguiInput)
				m_Game->m_VguiInput->InternalMousePressed(MOUSE_LEFT);
			if (needOsClickFallback)
			{
				sendMouseClick(true);
				m_SentOsMenuMouseDown = true;
			}
		}
		else
		{
			m_PendingVGuiMouseRelease = true;
			if (m_Game->m_VguiInput)
				m_Game->m_VguiInput->InternalMouseReleased(MOUSE_LEFT);
			if (m_SentOsMenuMouseDown)
			{
				sendMouseClick(false);
				m_SentOsMenuMouseDown = false;
			}
		}
		m_WasMenuSelectDown = effectiveMouseSelectDown;
	}

	if (phoneTouch.pressedEdge)
	{
		if (m_Game->m_VguiInput)
			m_Game->m_VguiInput->SetCursorPos(m_MenuCursorX, m_MenuCursorY);
		m_PendingVGuiMousePress = true;
		if (m_Game->m_VguiInput)
			m_Game->m_VguiInput->InternalMousePressed(MOUSE_LEFT);
	}
	if (phoneTouch.releasedEdge)
	{
		if (m_Game->m_VguiInput)
			m_Game->m_VguiInput->SetCursorPos(m_MenuCursorX, m_MenuCursorY);
		m_PendingVGuiMouseRelease = true;
		if (m_Game->m_VguiInput)
			m_Game->m_VguiInput->InternalMouseReleased(MOUSE_LEFT);
	}

	if (m_InGameComputerActive)
	{
		if (navBack)
		{
			sendKeyTap(VK_ESCAPE);
			m_PendingComputerExitUseTicks = 3;
		}
		if (navUp)    sendKeyTap(VK_UP);
		if (navDown)  sendKeyTap(VK_DOWN);
		if (navLeft)  sendKeyTap(VK_LEFT);
		if (navRight) sendKeyTap(VK_RIGHT);
		if ((navConfirm || navSelect) && m_ActiveVGuiScreen == nullptr)
			sendKeyTap(VK_RETURN);
		return;
	}

	if (isInGamePhoneMenu)
	{
		if (navBack)
			ClosePhonePauseMenu();
		return;
	}

	if (m_In3DViewControlMenu)
	{
		if (navBack)    sendKeyTap(VK_ESCAPE);
		if (navUp)      sendKeyTap(VK_UP);
		if (navDown)    sendKeyTap(VK_DOWN);
		if (navLeft)    sendKeyTap(VK_LEFT);
		if (navRight)   sendKeyTap(VK_RIGHT);
		// A / Trackpad Click (MenuConfirm) always confirms highlighted items in both 3D Main Menu
		// lists (CINFRAMenuItemList) and 2D sub-menus. Trigger (MenuSelect) also confirms on the
		// 3D Main Menu when navigating with VR controllers, while staying cursor-click-only in 2D
		// sub-menus so clicking a 2D button never double-fires Enter.
		if (navConfirm || (navSelect && !Is2DSubMenuVisible() && !s_UsingOsMouse))
			sendKeyTap(VK_RETURN);
		return;
	}

	if (navConfirm)
		sendKeyTap(VK_RETURN);
	if (navBack)
		sendKeyTap(VK_ESCAPE);
	if (navUp)    sendKeyTap(VK_UP);
	if (navDown)  sendKeyTap(VK_DOWN);
	if (navLeft)  sendKeyTap(VK_LEFT);
	if (navRight) sendKeyTap(VK_RIGHT);
}
