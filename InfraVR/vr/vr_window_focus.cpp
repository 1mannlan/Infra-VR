#include "vr_session.h"

#include "../core/hook_util.h"
#include "../core/log.h"
#include "../render/d3d9_proxy.h"
#include "MinHook.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <CommCtrl.h>

#include <atomic>
#include <cstring>

#pragma comment(lib, "comctl32.lib")

namespace
{
	constexpr UINT_PTR kBackgroundSubclassId = 0x49565231u; // 'IVR1'

	std::atomic<HWND> s_GameHwnd{ nullptr };
	std::atomic<bool> s_KeepActive{ true };
	std::atomic<bool> s_FocusHooksActive{ false };
	std::atomic<bool> s_SubclassInstalled{ false };

	using tSetCursorPos = BOOL(WINAPI*)(int, int);
	using tClipCursor = BOOL(WINAPI*)(const RECT*);

	std::atomic<tSetCursorPos> s_OrigSetCursorPos{ nullptr };
	std::atomic<tClipCursor>   s_OrigClipCursor{ nullptr };
	LPVOID                     s_TargetSetCursorPos = nullptr;
	LPVOID                     s_TargetClipCursor = nullptr;

	bool GameIsForeground()
	{
		HWND hw = s_GameHwnd.load(std::memory_order_acquire);
		return hw && IsWindow(hw) && GetForegroundWindow() == hw;
	}

	BOOL WINAPI HookedSetCursorPos(int x, int y)
	{
		if (s_FocusHooksActive.load(std::memory_order_acquire) &&
			s_GameHwnd.load(std::memory_order_acquire) && !GameIsForeground())
		{
			return TRUE;
		}
		auto orig = s_OrigSetCursorPos.load(std::memory_order_acquire);
		return orig ? orig(x, y) : ::SetCursorPos(x, y);
	}

	BOOL WINAPI HookedClipCursor(const RECT* r)
	{
		if (r && s_FocusHooksActive.load(std::memory_order_acquire) &&
			s_GameHwnd.load(std::memory_order_acquire) && !GameIsForeground())
		{
			return TRUE;
		}
		auto orig = s_OrigClipCursor.load(std::memory_order_acquire);
		return orig ? orig(r) : ::ClipCursor(r);
	}

	LRESULT CALLBACK BackgroundGameSubclassProc(
		HWND      hwnd,
		UINT      msg,
		WPARAM    wParam,
		LPARAM    lParam,
		UINT_PTR  uIdSubclass,
		DWORD_PTR /*dwRefData*/)
	{
		if (msg == WM_NCDESTROY)
		{
			RemoveWindowSubclass(hwnd, BackgroundGameSubclassProc, uIdSubclass);
			s_SubclassInstalled.store(false, std::memory_order_release);
			s_GameHwnd.store(nullptr, std::memory_order_release);
			return DefSubclassProc(hwnd, msg, wParam, lParam);
		}

		if (s_KeepActive.load(std::memory_order_acquire))
		{
			if (msg == WM_ACTIVATEAPP && wParam == FALSE)
				return 0;
			if (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE)
				return 0;
			if (msg == WM_KILLFOCUS)
			{
				// Release held desktop modifier / movement keys (e.g. Alt+Tab / WASD) before swallowing
				// WM_KILLFOCUS so desktop keys do not stay stuck inside the engine while unfocused.
				static constexpr UINT kReleaseVks[] = {
					VK_MENU, VK_LMENU, VK_RMENU,
					VK_CONTROL, VK_LCONTROL, VK_RCONTROL,
					VK_SHIFT, VK_LSHIFT, VK_RSHIFT,
					VK_TAB, 'W', 'A', 'S', 'D', VK_SPACE
				};
				for (UINT vk : kReleaseVks)
				{
					if ((GetKeyState(static_cast<int>(vk)) & 0x8000) != 0)
					{
						const UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) & 0xFFu;
						const LPARAM lpUp = static_cast<LPARAM>(1u | (sc << 16) | (1u << 30) | (1u << 31));
						DefSubclassProc(hwnd, WM_KEYUP, static_cast<WPARAM>(vk), lpUp);
					}
				}
				auto origClip = s_OrigClipCursor.load(std::memory_order_acquire);
				if (origClip)
					origClip(nullptr);
				return 0;
			}
		}

		return DefSubclassProc(hwnd, msg, wParam, lParam);
	}

	BOOL CALLBACK FindGameWindowProc(HWND hwnd, LPARAM lParam)
	{
		DWORD pid = 0;
		GetWindowThreadProcessId(hwnd, &pid);
		if (pid != GetCurrentProcessId() || !IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER))
			return TRUE;

		char cls[64] = {};
		GetClassNameA(hwnd, cls, sizeof(cls));
		if (std::strcmp(cls, "Valve001") == 0)
		{
			*reinterpret_cast<HWND*>(lParam) = hwnd;
			return FALSE;
		}
		return TRUE;
	}
}

