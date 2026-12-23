#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "cvar.h"
#include "sigscanner.h"
#include "../core/log.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

namespace VRCvar
{
	namespace
	{
		using tCreateInterface = void* (__cdecl*)(const char* name, int* rc);
		using tFindVar = RawConVarView* (__thiscall*)(void* icvar, const char* name);

		constexpr int kFindVarSlotV007 = 15;

		void* g_ICvar = nullptr;
		tFindVar g_FindVarFn = nullptr;
		std::atomic<bool> g_Ready{ false };
		std::mutex g_CacheMutex;
		std::unordered_map<std::string, RawConVarView*> g_VarCache;

		bool IsValidConVarCandidate(RawConVarView* var, const char* expectedName)
		{
			if (!var || !expectedName || !SigScanner::IsReadableMemoryRange(var, sizeof(RawConVarView)))
				return false;
			if (!var->iconVarVtable || !SigScanner::IsReadableMemoryRange(var->iconVarVtable, sizeof(void*)))
				return false;
			const size_t nameBytes = std::strlen(expectedName) + 1u;
			if (!var->pszName || !SigScanner::IsReadableMemoryRange(var->pszName, nameBytes) ||
				std::strcmp(var->pszName, expectedName) != 0)
			{
				return false;
			}
			return var->pParent != nullptr &&
				SigScanner::IsWritableMemoryRange(var->pParent, sizeof(RawConVarView)) &&
				var->pParent->pParent == var->pParent;
		}

		RawConVarView* SafeCallFindVar(tFindVar fn, void* icvar, const char* name)
		{
			__try
			{
				return fn(icvar, name);
			}
			__except (EXCEPTION_EXECUTE_HANDLER)
			{
				return nullptr;
			}
		}

		bool InitLocked()
		{
			if (g_ShuttingDown.load(std::memory_order_acquire))
				return false;
			if (g_Ready.load(std::memory_order_acquire) && g_ICvar && g_FindVarFn)
				return true;

			HMODULE hVstdlib = GetModuleHandleA("vstdlib.dll");
			if (!hVstdlib)
				return false;

			auto createIface = reinterpret_cast<tCreateInterface>(GetProcAddress(hVstdlib, "CreateInterface"));
			if (!createIface)
				return false;

			int rc = 0;
			void* icvar = createIface("VEngineCvar007", &rc);
			if (!icvar || !SigScanner::IsReadableMemoryRange(icvar, sizeof(void*)))
				return false;

			void** vtbl = *reinterpret_cast<void***>(icvar);
			if (!vtbl || !SigScanner::IsReadableMemoryRange(vtbl, sizeof(void*) * (kFindVarSlotV007 + 1u)))
				return false;

			void* fnPtr = vtbl[kFindVarSlotV007];
			if (!fnPtr || !SigScanner::IsExecutableCodePtr(fnPtr, 8u))
				return false;

			auto fn = reinterpret_cast<tFindVar>(fnPtr);
			RawConVarView* testVar = SafeCallFindVar(fn, icvar, "sv_cheats");
			if (!IsValidConVarCandidate(testVar, "sv_cheats") || SafeCallFindVar(fn, icvar, "quit") != nullptr)
			{
				VRLog::Warn("VRCvar::Init: failed to verify VEngineCvar007 FindVar slot.");
				return false;
			}

			g_ICvar = icvar;
			g_FindVarFn = fn;
			g_VarCache["sv_cheats"] = testVar;
			g_Ready.store(true, std::memory_order_release);
			VRLog::Info("VRCvar initialized (VEngineCvar007).");
			return true;
		}
	}

	bool Init()
	{
		if (g_ShuttingDown.load(std::memory_order_acquire))
			return false;
		std::lock_guard<std::mutex> lock(g_CacheMutex);
		return InitLocked();
	}

	void Shutdown()
	{
		g_ShuttingDown.store(true, std::memory_order_seq_cst);
		g_Ready.store(false, std::memory_order_seq_cst);
		std::lock_guard<std::mutex> lock(g_CacheMutex);
		g_VarCache.clear();
		g_ICvar = nullptr;
		g_FindVarFn = nullptr;
	}

	bool IsAvailable()
	{
		return !g_ShuttingDown.load(std::memory_order_acquire) && g_Ready.load(std::memory_order_acquire);
	}

	RawConVarView* FindVar(const char* name)
	{
		if (!name || !name[0] || g_ShuttingDown.load(std::memory_order_acquire))
			return nullptr;

		void* icvar = nullptr;
		tFindVar fn = nullptr;
		{
			std::lock_guard<std::mutex> lock(g_CacheMutex);
			if (g_ShuttingDown.load(std::memory_order_acquire))
				return nullptr;
			if (!g_Ready.load(std::memory_order_acquire) && !InitLocked())
				return nullptr;
			const auto it = g_VarCache.find(name);
			if (it != g_VarCache.end())
				return it->second;
			icvar = g_ICvar;
			fn = g_FindVarFn;
		}
		if (!icvar || !fn)
			return nullptr;

		RawConVarView* var = SafeCallFindVar(fn, icvar, name);
		if (!IsValidConVarCandidate(var, name))
			return nullptr;

		std::lock_guard<std::mutex> lock(g_CacheMutex);
		if (!g_Ready.load(std::memory_order_acquire) || g_ICvar != icvar)
			return nullptr;
		g_VarCache.emplace(name, var);
		return var;
	}

	int GetInt(const char* name, int fallback) { return ReadIntDirect(FindVar(name), fallback); }

	bool WriteRawFloat(RawConVarView* var, float value)
	{
		if (!var || !std::isfinite(value) || g_ShuttingDown.load(std::memory_order_acquire))
			return false;
		RawConVarView* root = var->pParent ? var->pParent : var;
		root->fValue = value;
		root->nValue = static_cast<int32_t>(std::clamp(value, -2147483520.0f, 2147483520.0f));
		return true;
	}

	bool WriteRawInt(RawConVarView* var, int value)
	{
		if (!var || g_ShuttingDown.load(std::memory_order_acquire))
			return false;
		RawConVarView* root = var->pParent ? var->pParent : var;
		root->nValue = static_cast<int32_t>(value);
		root->fValue = static_cast<float>(value);
		return true;
	}

	bool WriteRawFloatAndInt(RawConVarView* var, float floatValue, int intValue)
	{
		if (!var || !std::isfinite(floatValue) || g_ShuttingDown.load(std::memory_order_acquire))
			return false;
		RawConVarView* root = var->pParent ? var->pParent : var;
		root->fValue = floatValue;
		root->nValue = static_cast<int32_t>(intValue);
		return true;
	}

	bool WriteRawFloatByName(const char* name, float value) { return WriteRawFloat(FindVar(name), value); }
	bool WriteRawIntByName(const char* name, int value)     { return WriteRawInt(FindVar(name), value); }
}
