#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "source_materials.h"
#include "sigscanner.h"
#include "../core/log.h"
#include "../sdk/sdk.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>

namespace
{
	struct PinnedMaterialRegistry
	{
		std::mutex mutex;
		std::vector<PinnedMaterialSlot*> slots;
	};

	std::atomic<bool> g_RegistryShuttingDown{ false };

	PinnedMaterialRegistry& GetPinnedRegistry()
	{
		// Immortal singleton avoids static destruction order fiasco against static PinnedMaterialSlot destructors.
		static auto* s_Registry = new PinnedMaterialRegistry();
		return *s_Registry;
	}
}

PinnedMaterialSlot::~PinnedMaterialSlot()
{
	Release();
}

IMaterial* PinnedMaterialSlot::Get(IMaterialSystem* matSys, const char* name, const char* group)
{
	if (g_RegistryShuttingDown.load(std::memory_order_acquire))
		return nullptr;

	PinnedMaterialRegistry& reg = GetPinnedRegistry();
	const unsigned long long nowMs = GetTickCount64();
	{
		std::lock_guard<std::mutex> lock(reg.mutex);
		if (m_Mat)
			return m_Mat;
		if (!matSys || !name || !group || g_RegistryShuttingDown.load(std::memory_order_acquire))
			return nullptr;
		if (m_LastRetryMs != 0 && (nowMs - m_LastRetryMs) < 1000ULL)
			return nullptr;
		m_LastRetryMs = nowMs;
	}

	// Query MaterialSystem and bump refcount outside the registry lock to avoid lock inversion.
	IMaterial* found = matSys->FindMaterial(name, group, false);
	if (!found || found->IsErrorMaterial())
		return nullptr;

	found->IncrementReferenceCount();
	IMaterial* result = nullptr;
	bool releaseRedundant = false;
	{
		std::lock_guard<std::mutex> lock(reg.mutex);
		if (g_RegistryShuttingDown.load(std::memory_order_acquire))
		{
			releaseRedundant = true;
		}
		else if (!m_Mat)
		{
			m_Mat = found;
			if (!m_Registered)
			{
				reg.slots.push_back(this);
				m_Registered = true;
			}
			result = m_Mat;
		}
		else
		{
			result = m_Mat;
			releaseRedundant = true;
		}
	}
	if (releaseRedundant && !g_RegistryShuttingDown.load(std::memory_order_acquire))
		found->DecrementReferenceCount();
	return result;
}

void PinnedMaterialSlot::ReleaseLocked()
{
	m_Mat = nullptr;
	m_LastRetryMs = 0;
}

void PinnedMaterialSlot::Release()
{
	if (g_RegistryShuttingDown.load(std::memory_order_acquire))
		return;

	IMaterial* matToRelease = nullptr;
	{
		PinnedMaterialRegistry& reg = GetPinnedRegistry();
		std::lock_guard<std::mutex> lock(reg.mutex);
		matToRelease = m_Mat;
		ReleaseLocked();
		if (m_Registered)
		{
			reg.slots.erase(std::remove(reg.slots.begin(), reg.slots.end(), this), reg.slots.end());
			m_Registered = false;
		}
	}
	if (matToRelease && !g_RegistryShuttingDown.load(std::memory_order_acquire))
		matToRelease->DecrementReferenceCount();
}

void PinnedMaterialSlot::DrainAllLockedAndRelease(bool checkShuttingDown)
{
	std::vector<IMaterial*> toRelease;
	{
		PinnedMaterialRegistry& reg = GetPinnedRegistry();
		std::lock_guard<std::mutex> lock(reg.mutex);
		toRelease.reserve(reg.slots.size());
		for (PinnedMaterialSlot* slot : reg.slots)
		{
			if (!slot)
				continue;
			if (slot->m_Mat)
				toRelease.push_back(slot->m_Mat);
			slot->ReleaseLocked();
			slot->m_Registered = false;
		}
		reg.slots.clear();
	}
	if (!checkShuttingDown || !g_RegistryShuttingDown.load(std::memory_order_acquire))
	{
		for (IMaterial* mat : toRelease)
			mat->DecrementReferenceCount();
	}
}

void PinnedMaterialSlot::ReleaseAllForLevelTransition()
{
	if (!g_RegistryShuttingDown.load(std::memory_order_acquire))
		DrainAllLockedAndRelease(true);
}

