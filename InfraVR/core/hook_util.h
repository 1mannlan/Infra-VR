#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "MinHook.h"
#include "log.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <typeinfo>
#include <utility>

// Atomic callable function pointer wrapper using acquire loads on reads/invocations
// and release stores on hook creation/removal.
template <typename T>
struct AtomicFnPtr
{
	std::atomic<T> m_Ptr{ nullptr };

	AtomicFnPtr() noexcept = default;
	AtomicFnPtr(const AtomicFnPtr&) = delete;
	AtomicFnPtr& operator=(const AtomicFnPtr&) = delete;

	T Load() const noexcept { return m_Ptr.load(std::memory_order_acquire); }
	void Store(T ptr) noexcept { m_Ptr.store(ptr, std::memory_order_release); }
	AtomicFnPtr& operator=(T ptr) noexcept { Store(ptr); return *this; }
	operator T() const noexcept { return Load(); }
	explicit operator bool() const noexcept { return Load() != nullptr; }

	template <typename... Args>
	auto operator()(Args&&... args) const -> decltype(std::declval<T>()(std::forward<Args>(args)...))
	{
		return Load()(std::forward<Args>(args)...);
	}
};

// Serializes MinHook creation/enable/disable/apply operations across threads.
namespace MinHookSync
{
	inline std::mutex& PatchSuspendMutex() noexcept
	{
		static std::mutex s_Mutex;
		return s_Mutex;
	}

	class ScopedBatchLock
	{
	public:
		ScopedBatchLock() : m_Lock(PatchSuspendMutex()) {}
		ScopedBatchLock(const ScopedBatchLock&) = delete;
		ScopedBatchLock& operator=(const ScopedBatchLock&) = delete;

	private:
		std::lock_guard<std::mutex> m_Lock;
	};

	inline MH_STATUS EnableHook(LPVOID target)
	{
		std::lock_guard<std::mutex> lock(PatchSuspendMutex());
		return MH_EnableHook(target);
	}

	inline MH_STATUS DisableHook(LPVOID target)
	{
		std::lock_guard<std::mutex> lock(PatchSuspendMutex());
		return MH_DisableHook(target);
	}

	inline MH_STATUS RemoveHook(LPVOID target)
	{
		std::lock_guard<std::mutex> lock(PatchSuspendMutex());
		return MH_RemoveHook(target);
	}

	inline MH_STATUS ApplyQueued()
	{
		std::lock_guard<std::mutex> lock(PatchSuspendMutex());
		return MH_ApplyQueued();
	}

	inline MH_STATUS Uninitialize()
	{
		std::lock_guard<std::mutex> lock(PatchSuspendMutex());
		return MH_Uninitialize();
	}
}

// Non-copyable, non-throwing MinHook wrapper.
template <typename T>
struct Hook
{
	AtomicFnPtr<T> fOriginal{};
	LPVOID pTarget = nullptr;
	bool isEnabled = false;

	Hook() = default;
	~Hook() = default;
	Hook(const Hook&) = delete;
	Hook& operator=(const Hook&) = delete;
	Hook(Hook&&) = delete;
	Hook& operator=(Hook&&) = delete;

	bool createHook(LPVOID targetFunc, LPVOID detourFunc)
	{
		if (!targetFunc || !detourFunc)
		{
			VRLog::Warn("Hook::createHook skipped null target/detour for %s", typeid(T).name());
			return false;
		}
		if (pTarget)
		{
			if (pTarget == targetFunc)
				return true;
			removeHook();
		}
		T origTmp = nullptr;
		MH_STATUS status = MH_OK;
		{
			std::lock_guard<std::mutex> lock(MinHookSync::PatchSuspendMutex());
			status = MH_CreateHook(targetFunc, detourFunc, reinterpret_cast<LPVOID*>(&origTmp));
		}
		if (status != MH_OK)
		{
			VRLog::Error("MH_CreateHook failed (status=%d) for %s", static_cast<int>(status), typeid(T).name());
			return false;
		}
		fOriginal.Store(origTmp);
		pTarget = targetFunc;
		return true;
	}

