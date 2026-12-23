#pragma once

#include "../core/startup.h"
#include "../sdk/vector.h"

#include <atomic>
#include <cstdint>

class IClientEntityList;
class IEngineTrace;
class IEngineClient;
class IMaterialSystem;
class IBaseClientDLL;
class CBaseEntity;
class IModelInfo;
class IMaterial;
class IInput;
class ISurface;
class IPanel;
class C_BasePlayer;
struct model_t;

class Game;
class Offsets;
class VR;
class Hooks;

inline std::atomic<Game*>    g_GameAtomic{ nullptr };
inline std::atomic<bool>     g_GameAcceptingLeases{ false };
inline std::atomic<uint32_t> g_GameActiveLeases{ 0 };

class Game
{
public:
	struct Lease
	{
		Game* ptr = nullptr;
		Lease() = default;
		explicit Lease(Game* p) noexcept : ptr(p) {}
		~Lease() { Reset(); }
		Lease(const Lease&) = delete;
		Lease& operator=(const Lease&) = delete;
		Lease(Lease&& other) noexcept : ptr(other.ptr) { other.ptr = nullptr; }
		Lease& operator=(Lease&& other) noexcept
		{
			if (this != &other)
			{
				Reset();
				ptr = other.ptr;
				other.ptr = nullptr;
			}
			return *this;
		}
		void Reset() noexcept
		{
			if (ptr)
			{
				g_GameActiveLeases.fetch_sub(1, std::memory_order_seq_cst);
				ptr = nullptr;
			}
		}
		Game* Get() const noexcept { return ptr; }
		Game* operator->() const noexcept { return ptr; }
		explicit operator bool() const noexcept { return ptr != nullptr; }
	};

	static Lease AcquireLease() noexcept
	{
		g_GameActiveLeases.fetch_add(1, std::memory_order_seq_cst);
		Game* const g = g_GameAtomic.load(std::memory_order_seq_cst);
		if (!g || !g_GameAcceptingLeases.load(std::memory_order_seq_cst))
		{
			g_GameActiveLeases.fetch_sub(1, std::memory_order_seq_cst);
			return Lease{};
		}
		return Lease(g);
	}

	IClientEntityList* m_ClientEntityList = nullptr;
	IEngineTrace*      m_EngineTrace = nullptr;
	IEngineClient*     m_EngineClient = nullptr;
	IMaterialSystem*   m_MaterialSystem = nullptr;
	IBaseClientDLL*    m_BaseClientDll = nullptr;
	IModelInfo*        m_ModelInfo = nullptr;
	IInput*            m_VguiInput = nullptr;
	ISurface*          m_VguiSurface = nullptr;
	IPanel*            m_VguiPanel = nullptr;

	uintptr_t m_BaseEngine = 0;
	uintptr_t m_BaseClient = 0;
	uintptr_t m_BaseServer = 0;
	uintptr_t m_BaseMaterialSystem = 0;
	uintptr_t m_CachedGpGlobalsSlot = 0;

	Offsets* m_Offsets = nullptr;
	VR*      m_VR = nullptr;
	Hooks*   m_Hooks = nullptr;

	std::atomic<bool> m_Initialized{ false };
	bool m_ShutdownDrained = false;
	bool m_AudioDrainFailed = false;

	Game();
	Game(const Game&) = delete;
	Game& operator=(const Game&) = delete;
	Game(Game&&) = delete;
	Game& operator=(Game&&) = delete;
	virtual ~Game();

	bool ShutdownAndDrain();

	// Hook-thread-only fast accessor: callers outside active hook detours must use AcquireLease().
	static Game* Get() noexcept { return g_GameAtomic.load(std::memory_order_acquire); }

	void* GetInterface(const char* dllname, const char* interfacename);

	CBaseEntity* GetClientEntity(int entityIndex);
	void ClientCmd_Unrestricted(const char* szCmdString);
	int GetMaxEntities() const;

	using tCreateInterface = void* (__cdecl*)(const char* name, int* returnCode);
};
