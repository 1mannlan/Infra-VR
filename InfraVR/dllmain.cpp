// dllmain.cpp : Minimal DLL entrypoint. All initialization runs asynchronously
// outside the OS loader lock, and clean teardown is triggered prior to process exit.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "core/config.h"
#include "core/crash_handler.h"
#include "core/hook_util.h"
#include "core/log.h"
#include "core/startup.h"
#include "engine/game.h"
#include "engine/memstack_patch.h"
#include "engine/source_materials.h"
#include "render/d3d9_proxy.h"
#include "MinHook.h"

#include <atomic>
#include <mutex>

namespace
{
	std::mutex          s_DisplayHooksMutex;
	bool                s_DisplayHooksInstalled = false;
	std::mutex          s_StartupEnvMutex;
	bool                s_WindowedAndHooksApplied = false;
	std::atomic<bool>   s_FallbackWarningLogged{ false };

	std::atomic<HANDLE> s_InitThread{ nullptr };
	std::atomic<bool>   s_ThreadLaunchClaimed{ false };
	std::atomic<bool>   s_ShutdownRequested{ false };
	std::atomic<bool>   s_ShutdownCompleted{ false };
	std::atomic<bool>   s_ModulePinned{ false };
	std::atomic<bool>   s_InitKeptUndrainedGame{ false };

	std::mutex          s_GameLifecycleMutex;
	Game*               s_OwnedGame = nullptr;

	LPVOID s_TargetCdsA = nullptr;
	LPVOID s_TargetCdsW = nullptr;
	LPVOID s_TargetCdsExA = nullptr;
	LPVOID s_TargetCdsExW = nullptr;

	LONG WINAPI HookedChangeDisplaySettingsA(DEVMODEA*, DWORD) { return DISP_CHANGE_SUCCESSFUL; }
	LONG WINAPI HookedChangeDisplaySettingsW(DEVMODEW*, DWORD) { return DISP_CHANGE_SUCCESSFUL; }
	LONG WINAPI HookedChangeDisplaySettingsExA(LPCSTR, DEVMODEA*, HWND, DWORD, LPVOID) { return DISP_CHANGE_SUCCESSFUL; }
	LONG WINAPI HookedChangeDisplaySettingsExW(LPCWSTR, DEVMODEW*, HWND, DWORD, LPVOID) { return DISP_CHANGE_SUCCESSFUL; }

	void InstallDisplaySettingsHooks()
	{
		std::lock_guard<std::mutex> lock(s_DisplayHooksMutex);
		if (s_DisplayHooksInstalled || s_ShutdownRequested.load(std::memory_order_acquire))
			return;

		const MH_STATUS initStatus = MH_Initialize();
		if (initStatus != MH_OK && initStatus != MH_ERROR_ALREADY_INITIALIZED)
		{
			VRLog::Warn("MH_Initialize returned %d before display-mode hook setup.", static_cast<int>(initStatus));
			return;
		}

		LPVOID origUnused = nullptr;
		auto hookApi = [&](const char* procName, LPVOID detour, LPVOID& targetOut) {
			if (MH_CreateHookApiEx(L"user32", procName, detour, &origUnused, &targetOut) != MH_OK)
				targetOut = nullptr;
		};

		hookApi("ChangeDisplaySettingsA",   reinterpret_cast<LPVOID>(&HookedChangeDisplaySettingsA),   s_TargetCdsA);
		hookApi("ChangeDisplaySettingsW",   reinterpret_cast<LPVOID>(&HookedChangeDisplaySettingsW),   s_TargetCdsW);
		hookApi("ChangeDisplaySettingsExA", reinterpret_cast<LPVOID>(&HookedChangeDisplaySettingsExA), s_TargetCdsExA);
		hookApi("ChangeDisplaySettingsExW", reinterpret_cast<LPVOID>(&HookedChangeDisplaySettingsExW), s_TargetCdsExW);

		LPVOID targets[4] = { s_TargetCdsA, s_TargetCdsW, s_TargetCdsExA, s_TargetCdsExW };
		bool anyQueued = false;
		{
			MinHookSync::ScopedBatchLock suspendLock;
			for (LPVOID t : targets)
			{
				if (t && MH_QueueEnableHook(t) == MH_OK)
					anyQueued = true;
			}
			if (anyQueued && MH_ApplyQueued() != MH_OK)
			{
				for (LPVOID t : targets)
				{
					if (t)
					{
						const MH_STATUS st = MH_EnableHook(t);
						if (st != MH_OK && st != MH_ERROR_ENABLED)
							MH_QueueDisableHook(t);
					}
				}
			}
		}

		s_DisplayHooksInstalled = true;
	}