	MH_STATUS queueEnableHookLocked() noexcept
	{
		if (!pTarget)
			return MH_ERROR_NOT_CREATED;
		if (isEnabled)
			return MH_OK;
		return MH_QueueEnableHook(pTarget);
	}

	void markEnabled() noexcept
	{
		if (pTarget)
			isEnabled = true;
	}

	bool enableHook()
	{
		if (!pTarget)
		{
			VRLog::Warn("Hook::enableHook skipped (no target) for %s", typeid(T).name());
			return false;
		}
		if (isEnabled)
			return true;

		const MH_STATUS status = MinHookSync::EnableHook(pTarget);
		if (status != MH_OK)
		{
			VRLog::Error("MH_EnableHook failed (status=%d) for %s", static_cast<int>(status), typeid(T).name());
			return false;
		}
		isEnabled = true;
		return true;
	}

	bool disableHook()
	{
		if (!pTarget || !isEnabled)
			return true;
		const MH_STATUS status = MinHookSync::DisableHook(pTarget);
		if (status != MH_OK)
		{
			VRLog::Warn("MH_DisableHook failed (status=%d) for %s", static_cast<int>(status), typeid(T).name());
			return false;
		}
		isEnabled = false;
		return true;
	}

	void removeHook()
	{
		if (!pTarget)
		{
			fOriginal.Store(nullptr);
			isEnabled = false;
			return;
		}
		if (isEnabled)
		{
			MinHookSync::DisableHook(pTarget);
			isEnabled = false;
		}
		MinHookSync::RemoveHook(pTarget);
		pTarget = nullptr;
		fOriginal.Store(nullptr);
	}
};

// Exception-safe RAII value guard for detour re-entrancy/state restoration.
template <typename T>
class ScopeRestore
{
public:
	ScopeRestore(T& ref, const T& tempValue) : m_Ref(ref), m_Prev(ref) { m_Ref = tempValue; }
	explicit ScopeRestore(T& ref) : m_Ref(ref), m_Prev(ref) {}
	~ScopeRestore() { m_Ref = m_Prev; }

	ScopeRestore(const ScopeRestore&) = delete;
	ScopeRestore& operator=(const ScopeRestore&) = delete;

private:
	T& m_Ref;
	T  m_Prev;
};

// One-time startup code patcher with executable-page verification and clean restore.
class SafePatchSite
{
public:
	static constexpr size_t kMaxPatchBytes = 16;

	explicit SafePatchSite(bool restoreOnDestruct = true) noexcept
		: m_RestoreOnDestruct(restoreOnDestruct)
	{
	}

	~SafePatchSite()
	{
		if (m_RestoreOnDestruct)
			Restore();
	}

	SafePatchSite(const SafePatchSite&) = delete;
	SafePatchSite& operator=(const SafePatchSite&) = delete;

	bool Apply(
		void* address,
		const uint8_t* newBytes,
		size_t size,
		const uint8_t* expectedOrig = nullptr,
		const char* label = nullptr,
		bool allowLog = true)
	{
		return ApplyImpl(address, newBytes, size, expectedOrig, label, false, allowLog);
	}

	static bool ApplyPermanent(
		void* address,
		const uint8_t* newBytes,
		size_t size,
		const uint8_t* expectedOrig = nullptr,
		const char* label = nullptr,
		bool allowLog = true)
	{
		SafePatchSite site(false);
		return site.ApplyImpl(address, newBytes, size, expectedOrig, label, true, allowLog);
	}

	void Restore()
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		if (!m_Applied || !m_Address || m_Size == 0)
			return;

		if (IsCommittedExecutable(m_Address, m_Size, m_AllocationBase))
		{
			std::lock_guard<std::mutex> patchLock(MinHookSync::PatchSuspendMutex());
			DWORD oldProt = 0;
			if (VirtualProtect(m_Address, m_Size, PAGE_EXECUTE_READWRITE, &oldProt))
			{
				std::memcpy(m_Address, m_OrigBytes.data(), m_Size);
				DWORD dummy = 0;
				VirtualProtect(m_Address, m_Size, oldProt, &dummy);
				FlushInstructionCache(GetCurrentProcess(), m_Address, m_Size);
			}
		}

