#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "game.h"
#include "cvar.h"
#include "memstack_patch.h"
#include "offsets.h"
#include "sigscanner.h"
#include "source_entities.h"
#include "../core/crash_handler.h"
#include "../core/log.h"
#include "../render/d3d9_proxy.h"
#include "../sdk/sdk.h"
#include "../vr/vr_session.h"
#include "../hooks/hooks_manager.h"
#include "MinHook.h"

#include <cstdio>
#include <string>

Game::Game()
{
	VRLog::SetCurrentPhase("game_ctor");
	VRLog::Info("Game initialization starting (shared 30s deadline)...");

	const ULONGLONG deadlineTick = GetTickCount64() + 30000ULL;

	auto waitForModule = [&](const char* modName, uintptr_t& baseOut) -> bool {
		if (InfraVRStartup::IsShutdownRequested())
			return false;
		HMODULE hMod = GetModuleHandleA(modName);
		while (!hMod)
		{
			if (InfraVRStartup::IsShutdownRequested() || GetTickCount64() >= deadlineTick)
				return false;
			Sleep(50);
			hMod = GetModuleHandleA(modName);
		}
		baseOut = reinterpret_cast<uintptr_t>(hMod);
		return true;
	};

	uintptr_t baseVguiMatSurface = 0;
	uintptr_t baseVgui2 = 0;
	if (!waitForModule("client.dll", m_BaseClient) ||
	    !waitForModule("engine.dll", m_BaseEngine) ||
	    !waitForModule("materialsystem.dll", m_BaseMaterialSystem) ||
	    !waitForModule("server.dll", m_BaseServer) ||
	    !waitForModule("vgui2.dll", baseVgui2) ||
	    !waitForModule("vguimatsurface.dll", baseVguiMatSurface))
	{
		VRLog::Error("Timed out waiting for required Source Engine modules within 30s.");
		D3D9Proxy::SetFlatFallbackMode();
		return;
	}

	// Expand materialsystem.dll CMemoryStack budgets once.
	InfraVRMemPatch::EnsureVRMaterialSystemStackBudgets();
	CrashHandler::RefreshModuleTable();
	SigScanner::ClientRanges().Update(m_BaseClient);
	SigScanner::ServerRanges().Update(m_BaseServer);

	m_ClientEntityList = static_cast<IClientEntityList*>(GetInterface("client.dll", "VClientEntityList003"));
	m_EngineTrace      = static_cast<IEngineTrace*>(GetInterface("engine.dll", "EngineTraceClient004"));
	m_EngineClient     = static_cast<IEngineClient*>(GetInterface("engine.dll", "VEngineClient015"));
	m_MaterialSystem   = static_cast<IMaterialSystem*>(GetInterface("MaterialSystem.dll", "VMaterialSystem080"));
	m_ModelInfo        = static_cast<IModelInfo*>(GetInterface("engine.dll", "VModelInfoClient004"));
	m_VguiInput        = static_cast<IInput*>(GetInterface("vgui2.dll", "VGUI_InputInternal001"));
	m_VguiSurface      = static_cast<ISurface*>(GetInterface("vguimatsurface.dll", "VGUI_Surface031"));
	m_VguiPanel        = static_cast<IPanel*>(GetInterface("vgui2.dll", "VGUI_Panel009"));

	static constexpr const char* kClientIfaceVersions[] = { "VClient017", "VClient016", "VClient018", "VClient015" };
	for (const char* ver : kClientIfaceVersions)
	{
		if (void* p = GetInterface("client.dll", ver))
		{
			m_BaseClientDll = static_cast<IBaseClientDLL*>(p);
			break;
		}
	}

	// Log missing interface names only (never raw ASLR pointers).
	std::string missing;
	auto checkIface = [&](const void* ptr, const char* name) {
		if (!ptr)
		{
			if (!missing.empty()) missing += ", ";
			missing += name;
		}
	};
	checkIface(m_ClientEntityList, "VClientEntityList003");
	checkIface(m_EngineTrace, "EngineTraceClient004");
	checkIface(m_EngineClient, "VEngineClient015");
	checkIface(m_MaterialSystem, "VMaterialSystem080");
	checkIface(m_ModelInfo, "VModelInfoClient004");
	checkIface(m_VguiInput, "VGUI_InputInternal001");
	checkIface(m_VguiSurface, "VGUI_Surface031");
	checkIface(m_VguiPanel, "VGUI_Panel009");
	checkIface(m_BaseClientDll, "VClient015-018");

	if (!missing.empty())
	{
		VRLog::Error("Failed to acquire required Source Engine interfaces: %s", missing.c_str());
		D3D9Proxy::SetFlatFallbackMode();
		return;
	}

	VRCvar::Init();

	VRLog::SetCurrentPhase("offsets");
	m_Offsets = new Offsets();
	if (m_Offsets && m_Offsets->CBaseEntity_entindex.address)
	{
		const auto* fn = reinterpret_cast<const uint8_t*>(m_Offsets->CBaseEntity_entindex.address);
		if (SigScanner::IsReadableMemoryRange(fn, 16) &&
		    fn[0] == 0x8Bu && fn[1] == 0x41u && fn[2] == 0x1Cu && fn[8] == 0x8Bu && fn[9] == 0x0Du)
		{
			const uintptr_t slot = *reinterpret_cast<const uintptr_t*>(fn + 10);
			if (SigScanner::IsReadableMemoryRange(reinterpret_cast<const void*>(slot), sizeof(uintptr_t)))
				m_CachedGpGlobalsSlot = slot;
		}
	}

	// Initialize MinHook before creating VR / Hooks so audio & window-focus hooks work cleanly.
	VRLog::SetCurrentPhase("minhook_init");
	const MH_STATUS mhInit = MH_Initialize();
	if (mhInit != MH_OK && mhInit != MH_ERROR_ALREADY_INITIALIZED)
	{
		VRLog::Error("MH_Initialize failed (%d); falling back cleanly.", static_cast<int>(mhInit));
		D3D9Proxy::SetFlatFallbackMode();
		return;
	}

	if (InfraVRStartup::IsShutdownRequested())
		return;

	// Probe VR session; if SteamVR is not running, fall back gracefully to 2D desktop INFRA without popups.
	VRLog::SetCurrentPhase("vr_init");
	m_VR = new VR(this);
	if (!m_VR || !m_VR->m_IsInitialized)
	{
		VRLog::Info("SteamVR not active or VR init unavailable — running INFRA in 2D desktop flatscreen mode.");
		D3D9Proxy::SetFlatFallbackMode();
		return;
	}

	if (InfraVRStartup::IsShutdownRequested())
		return;

	// Construct Hooks before publishing m_Initialized/g_GameAtomic.
	VRLog::SetCurrentPhase("hooks_init");
	m_Hooks = new Hooks(this);
	if (!m_Hooks || !m_Hooks->IsReady())
	{
		VRLog::Error("Hooks activation failed; aborting VR initialization and falling back to 2D flatscreen mode.");
		D3D9Proxy::SetFlatFallbackMode();
		return;
	}
	if (InfraVRStartup::IsShutdownRequested())
		return;
	m_Initialized.store(true, std::memory_order_release);
	g_GameAcceptingLeases.store(true, std::memory_order_release);
	g_GameAtomic.store(this, std::memory_order_release);
	m_Hooks->Activate();
	VRLog::SetCurrentPhase("running");
	VRLog::Info("Game, VR, and Hooks initialized successfully.");
}