void VR::InstallBackgroundFocus()
{
	s_KeepActive.store(m_KeepActiveInBackground, std::memory_order_release);
	s_FocusHooksActive.store(true, std::memory_order_release);

	HWND currentHwnd = s_GameHwnd.load(std::memory_order_acquire);
	if (s_SubclassInstalled.load(std::memory_order_acquire) && currentHwnd && IsWindow(currentHwnd))
	{
		static uint32_t s_MainWinCheck = 0;
		if ((s_MainWinCheck++ & 63u) == 0u)
			D3D9Proxy::EnforceVRWindowedMode(currentHwnd);
		return;
	}

	HWND hwnd = nullptr;
	EnumWindows(FindGameWindowProc, reinterpret_cast<LPARAM>(&hwnd));
	if (!hwnd)
		return;

	s_GameHwnd.store(hwnd, std::memory_order_release);

	if (!s_OrigSetCursorPos.load(std::memory_order_acquire))
	{
		LPVOID origSetCursorPos = nullptr;
		LPVOID targetSetCursorPos = nullptr;
		if (MH_CreateHookApiEx(L"user32", "SetCursorPos", &HookedSetCursorPos, &origSetCursorPos, &targetSetCursorPos) == MH_OK &&
			origSetCursorPos && targetSetCursorPos)
		{
			s_OrigSetCursorPos.store(reinterpret_cast<tSetCursorPos>(origSetCursorPos), std::memory_order_release);
			s_TargetSetCursorPos = targetSetCursorPos;
			MinHookSync::EnableHook(targetSetCursorPos);
		}

		LPVOID origClipCursor = nullptr;
		LPVOID targetClipCursor = nullptr;
		if (MH_CreateHookApiEx(L"user32", "ClipCursor", &HookedClipCursor, &origClipCursor, &targetClipCursor) == MH_OK &&
			origClipCursor && targetClipCursor)
		{
			s_OrigClipCursor.store(reinterpret_cast<tClipCursor>(origClipCursor), std::memory_order_release);
			s_TargetClipCursor = targetClipCursor;
			MinHookSync::EnableHook(targetClipCursor);
		}
	}

	if (!s_OrigClipCursor.load(std::memory_order_acquire))
		s_OrigClipCursor.store(::ClipCursor, std::memory_order_release);
	if (!s_OrigSetCursorPos.load(std::memory_order_acquire))
		s_OrigSetCursorPos.store(::SetCursorPos, std::memory_order_release);

	if (GetWindowThreadProcessId(hwnd, nullptr) != GetCurrentThreadId())
	{
		VRLog::Warn("Deferring SetWindowSubclass until called on the game window UI thread.");
		return;
	}

	if (SetWindowSubclass(hwnd, BackgroundGameSubclassProc, kBackgroundSubclassId, 0))
	{
		s_SubclassInstalled.store(true, std::memory_order_release);
		VRLog::Info("Background focus keeper installed (SetWindowSubclass).");
	}
	else
	{
		VRLog::Warn("SetWindowSubclass failed on game HWND.");
	}
}

bool VR::UninstallBackgroundFocus()
{
	s_KeepActive.store(false, std::memory_order_release);
	s_FocusHooksActive.store(false, std::memory_order_release);

	auto disableTarget = [](LPVOID target) -> bool {
		if (!target)
			return true;
		const MH_STATUS st = MinHookSync::DisableHook(target);
		return st == MH_OK || st == MH_ERROR_DISABLED;
	};
	const bool setPosDisabled = disableTarget(s_TargetSetCursorPos);
	const bool clipDisabled = disableTarget(s_TargetClipCursor);
	const bool hooksOk = setPosDisabled && clipDisabled;
	if (hooksOk && (s_TargetSetCursorPos || s_TargetClipCursor))
	{
		Sleep(5);
		s_OrigSetCursorPos.store(nullptr, std::memory_order_release);
		s_OrigClipCursor.store(nullptr, std::memory_order_release);
		if (s_TargetSetCursorPos) { MinHookSync::RemoveHook(s_TargetSetCursorPos); s_TargetSetCursorPos = nullptr; }
		if (s_TargetClipCursor)   { MinHookSync::RemoveHook(s_TargetClipCursor);   s_TargetClipCursor = nullptr; }
	}

	HWND hwnd = s_GameHwnd.load(std::memory_order_acquire);
	bool subclassCleared = !s_SubclassInstalled.load(std::memory_order_acquire);
	if (!subclassCleared)
	{
		if (!hwnd || !IsWindow(hwnd))
		{
			subclassCleared = true;
		}
		else if (GetWindowThreadProcessId(hwnd, nullptr) == GetCurrentThreadId())
		{
			if (RemoveWindowSubclass(hwnd, BackgroundGameSubclassProc, kBackgroundSubclassId))
				subclassCleared = true;
		}
		else
		{
			VRLog::Warn("UninstallBackgroundFocus called off window thread; subclass left passive.");
		}
	}

	if (subclassCleared)
	{
		s_SubclassInstalled.store(false, std::memory_order_release);
		s_GameHwnd.store(nullptr, std::memory_order_release);
	}
	return hooksOk && subclassCleared;
}

void* VR::GetGameHwndRaw() const
{
	return static_cast<void*>(s_GameHwnd.load(std::memory_order_acquire));
}

bool VR::IsGameForeground() const
{
	return GameIsForeground();
}