	void UninstallDisplaySettingsHooks()
	{
		std::lock_guard<std::mutex> lock(s_DisplayHooksMutex);
		if (!s_DisplayHooksInstalled)
			return;

		LPVOID* targets[4] = { &s_TargetCdsA, &s_TargetCdsW, &s_TargetCdsExA, &s_TargetCdsExW };
		{
			MinHookSync::ScopedBatchLock suspendLock;
			for (LPVOID* tp : targets)
			{
				if (*tp)
				{
					// Disable directly without MH_ApplyQueued() so unrelated subsystems' queued hooks cannot be committed.
					MH_QueueDisableHook(*tp);
					MH_DisableHook(*tp);
					MH_RemoveHook(*tp);
					*tp = nullptr;
				}
			}
		}
		s_DisplayHooksInstalled = false;
	}

	void PinCurrentModuleOnce() noexcept
	{
		if (s_ModulePinned.exchange(true, std::memory_order_acq_rel))
			return;
		HMODULE hSelf = nullptr;
		if (!GetModuleHandleExW(
			GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
			reinterpret_cast<LPCWSTR>(&PinCurrentModuleOnce),
			&hSelf))
		{
			s_ModulePinned.store(false, std::memory_order_release);
		}
	}

	DWORD WINAPI InitInfraVR(LPVOID)
	{
		InfraVRStartup::EnsureLoggingAndCrashInitialized();
		if (s_ShutdownRequested.load(std::memory_order_acquire))
			return 0;

		PinCurrentModuleOnce();
		InfraVRStartup::EnsureVRStartupEnvironmentPrepared();
		if (s_ShutdownRequested.load(std::memory_order_acquire) || D3D9Proxy::IsFlatFallbackMode())
			return 0;

		Game* game = new Game();
		const bool initOk = game->m_Initialized.load(std::memory_order_acquire);
		bool adopted = false;
		if (initOk && !s_ShutdownRequested.load(std::memory_order_acquire))
		{
			std::lock_guard<std::mutex> lock(s_GameLifecycleMutex);
			if (!s_ShutdownRequested.load(std::memory_order_acquire) && !s_OwnedGame)
			{
				s_OwnedGame = game;
				adopted = true;
			}
		}

		if (!adopted)
		{
			if (!initOk)
				D3D9Proxy::SetFlatFallbackMode();
			UninstallDisplaySettingsHooks();
			if (game->ShutdownAndDrain())
			{
				delete game;
				if (!initOk)
					D3D9Proxy::NotifyVRSessionShutdown();
			}
			else
			{
				s_InitKeptUndrainedGame.store(true, std::memory_order_release);
				VRLog::Warn("InitInfraVR: Game::ShutdownAndDrain did not fully drain; keeping Game alive to avoid UAF.");
			}
		}

		return 0;
	}
}

namespace InfraVRStartup
{
	bool IsShutdownRequested() noexcept
	{
		return s_ShutdownRequested.load(std::memory_order_acquire);
	}

	void EnsureLoggingAndCrashInitialized()
	{
		static std::once_flag s_InitOnce;
		std::call_once(s_InitOnce, []() {
			const VRConfig earlyCfg = VRConfigUtil::GetEarlyOrGlobalConfig();
			VRLog::SetFileLoggingEnabled(earlyCfg.enableDebugLog);
			VRLog::Init();
			VRLog::SetCurrentPhase("startup");
			CrashHandler::Install();
		});
	}

