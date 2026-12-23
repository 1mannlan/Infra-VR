#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <Psapi.h>

#include "crash_handler.h"
#include "log.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace CrashHandler
{
	namespace
	{
		struct CachedModule
		{
			uintptr_t base = 0;
			uintptr_t end = 0;
			char      name[64]{};
		};

		constexpr size_t kMaxCachedModules = 256;

		std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> g_PrevFilter{ nullptr };
		std::atomic<bool>   g_Installed{ false };
		std::atomic_flag    g_InCrashHandler = ATOMIC_FLAG_INIT;
		std::mutex          g_RefreshMutex;
		CachedModule        g_Modules[kMaxCachedModules]{};
		std::atomic<size_t> g_ModuleCount{ 0 };

		LONG WINAPI UnhandledFilter(EXCEPTION_POINTERS* ep)
		{
			if (!g_Installed.load(std::memory_order_acquire))
			{
				LPTOP_LEVEL_EXCEPTION_FILTER prev = g_PrevFilter.load(std::memory_order_acquire);
				return prev ? prev(ep) : EXCEPTION_CONTINUE_SEARCH;
			}
			if (g_InCrashHandler.test_and_set(std::memory_order_acq_rel))
				return EXCEPTION_CONTINUE_SEARCH;

			const DWORD code = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionCode : 0;
			const void* faultAddr = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionAddress : nullptr;

			const char* modName = nullptr;
			uintptr_t rva = 0;
			if (faultAddr)
			{
				const uintptr_t addr = reinterpret_cast<uintptr_t>(faultAddr);
				const size_t count = std::min(g_ModuleCount.load(std::memory_order_acquire), kMaxCachedModules);
				for (size_t i = 0; i < count; ++i)
				{
					if (addr >= g_Modules[i].base && addr < g_Modules[i].end)
					{
						rva = addr - g_Modules[i].base;
						modName = g_Modules[i].name;
						break;
					}
				}
			}

			// Keep exception filter strictly lock-free, loader-lock-free, and heap-free.
			if (modName)
			{
				VRLog::WriteCrashMessage(
					"UNHANDLED EXCEPTION code=0x%08lX at %s + 0x%IX (phase='%s')",
					static_cast<unsigned long>(code), modName, static_cast<size_t>(rva), VRLog::GetCurrentPhase());
			}
			else
			{
				VRLog::WriteCrashMessage(
					"UNHANDLED EXCEPTION code=0x%08lX at <unknown> @ 0x%08IX (phase='%s')",
					static_cast<unsigned long>(code), reinterpret_cast<size_t>(faultAddr), VRLog::GetCurrentPhase());
			}

			LPTOP_LEVEL_EXCEPTION_FILTER prev = g_PrevFilter.load(std::memory_order_acquire);
			return prev ? prev(ep) : EXCEPTION_CONTINUE_SEARCH;
		}
	}

	void RefreshModuleTable()
	{
		std::lock_guard<std::mutex> lock(g_RefreshMutex);

		const HANDLE hProc = GetCurrentProcess();
		HMODULE mods[kMaxCachedModules]{};
		DWORD needed = 0;
		if (!EnumProcessModules(hProc, mods, sizeof(mods), &needed))
			return;

		// Hide entries briefly during refill so UnhandledFilter never reads a half-written record.
		g_ModuleCount.store(0, std::memory_order_release);

		const size_t total = std::min<size_t>(needed / sizeof(HMODULE), kMaxCachedModules);
		size_t count = 0;
		for (size_t i = 0; i < total; ++i)
		{
			MODULEINFO mi{};
			if (!GetModuleInformation(hProc, mods[i], &mi, sizeof(mi)) || !mi.lpBaseOfDll || mi.SizeOfImage == 0)
				continue;

			CachedModule& dst = g_Modules[count++];
			dst.base = reinterpret_cast<uintptr_t>(mi.lpBaseOfDll);
			dst.end = dst.base + static_cast<uintptr_t>(mi.SizeOfImage);
			if (GetModuleBaseNameA(hProc, mods[i], dst.name, static_cast<DWORD>(sizeof(dst.name))) == 0)
				strncpy_s(dst.name, sizeof(dst.name), "<unnamed>", _TRUNCATE);
			dst.name[sizeof(dst.name) - 1] = '\0';
		}

		g_ModuleCount.store(count, std::memory_order_release);
	}

	void InstallThreadStackGuarantee()
	{
		ULONG stackGuarantee = 16384u;
		SetThreadStackGuarantee(&stackGuarantee);
	}

	void Install()
	{
		if (g_Installed.exchange(true, std::memory_order_acq_rel))
			return;
		InstallThreadStackGuarantee();
		RefreshModuleTable();
		g_InCrashHandler.clear(std::memory_order_release);
		g_PrevFilter.store(SetUnhandledExceptionFilter(&UnhandledFilter), std::memory_order_release);
	}

	void Uninstall()
	{
		if (!g_Installed.exchange(false, std::memory_order_acq_rel))
			return;
		LPTOP_LEVEL_EXCEPTION_FILTER prev = g_PrevFilter.load(std::memory_order_acquire);
		LPTOP_LEVEL_EXCEPTION_FILTER current = SetUnhandledExceptionFilter(prev);
		if (current != &UnhandledFilter)
			SetUnhandledExceptionFilter(current);
		else
			g_PrevFilter.store(nullptr, std::memory_order_release);
	}
}