void PinnedMaterialSlot::DisarmForShutdown() noexcept
{
	g_RegistryShuttingDown.store(true, std::memory_order_release);
}

void PinnedMaterialSlot::Shutdown()
{
	if (!g_RegistryShuttingDown.exchange(true, std::memory_order_acq_rel))
		DrainAllLockedAndRelease(false);
}

bool SafeSetMaterialVarFlag(IMaterial* mat, int flag, bool on)
{
	if (!mat || mat->IsErrorMaterial())
		return false;

	// INFRA's CMaterial::SetMaterialVarFlag dereferences m_pShaderParams[0] without precaching vars first;
	// querying "$flags" via FindVar() forces PrecacheVars() and avoids crashing after level transitions.
	bool foundFlags = false;
	void* flagsVar = mat->FindVar("$flags", &foundFlags, false);
	if (!foundFlags || !flagsVar)
		return false;

	mat->SetMaterialVarFlag(static_cast<MaterialVarFlags_t>(flag), on);
	return true;
}

namespace
{
	using tMatSysLock   = void* (__thiscall*)(void* thisptr);
	using tMatSysUnlock = void  (__thiscall*)(void* thisptr, void* lockHandle);

	bool ResolveMatSysLockFns(IMaterialSystem* matSys, tMatSysLock& outLock, tMatSysUnlock& outUnlock)
	{
		static std::mutex s_Mutex;
		static IMaterialSystem* s_CachedMatSys = nullptr;
		static tMatSysLock s_CachedLock = nullptr;
		static tMatSysUnlock s_CachedUnlock = nullptr;
		static bool s_WarnedInvalid = false;

		if (!matSys)
			return false;

		std::lock_guard<std::mutex> lock(s_Mutex);
		if (s_CachedMatSys == matSys && s_CachedLock && s_CachedUnlock)
		{
			outLock = s_CachedLock;
			outUnlock = s_CachedUnlock;
			return true;
		}

		HMODULE hMatSys = GetModuleHandleA("materialsystem.dll");
		if (hMatSys && SigScanner::IsReadableMemoryRange(matSys, sizeof(void*)))
		{
			void** vt = *reinterpret_cast<void***>(matSys);
			if (vt && SigScanner::IsReadableMemoryRange(vt, sizeof(void*) * 117u) &&
			    SigScanner::IsExecutableCodePtr(vt[115]) &&
			    SigScanner::IsExecutableCodePtr(vt[116]))
			{
				HMODULE modLock = nullptr, modUnlock = nullptr;
				constexpr DWORD kFlags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
				if (GetModuleHandleExW(kFlags, reinterpret_cast<LPCWSTR>(vt[115]), &modLock) &&
				    GetModuleHandleExW(kFlags, reinterpret_cast<LPCWSTR>(vt[116]), &modUnlock) &&
				    modLock == hMatSys && modUnlock == hMatSys)
				{
					s_CachedMatSys = matSys;
					s_CachedLock = reinterpret_cast<tMatSysLock>(vt[115]);
					s_CachedUnlock = reinterpret_cast<tMatSysUnlock>(vt[116]);
					s_WarnedInvalid = false;
					outLock = s_CachedLock;
					outUnlock = s_CachedUnlock;
					return true;
				}
			}
		}

		if (!s_WarnedInvalid)
		{
			s_WarnedInvalid = true;
			VRLog::Warn("ScopedMaterialSystemLock: failed to validate materialsystem.dll vtable slots 115/116; synchronous lock disabled.");
		}
		return false;
	}
}

ScopedMaterialSystemLock::ScopedMaterialSystemLock(IMaterialSystem* matSys)
{
	tMatSysLock fnLock = nullptr;
	tMatSysUnlock fnUnlock = nullptr;
	if (!ResolveMatSysLockFns(matSys, fnLock, fnUnlock))
		return;
	m_LockHandle = fnLock(matSys);
	m_MatSys = matSys;
	m_UnlockFn = fnUnlock;
}

ScopedMaterialSystemLock::~ScopedMaterialSystemLock()
{
	if (m_UnlockFn && m_MatSys)
		m_UnlockFn(m_MatSys, m_LockHandle);
	m_UnlockFn = nullptr;
	m_LockHandle = nullptr;
	m_MatSys = nullptr;
}