Game::~Game()
{
	if (!m_ShutdownDrained)
		ShutdownAndDrain();
}

bool Game::ShutdownAndDrain()
{
	if (m_ShutdownDrained)
		return true;

	VRLog::SetCurrentPhase("game_dtor");
	m_Initialized.store(false, std::memory_order_seq_cst);
	g_GameAcceptingLeases.store(false, std::memory_order_seq_cst);
	Game* expectedGame = this;
	g_GameAtomic.compare_exchange_strong(
		expectedGame,
		nullptr,
		std::memory_order_seq_cst,
		std::memory_order_seq_cst);

	bool leaseDrained = true;
	if (g_GameActiveLeases.load(std::memory_order_seq_cst) != 0)
	{
		const ULONGLONG deadline = GetTickCount64() + 500ULL;
		while (g_GameActiveLeases.load(std::memory_order_seq_cst) != 0)
		{
			if (GetTickCount64() >= deadline)
			{
				leaseDrained = false;
				break;
			}
			Sleep(1);
		}
	}
	if (!leaseDrained)
	{
		VRLog::Warn("Game::ShutdownAndDrain(): timed out waiting for %u active Game::Lease(s); skipping destructive VR teardown.",
			g_GameActiveLeases.load(std::memory_order_seq_cst));
	}

	bool hooksDrained = true;
	bool audioDrained = true;
	if (m_Hooks)
	{
		m_Hooks->ShutdownAndDrain(hooksDrained, audioDrained);
		if (!audioDrained)
			m_AudioDrainFailed = true;
		if (leaseDrained && hooksDrained && audioDrained && !m_AudioDrainFailed)
		{
			delete m_Hooks;
			m_Hooks = nullptr;
		}
		else
		{
			VRLog::Warn("Game::ShutdownAndDrain(): Hooks/audio/leases did not drain (leaseDrained=%d, hooksDrained=%d, audioDrained=%d, priorAudioFail=%d); keeping Hooks alive to avoid UAF.",
				leaseDrained ? 1 : 0, hooksDrained ? 1 : 0, audioDrained ? 1 : 0, m_AudioDrainFailed ? 1 : 0);
		}
	}

	const bool focusDrained = m_VR ? m_VR->DrainBackgroundFocusHook() : true;
	if (!focusDrained)
	{
		VRLog::Warn("Game::ShutdownAndDrain(): VR focus hook did not drain; keeping VR/Offsets alive to avoid UAF.");
	}

	const bool effectiveAudioDrained = audioDrained && !m_AudioDrainFailed;
	const bool safeToDestroySubsystems = (leaseDrained && hooksDrained && effectiveAudioDrained && focusDrained);
	if (safeToDestroySubsystems)
	{
		if (m_VR)
		{
			m_VR->ShutdownDestructiveResources();
			delete m_VR;
			m_VR = nullptr;
		}
		if (m_Offsets)
		{
			delete m_Offsets;
			m_Offsets = nullptr;
		}
		VRCvar::Shutdown();
	}

	if (safeToDestroySubsystems && Hooks::ShouldUninitializeMinHookOnShutdown())
		MinHookSync::Uninitialize();

	const bool fullyDrained = safeToDestroySubsystems;
	if (fullyDrained)
		m_ShutdownDrained = true;
	return fullyDrained;
}

