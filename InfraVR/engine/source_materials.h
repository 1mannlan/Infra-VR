#pragma once

class IMaterial;
class IMaterialSystem;

// Shared pinned material handle slot with clean level-transition release vs. final shutdown.
class PinnedMaterialSlot
{
public:
	PinnedMaterialSlot() = default;
	~PinnedMaterialSlot();

	PinnedMaterialSlot(const PinnedMaterialSlot&) = delete;
	PinnedMaterialSlot& operator=(const PinnedMaterialSlot&) = delete;

	IMaterial* Get(IMaterialSystem* matSys, const char* name, const char* group);
	void Release();

	// Releases all pinned materials at level transitions without disabling future Get() calls.
	static void ReleaseAllForLevelTransition();

	// Final teardown: suppresses further Get()/DecrementReferenceCount() calls on shutdown.
	static void Shutdown();

	// Loader-lock-safe disarm: suppresses all future Get()/DecrementReferenceCount() calls
	// (including static ~PinnedMaterialSlot destructors at DLL_PROCESS_DETACH) without invoking engine vtables.
	static void DisarmForShutdown() noexcept;

private:
	void ReleaseLocked();
	static void DrainAllLockedAndRelease(bool checkShuttingDown);

	IMaterial* m_Mat = nullptr;
	unsigned long long m_LastRetryMs = 0;
	bool m_Registered = false;
};

// Ensures shader vars are precached via FindVar("$flags") before invoking IMaterial::SetMaterialVarFlag,
// avoiding INFRA materialsystem.dll's null m_pShaderParams[0] dereference on freshly loaded materials.
bool SafeSetMaterialVarFlag(IMaterial* mat, int flag, bool on);

// Acquires IMaterialSystem::Lock() (slot 115) / Unlock() (slot 116) to drain the material queue
// before synchronous IMaterialVar / RefreshPreservingMaterialVars / VR texture-download mutations.
class ScopedMaterialSystemLock
{
public:
	explicit ScopedMaterialSystemLock(IMaterialSystem* matSys);
	~ScopedMaterialSystemLock();

	ScopedMaterialSystemLock(const ScopedMaterialSystemLock&) = delete;
	ScopedMaterialSystemLock& operator=(const ScopedMaterialSystemLock&) = delete;

	bool IsLocked() const noexcept { return m_UnlockFn != nullptr; }

private:
	using tUnlockFn = void(__thiscall*)(void* thisptr, void* lockHandle);
	IMaterialSystem* m_MatSys = nullptr;
	void*            m_LockHandle = nullptr;
	tUnlockFn        m_UnlockFn = nullptr;
};