		m_Applied = false;
		m_Address = nullptr;
		m_AllocationBase = nullptr;
		m_Size = 0;
	}

	void Disarm() noexcept
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Applied = false;
		m_Address = nullptr;
		m_AllocationBase = nullptr;
		m_Size = 0;
	}

	bool IsApplied() const noexcept
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		return m_Applied;
	}

private:
	static bool IsCommittedExecutable(
		const void* address,
		size_t size,
		void* expectedAllocBase = nullptr,
		void** outAllocBase = nullptr) noexcept
	{
		MEMORY_BASIC_INFORMATION mbi{};
		if (VirtualQuery(address, &mbi, sizeof(mbi)) == 0)
			return false;
		const uintptr_t addrVal = reinterpret_cast<uintptr_t>(address);
		const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
		const DWORD baseProt = mbi.Protect & 0xFFu;
		const bool isExec =
			baseProt == PAGE_EXECUTE ||
			baseProt == PAGE_EXECUTE_READ ||
			baseProt == PAGE_EXECUTE_READWRITE ||
			baseProt == PAGE_EXECUTE_WRITECOPY;
		const bool ok =
			mbi.State == MEM_COMMIT &&
			isExec &&
			(mbi.Protect & PAGE_GUARD) == 0u &&
			(expectedAllocBase == nullptr || mbi.AllocationBase == expectedAllocBase) &&
			addrVal < regionEnd &&
			(regionEnd - addrVal) >= size;
		if (ok && outAllocBase)
			*outAllocBase = mbi.AllocationBase;
		return ok;
	}

	bool ApplyImpl(
		void* address,
		const uint8_t* newBytes,
		size_t size,
		const uint8_t* expectedOrig,
		const char* label,
		bool permanent,
		bool allowLog)
	{
		if (!address || !newBytes || size == 0 || size > kMaxPatchBytes)
			return false;

		std::lock_guard<std::mutex> lock(m_Mutex);
		if (m_Applied && m_Address == address && m_Size == size)
			return true;

		void* allocBase = nullptr;
		if (!IsCommittedExecutable(address, size, nullptr, &allocBase))
		{
			if (allowLog)
				VRLog::Warn("SafePatchSite '%s' target is not committed executable code", label ? label : "unnamed");
			return false;
		}

		{
			std::lock_guard<std::mutex> patchLock(MinHookSync::PatchSuspendMutex());
			DWORD oldProt = 0;
			if (!VirtualProtect(address, size, PAGE_EXECUTE_READWRITE, &oldProt))
			{
				if (allowLog)
					VRLog::Error("SafePatchSite '%s' VirtualProtect failed (%lu)", label ? label : "unnamed", static_cast<unsigned long>(GetLastError()));
				return false;
			}

			if (expectedOrig && std::memcmp(address, expectedOrig, size) != 0)
			{
				DWORD dummy = 0;
				VirtualProtect(address, size, oldProt, &dummy);
				if (allowLog)
					VRLog::Warn("SafePatchSite '%s' original byte mismatch — skipping patch", label ? label : "unnamed");
				return false;
			}

			if (!permanent)
			{
				std::memcpy(m_OrigBytes.data(), address, size);
				m_Address = address;
				m_AllocationBase = allocBase;
				m_Size = size;
				m_Applied = true;
			}

			std::memcpy(address, newBytes, size);
			DWORD dummy = 0;
			VirtualProtect(address, size, oldProt, &dummy);
			FlushInstructionCache(GetCurrentProcess(), address, size);
		}
		return true;
	}

	mutable std::mutex m_Mutex;
	void*  m_Address = nullptr;
	void*  m_AllocationBase = nullptr;
	size_t m_Size = 0;
	bool   m_Applied = false;
	bool   m_RestoreOnDestruct = true;
	std::array<uint8_t, kMaxPatchBytes> m_OrigBytes{};
};