	void EnsureVRStartupEnvironmentPrepared()
	{
		if (s_ShutdownRequested.load(std::memory_order_acquire))
			return;

		EnsureLoggingAndCrashInitialized();
		if (s_ShutdownRequested.load(std::memory_order_acquire))
			return;

		vr::IVRSystem* vrSys = D3D9Proxy::EnsureOpenVRInitialized();
		if (vrSys && !D3D9Proxy::IsFlatFallbackMode())
		{
			{
				std::lock_guard<std::mutex> lock(s_StartupEnvMutex);
				if (s_ShutdownRequested.load(std::memory_order_acquire))
					return;
				if (!s_WindowedAndHooksApplied)
				{
					const VRConfig earlyCfg = VRConfigUtil::GetEarlyOrGlobalConfig();
					VRConfigUtil::EnsureVRWindowedVideoConfig(earlyCfg);
					InstallDisplaySettingsHooks();
					s_WindowedAndHooksApplied = true;
				}
			}
			if (s_ShutdownRequested.load(std::memory_order_acquire))
				return;
			InfraVRMemPatch::EnsureVRMaterialSystemStackBudgets(true);
		}
		else if (!s_FallbackWarningLogged.exchange(true, std::memory_order_acq_rel))
		{
			VRLog::Warn("SteamVR unavailable during startup; keeping desktop video settings intact (2D fallback).");
		}
	}

	void PerformCleanShutdown()
	{
		if (s_ShutdownCompleted.exchange(true, std::memory_order_acq_rel))
			return;

		s_ShutdownRequested.store(true, std::memory_order_release);

		bool initThreadJoined = true;
		HANDLE threadToJoin = s_InitThread.exchange(nullptr, std::memory_order_acq_rel);
		if (threadToJoin)
		{
			if (GetThreadId(threadToJoin) != GetCurrentThreadId())
			{
				const DWORD waitRes = WaitForSingleObject(threadToJoin, 5000);
				if (waitRes != WAIT_OBJECT_0)
				{
					initThreadJoined = false;
					VRLog::Warn("PerformCleanShutdown: InitInfraVR did not exit within 5s (wait=%lu); skipping teardown of owned Game.",
						static_cast<unsigned long>(waitRes));
				}
			}
			CloseHandle(threadToJoin);
		}

		if (!initThreadJoined)
		{
			PinnedMaterialSlot::DisarmForShutdown();
			return;
		}

		UninstallDisplaySettingsHooks();

		Game* gameToDelete = nullptr;
		{
			std::lock_guard<std::mutex> lock(s_GameLifecycleMutex);
			gameToDelete = s_OwnedGame;
			s_OwnedGame = nullptr;
		}
		const bool ownedDrained = gameToDelete ? gameToDelete->ShutdownAndDrain() : true;
		const bool drained = ownedDrained && !s_InitKeptUndrainedGame.load(std::memory_order_acquire);
		if (drained)
		{
			delete gameToDelete;
			CrashHandler::Uninstall();
			VRLog::Shutdown();
		}
		else
		{
			if (ownedDrained && gameToDelete)
				delete gameToDelete;
			VRLog::Warn("PerformCleanShutdown: Game::ShutdownAndDrain did not fully drain; keeping active subsystems, crash handler, and log alive to avoid UAF.");
		}
	}
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
	switch (ul_reason_for_call)
	{
	case DLL_PROCESS_ATTACH:
		DisableThreadLibraryCalls(hModule);
		if (!s_ThreadLaunchClaimed.exchange(true, std::memory_order_acq_rel))
		{
			PinCurrentModuleOnce();
			HANDLE created = CreateThread(nullptr, 0, InitInfraVR, hModule, 0, nullptr);
			if (created)
			{
				s_InitThread.store(created, std::memory_order_release);
			}
			else
			{
				s_ThreadLaunchClaimed.store(false, std::memory_order_release);
			}
		}
		break;

	case DLL_PROCESS_DETACH:
		s_ShutdownRequested.store(true, std::memory_order_release);
		PinnedMaterialSlot::DisarmForShutdown();
		if (lpReserved == nullptr)
		{
			CrashHandler::Uninstall();
			HANDLE hThread = s_InitThread.exchange(nullptr, std::memory_order_acq_rel);
			if (hThread)
				CloseHandle(hThread);
		}
		break;
	}
	return TRUE;
}