void* Game::GetInterface(const char* dllname, const char* interfacename)
{
	HMODULE hMod = GetModuleHandleA(dllname);
	if (!hMod)
		return nullptr;

	auto CreateInterface = reinterpret_cast<tCreateInterface>(GetProcAddress(hMod, "CreateInterface"));
	if (!CreateInterface)
		return nullptr;

	int returnCode = 0;
	return CreateInterface(interfacename, &returnCode);
}

CBaseEntity* Game::GetClientEntity(int entityIndex)
{
	if (!m_ClientEntityList)
		return nullptr;
	return reinterpret_cast<CBaseEntity*>(m_ClientEntityList->GetClientEntity(entityIndex));
}

void Game::ClientCmd_Unrestricted(const char* szCmdString)
{
	if (m_EngineClient && szCmdString)
		m_EngineClient->ClientCmd_Unrestricted(szCmdString);
}

int Game::GetMaxEntities() const
{
	if (m_CachedGpGlobalsSlot != 0)
	{
		const uintptr_t gpGlobals = *reinterpret_cast<const uintptr_t*>(m_CachedGpGlobalsSlot);
		// Binary-verified against INFRA engine.dll (+0x1256BC) & server.dll (+0x3329D4):
		// CGlobalVars::maxEntities is at +0x50 (+0x54 is serverCount, +0x58 is pEdicts).
		if (SigScanner::IsPlausibleUserPtr(reinterpret_cast<const void*>(gpGlobals + 0x50u), sizeof(int)))
		{
			const int maxEnts = *reinterpret_cast<const int*>(gpGlobals + 0x50u);
			if (maxEnts >= 64 && maxEnts <= 65536)
				return maxEnts;
		}
	}
	return SourceEntities::kMaxReasonableEntities;
}
