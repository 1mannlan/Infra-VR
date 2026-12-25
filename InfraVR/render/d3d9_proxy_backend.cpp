#include "d3d9_proxy_internal.h"
#include "../core/startup.h"
#include "../engine/sigscanner.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

// Direct3D9 backend DLL loader, OpenVR init guards, and Win32 exported d3d9.dll entrypoints.

namespace D3D9ProxyInternal
{
	std::atomic<bool> s_FlatFallbackMode{ false };
	std::atomic<bool> s_OpenVRInitAttempted{ false };
	std::atomic<bool> s_BackendReady{ false };
	HMODULE           s_BackendModule = nullptr;
	bool              s_BackendIsSystemD3D9 = false;
	BackendExports    s_Backend{};

	std::mutex& GetProxyInitMutex()
	{
		static std::mutex s_Mutex;
		return s_Mutex;
	}

	std::mutex& GetVrSurfaceMutex()
	{
		static std::mutex s_VrSurfaceMutex;
		return s_VrSurfaceMutex;
	}

	D3DMULTISAMPLE_TYPE ClampResetMsaa(D3DMULTISAMPLE_TYPE req)
	{
		switch (req)
		{
		case D3DMULTISAMPLE_16_SAMPLES:
		case D3DMULTISAMPLE_8_SAMPLES:
		case D3DMULTISAMPLE_4_SAMPLES:
		case D3DMULTISAMPLE_2_SAMPLES:
			return req;
		default:
			return D3DMULTISAMPLE_NONE;
		}
	}

	namespace
	{
		void ApplyDxvkEnvironmentFromConfig(const VRConfig& cfg)
		{
			const int texMemMb = cfg.vramOffload ? std::clamp(cfg.dxvkTextureMemoryMB, 32, 512) : 0;
			std::string val =
				"d3d9.maxFrameLatency = 1; "
				"d3d9.maxFrameRate = 0; "
				"d3d9.presentInterval = 0; "
				"d3d9.shaderModel = 3; "
				"d3d9.extraFrontbuffer = False; "
				"d3d9.noExplicitFrontBuffer = True; "
				"d3d9.textureMemory = " + std::to_string(texMemMb) + "; "
				"dxvk.enableOpenVR = True; "
				"dxvk.enableGraphicsPipelineLibrary = True; "
				"dxvk.enableMemoryDefrag = False;";

			// Append any user DXVK_CONFIG last so user settings override defaults.
			const DWORD existingLen = GetEnvironmentVariableA("DXVK_CONFIG", nullptr, 0);
			if (existingLen > 1)
			{
				std::string existing(existingLen, '\0');
				const DWORD copied = GetEnvironmentVariableA("DXVK_CONFIG", existing.data(), existingLen);
				if (copied > 0 && copied < existingLen)
				{
					existing.resize(copied);
					val += ' ';
					val += existing;
				}
			}
			SetEnvironmentVariableA("DXVK_CONFIG", val.c_str());
			VRLog::Info("DXVK_CONFIG: %s", val.c_str());
		}

		void ApplyWaterResolutionCommandLine(const VRConfig& cfg)
		{
			const int waterRes = VRMath::SanitizeWaterResolution(cfg.waterResolution);
			HMODULE tier0 = GetModuleHandleA("tier0.dll");
			if (!tier0)
				return;

			using FnCommandLine = void* (__cdecl*)();
			const auto fnCmdLine = reinterpret_cast<FnCommandLine>(GetProcAddress(tier0, "CommandLine"));
			if (!fnCmdLine)
				return;

			void* const cmdLine = fnCmdLine();
			if (!cmdLine || !SigScanner::IsReadableMemoryRange(cmdLine, sizeof(void*)))
				return;

			const uintptr_t vtbl = *reinterpret_cast<const uintptr_t*>(cmdLine);
			// Binary-verified against INFRA bin/tier0.dll CCommandLine vtable (0x1002F45C):
			//   slot 5  (+0x14): void __thiscall AppendParm(const char*, const char*) [ret 8]
			//   slot 10 (+0x28): int  __thiscall FindParm(const char*)                [ret 4]
			if (!vtbl || !SigScanner::IsReadableMemoryRange(reinterpret_cast<const void*>(vtbl), 11u * sizeof(void*)))
				return;

			using FnAppendParm = void (__thiscall*)(void*, const char*, const char*);
			using FnFindParm   = int  (__thiscall*)(void*, const char*);
			const auto fnAppendParm = *reinterpret_cast<const FnAppendParm*>(vtbl + 5u * sizeof(void*));
			const auto fnFindParm   = *reinterpret_cast<const FnFindParm*>(vtbl + 10u * sizeof(void*));
			if (!fnAppendParm || !fnFindParm ||
				!SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(fnAppendParm), 4u) ||
				!SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(fnFindParm), 4u))
			{
				return;
			}

			if (fnFindParm(cmdLine, "-reflectionTextureSize") != 0)
			{
				VRLog::Info("Water RT resolution: keeping explicit -reflectionTextureSize launch parameter.");
				return;
			}

			char resBuf[16]{};
			std::snprintf(resBuf, sizeof(resBuf), "%d", waterRes);
			fnAppendParm(cmdLine, "-reflectionTextureSize", resBuf);
			VRLog::Info("Water RT resolution: %dx%d (-reflectionTextureSize).", waterRes, waterRes);
		}

		template <typename T>
		void BindExport(HMODULE mod, const char* name, T& outFn)
		{
			outFn = mod ? reinterpret_cast<T>(GetProcAddress(mod, name)) : nullptr;
		}

		HMODULE LoadSystemD3D9()
		{
			return LoadLibraryExW(L"d3d9.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		}
	}

	bool EnsureBackendLoaded(bool preferSystemFallback)
	{
		if (s_BackendReady.load(std::memory_order_acquire))
			return true;

		std::lock_guard<std::mutex> lock(GetProxyInitMutex());
		if (s_BackendReady.load(std::memory_order_acquire))
			return true;
		if (s_BackendModule)
			return s_Backend.create9 != nullptr;

		if (!VRLog::IsInitialized())
			VRLog::Init();

		HMODULE mod = nullptr;
		bool isSys = false;

		if (!preferSystemFallback)
		{
			InfraVRMemPatch::EnsureVRMaterialSystemStackBudgets();
			const VRConfig cfg = VRConfigUtil::GetEarlyOrGlobalConfig();
			ApplyWaterResolutionCommandLine(cfg);
			ApplyDxvkEnvironmentFromConfig(cfg);

			auto tryLoadDxvk = [](const std::filesystem::path& path, const char* label) -> HMODULE
			{
				// Safe DLL load search order: only the DLL's own directory + System32 (never CWD or PATH).
				HMODULE h = LoadLibraryExW(
					path.c_str(),
					nullptr,
					LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
				if (!h)
				{
					const DWORD err = GetLastError();
					VRLog::LogCriticalError("Could not load %s '%ls' (Win32 error %lu).", label, path.c_str(), err);
					return nullptr;
				}
				if (!GetProcAddress(h, "Direct3DCreate9"))
				{
					VRLog::LogCriticalError("%s '%ls' does not export Direct3DCreate9; unloading.", label, path.c_str());
					FreeLibrary(h);
					return nullptr;
				}
				VRLog::Info("Loaded %s: %ls", label, path.c_str());
				return h;
			};

			// Optional generic user override (e.g. DXVK-Sarek for Vulkan 1.1/1.2 legacy drivers or custom builds).
			const std::filesystem::path gameRoot = VRLog::GetGameRootDirectory();
			std::error_code ec;
			if (!gameRoot.empty() && gameRoot.is_absolute())
			{
				const std::filesystem::path customDxvkPath = gameRoot / L"VR" / L"dxvk_d3d9.dll";
				if (std::filesystem::is_regular_file(customDxvkPath, ec))
				{
					mod = tryLoadDxvk(customDxvkPath, "custom DXVK override");
					if (!mod)
						VRLog::Warn("Falling back from failed custom DXVK override to bundled bin\\dxvk_d3d9.dll.");
				}
			}

			if (!mod)
			{
				const std::filesystem::path moduleDir = VRLog::GetCurrentModuleDirectory(reinterpret_cast<const void*>(&EnsureBackendLoaded));
				if (moduleDir.empty() || !moduleDir.is_absolute())
				{
					VRLog::LogCriticalError("Unable to resolve absolute proxy DLL directory for secure dxvk_d3d9.dll loading.");
				}
				else
				{
					mod = tryLoadDxvk(moduleDir / L"dxvk_d3d9.dll", "Stock-DXVK backend");
				}
			}
		}

		if (!mod)
		{
			mod = LoadSystemD3D9();
			isSys = true;
			s_FlatFallbackMode.store(true, std::memory_order_release);
			VRLog::Warn("Using native System32 d3d9.dll backend (2D flatscreen fallback active).");
		}

		if (!mod)
		{
			VRLog::LogCriticalError("Failed to load any D3D9 backend DLL (dxvk_d3d9.dll and System32 d3d9.dll both failed).");
			return false;
		}

		if (!GetProcAddress(mod, "Direct3DCreate9"))
		{
			VRLog::LogCriticalError("Loaded D3D9 backend DLL does not export Direct3DCreate9.");
			FreeLibrary(mod);
			return false;
		}

		s_BackendModule = mod;
		s_BackendIsSystemD3D9 = isSys;

		BindExport(mod, "Direct3DCreate9", s_Backend.create9);
		BindExport(mod, "Direct3DCreate9Ex", s_Backend.create9Ex);
		BindExport(mod, "Direct3DShaderValidatorCreate9", s_Backend.validator);
		BindExport(mod, "PSGPError", s_Backend.psgpError);
		BindExport(mod, "PSGPSampleTexture", s_Backend.psgpSample);
		BindExport(mod, "D3DPERF_BeginEvent", s_Backend.beginEvent);
		BindExport(mod, "D3DPERF_EndEvent", s_Backend.endEvent);
		BindExport(mod, "D3DPERF_GetStatus", s_Backend.getStatus);
		BindExport(mod, "D3DPERF_QueryRepeatFrame", s_Backend.queryRepeat);
		BindExport(mod, "D3DPERF_SetMarker", s_Backend.setMarker);
		BindExport(mod, "D3DPERF_SetOptions", s_Backend.setOptions);
		BindExport(mod, "D3DPERF_SetRegion", s_Backend.setRegion);
		BindExport(mod, "DebugSetLevel", s_Backend.debugLevel);
		BindExport(mod, "DebugSetMute", s_Backend.debugMute);
		BindExport(mod, "Direct3D9EnableMaximizedWindowedModeShim", s_Backend.shim);

		const bool ok = (s_Backend.create9 != nullptr);
		if (ok)
			s_BackendReady.store(true, std::memory_order_release);
		return ok;
	}

	bool PrepareCreate9Backend(bool& outFlatFallback)
	{
		InfraVRStartup::EnsureLoggingAndCrashInitialized();
		vr::IVRSystem* vrSys = D3D9Proxy::EnsureOpenVRInitialized();
		const bool wantFlat = (vrSys == nullptr) || D3D9Proxy::IsFlatFallbackMode();
		const bool loaded = EnsureBackendLoaded(wantFlat);
		outFlatFallback = wantFlat || D3D9Proxy::IsFlatFallbackMode() || s_BackendIsSystemD3D9;
		if (!outFlatFallback)
			InfraVRStartup::EnsureVRStartupEnvironmentPrepared();
		return loaded;
	}
}

namespace D3D9Proxy
{
	std::mutex& GetOpenVRRuntimeMutex()
	{
		static std::mutex s_OpenVRMutex;
		return s_OpenVRMutex;
	}

	vr::IVRSystem* EnsureOpenVRInitialized()
	{
		if (D3D9ProxyInternal::s_FlatFallbackMode.load(std::memory_order_acquire) ||
		    InfraVRStartup::IsShutdownRequested())
		{
			return nullptr;
		}

		std::lock_guard<std::mutex> lock(GetOpenVRRuntimeMutex());
		if (D3D9ProxyInternal::s_FlatFallbackMode.load(std::memory_order_acquire) ||
		    InfraVRStartup::IsShutdownRequested())
		{
			return nullptr;
		}

		if (vr::IVRSystem* existing = vr::VRSystem())
			return existing;

		if (D3D9ProxyInternal::s_OpenVRInitAttempted.load(std::memory_order_acquire))
			return nullptr;

		D3D9ProxyInternal::s_OpenVRInitAttempted.store(true, std::memory_order_release);

		vr::HmdError error = vr::VRInitError_None;
		vr::IVRSystem* system = vr::VR_Init(&error, vr::VRApplication_Scene);
		if (error != vr::VRInitError_None || !system)
		{
			const char* errDesc = vr::VR_GetVRInitErrorAsEnglishDescription(error);
			VRLog::LogCriticalError("OpenVR initialization failed (%d: %s). Switching cleanly to 2D flatscreen fallback mode.",
				static_cast<int>(error), errDesc ? errDesc : "Unknown");
			D3D9ProxyInternal::s_FlatFallbackMode.store(true, std::memory_order_release);
			return nullptr;
		}

		VRLog::Info("OpenVR runtime initialized before graphics device creation.");
		return system;
	}

	void NotifyVRSessionShutdown()
	{
		std::lock_guard<std::mutex> lock(GetOpenVRRuntimeMutex());
		if (vr::VRSystem())
		{
			vr::VR_Shutdown();
		}
		if (!InfraVRStartup::IsShutdownRequested())
			D3D9ProxyInternal::s_OpenVRInitAttempted.store(false, std::memory_order_release);
	}

	bool IsFlatFallbackMode()
	{
		return D3D9ProxyInternal::s_FlatFallbackMode.load(std::memory_order_acquire);
	}

	void SetFlatFallbackMode()
	{
		D3D9ProxyInternal::s_FlatFallbackMode.store(true, std::memory_order_release);
	}

	void GetConfiguredVRRenderTargetSize(uint32_t* outWidth, uint32_t* outHeight, float* outScale)
	{
		if (outWidth)  *outWidth = 0;
		if (outHeight) *outHeight = 0;

		if (IsFlatFallbackMode())
		{
			if (outScale) *outScale = 1.0f;
			return;
		}

		const VRConfig cfg = VRConfigUtil::GetEarlyOrGlobalConfig();
		auto gameLease = Game::AcquireLease();
		VR* const vr = gameLease ? gameLease->m_VR : nullptr;
		float renderScale = cfg.renderScale;
		if (vr)
		{
			const float vrScale = vr->m_RenderScale.load(std::memory_order_acquire);
			if (vrScale >= 0.5f && vrScale <= 2.0f)
				renderScale = vrScale;
		}
		renderScale = std::clamp(renderScale, 0.5f, 2.0f);
		if (outScale)
			*outScale = renderScale;

		uint32_t cap = static_cast<uint32_t>(std::clamp(cfg.maxEyeResolution, 1280, 4096));
		if (vr)
		{
			const uint32_t vrCap = vr->m_MaxEyeResolution.load(std::memory_order_acquire);
			if (vrCap >= 1280u && vrCap <= 4096u)
				cap = vrCap;
		}

		if (vr && vr->m_RenderWidth > 0 && vr->m_RenderHeight > 0)
		{
			if (outWidth)  *outWidth  = static_cast<uint32_t>(vr->m_RenderWidth);
			if (outHeight) *outHeight = static_cast<uint32_t>(vr->m_RenderHeight);
			return;
		}

		if (!EnsureOpenVRInitialized())
			return;

		uint32_t recW = 0, recH = 0;
		{
			std::lock_guard<std::mutex> lock(GetOpenVRRuntimeMutex());
			vr::IVRSystem* vrSys = vr::VRSystem();
			if (!vrSys || IsFlatFallbackMode() || InfraVRStartup::IsShutdownRequested())
				return;
			vrSys->GetRecommendedRenderTargetSize(&recW, &recH);
		}
		if (recW == 0 || recH == 0)
			return;

		uint32_t scaledW = 0, scaledH = 0;
		VRMath::ClampEyeResolutionProportional(recW, recH, renderScale, cap, scaledW, scaledH);

		if (outWidth)  *outWidth = scaledW;
		if (outHeight) *outHeight = scaledH;
	}

	bool QueryOpenVROutputDevice(uint64_t& outPhysDev, void* vkInstance)
	{
		outPhysDev = 0;
		if (!vkInstance || !EnsureOpenVRInitialized())
			return false;

		std::lock_guard<std::mutex> lock(GetOpenVRRuntimeMutex());
		vr::IVRSystem* vrSys = vr::VRSystem();
		if (!vrSys || IsFlatFallbackMode() || InfraVRStartup::IsShutdownRequested())
			return false;
		vrSys->GetOutputDevice(&outPhysDev, vr::TextureType_Vulkan, reinterpret_cast<VkInstance_T*>(vkInstance));
		return true;
	}

	void EnforceVRWindowedMode(HWND hwnd)
	{
		if (IsFlatFallbackMode())
			return;
		if (!hwnd || !IsWindow(hwnd) || IsIconic(hwnd))
			return;
		if (GetWindowThreadProcessId(hwnd, nullptr) != GetCurrentThreadId())
			return;

		static thread_local bool s_InEnforceWindow = false;
		if (s_InEnforceWindow)
			return;
		s_InEnforceWindow = true;

		struct ResetGuard { bool& flag; ~ResetGuard() { flag = false; } } guard{ s_InEnforceWindow };

		const VRConfig cfg = VRConfigUtil::GetEarlyOrGlobalConfig();
		const int targetW = std::clamp(cfg.desktopWindowWidth, 640, 3840);
		const int targetH = std::clamp(cfg.desktopWindowHeight, 480, 2160);

		const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
		const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
		const bool hasPopup = (style & WS_POPUP) != 0;
		const bool hasCaption = (style & WS_CAPTION) != 0;
		const bool hasTopmost = (exStyle & WS_EX_TOPMOST) != 0;

		RECT clientRect{};
		GetClientRect(hwnd, &clientRect);
		const int curClientW = clientRect.right - clientRect.left;
		const int curClientH = clientRect.bottom - clientRect.top;

		const bool invalidSize = (curClientW <= 0) || (curClientH <= 0);

		if (!hasPopup && hasCaption && !hasTopmost && !invalidSize)
			return;

		LONG_PTR desiredStyle = (style & ~static_cast<LONG_PTR>(WS_POPUP)) | WS_OVERLAPPEDWINDOW;
		LONG_PTR desiredExStyle = exStyle & ~static_cast<LONG_PTR>(WS_EX_TOPMOST);

		if (desiredStyle != style)
			SetWindowLongPtrW(hwnd, GWL_STYLE, desiredStyle);
		if (desiredExStyle != exStyle)
			SetWindowLongPtrW(hwnd, GWL_EXSTYLE, desiredExStyle);

		const bool styleChanged = (desiredStyle != style) || (desiredExStyle != exStyle);
		if (styleChanged || invalidSize)
		{
			const int applyW = invalidSize ? targetW : curClientW;
			const int applyH = invalidSize ? targetH : curClientH;
			RECT desiredRect{ 0, 0, applyW, applyH };
			AdjustWindowRectEx(&desiredRect, static_cast<DWORD>(desiredStyle), FALSE, static_cast<DWORD>(desiredExStyle));
			const int winW = desiredRect.right - desiredRect.left;
			const int winH = desiredRect.bottom - desiredRect.top;

			UINT flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_NOMOVE;
			int posX = 0;
			int posY = 0;

			RECT winRect{};
			GetWindowRect(hwnd, &winRect);
			if (winRect.left < -10000 || winRect.top < -10000)
			{
				HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
				MONITORINFO mi{ sizeof(mi) };
				if (GetMonitorInfoW(mon, &mi))
				{
					posX = mi.rcWork.left + std::max(0L, ((mi.rcWork.right - mi.rcWork.left) - winW) / 2);
					posY = mi.rcWork.top + std::max(0L, ((mi.rcWork.bottom - mi.rcWork.top) - winH) / 2);
					flags &= ~SWP_NOMOVE;
				}
			}

			SetWindowPos(hwnd, HWND_NOTOPMOST, posX, posY, winW, winH, flags);
		}
	}

	D3DMULTISAMPLE_TYPE MapSamplesToMultisampleType(uint32_t samples)
	{
		switch (samples)
		{
		case 16u: return D3DMULTISAMPLE_16_SAMPLES;
		case 8u:  return D3DMULTISAMPLE_8_SAMPLES;
		case 4u:  return D3DMULTISAMPLE_4_SAMPLES;
		case 2u:  return D3DMULTISAMPLE_2_SAMPLES;
		default:  return D3DMULTISAMPLE_NONE;
		}
	}

	uint32_t MapMultisampleTypeToSamples(D3DMULTISAMPLE_TYPE msaa)
	{
		switch (msaa)
		{
		case D3DMULTISAMPLE_16_SAMPLES: return 16u;
		case D3DMULTISAMPLE_8_SAMPLES:  return 8u;
		case D3DMULTISAMPLE_4_SAMPLES:  return 4u;
		case D3DMULTISAMPLE_2_SAMPLES:  return 2u;
		default:                        return 0u;
		}
	}
}

extern "C"
{
	IDirect3D9* WINAPI Direct3DCreate9(UINT SDKVersion)
	{
		bool flatFallback = false;
		if (!D3D9ProxyInternal::PrepareCreate9Backend(flatFallback) || !D3D9ProxyInternal::s_Backend.create9)
			return nullptr;

		IDirect3D9* raw = D3D9ProxyInternal::s_Backend.create9(SDKVersion);
		if (!raw)
		{
			VRLog::Error("Backend Direct3DCreate9(%u) returned null.", SDKVersion);
			return nullptr;
		}

		if (flatFallback && D3D9ProxyInternal::s_BackendIsSystemD3D9)
			return raw;

		IDirect3D9Ex* rawEx = nullptr;
		raw->QueryInterface(IID_IDirect3D9Ex, reinterpret_cast<void**>(&rawEx));

		auto* proxy = new D3D9ProxyInternal::ProxyDirect3D9Ex(raw, rawEx, false);
		if (rawEx) rawEx->Release();
		raw->Release();
		return static_cast<IDirect3D9*>(proxy);
	}

	HRESULT WINAPI Direct3DCreate9Ex(UINT SDKVersion, IDirect3D9Ex** ppDirect3D9Ex)
	{
		if (!ppDirect3D9Ex)
			return D3DERR_INVALIDCALL;
		*ppDirect3D9Ex = nullptr;

		bool flatFallback = false;
		if (!D3D9ProxyInternal::PrepareCreate9Backend(flatFallback) || !D3D9ProxyInternal::s_Backend.create9Ex)
			return D3DERR_NOTAVAILABLE;

		IDirect3D9Ex* rawEx = nullptr;
		const HRESULT hr = D3D9ProxyInternal::s_Backend.create9Ex(SDKVersion, &rawEx);
		if (FAILED(hr) || !rawEx)
		{
			VRLog::Error("Backend Direct3DCreate9Ex(%u) failed (HRESULT 0x%08lX).", SDKVersion, static_cast<unsigned long>(hr));
			return hr;
		}

		if (flatFallback && D3D9ProxyInternal::s_BackendIsSystemD3D9)
		{
			*ppDirect3D9Ex = rawEx;
			return D3D_OK;
		}

		*ppDirect3D9Ex = new D3D9ProxyInternal::ProxyDirect3D9Ex(static_cast<IDirect3D9*>(rawEx), rawEx, true);
		rawEx->Release();
		return D3D_OK;
	}

	void* WINAPI Direct3DShaderValidatorCreate9()
	{
		bool flatFallback = false;
		if (!D3D9ProxyInternal::PrepareCreate9Backend(flatFallback) || !D3D9ProxyInternal::s_Backend.validator)
			return nullptr;
		return D3D9ProxyInternal::s_Backend.validator();
	}

	void WINAPI PSGPError(void* a, UINT b, UINT c)
	{
		bool flatFallback = false;
		if (D3D9ProxyInternal::PrepareCreate9Backend(flatFallback) && D3D9ProxyInternal::s_Backend.psgpError)
			D3D9ProxyInternal::s_Backend.psgpError(a, b, c);
	}

	void WINAPI PSGPSampleTexture(void* a, UINT b, float(*const c)[4], UINT d, float(*const e)[4])
	{
		bool flatFallback = false;
		if (D3D9ProxyInternal::PrepareCreate9Backend(flatFallback) && D3D9ProxyInternal::s_Backend.psgpSample)
			D3D9ProxyInternal::s_Backend.psgpSample(a, b, c, d, e);
	}

	int WINAPI D3DPERF_BeginEvent(D3DCOLOR col, LPCWSTR wszName)
	{
		if (!D3D9ProxyInternal::s_BackendReady.load(std::memory_order_acquire))
			return 0;
		return D3D9ProxyInternal::s_Backend.beginEvent ? D3D9ProxyInternal::s_Backend.beginEvent(col, wszName) : 0;
	}

	int WINAPI D3DPERF_EndEvent()
	{
		if (!D3D9ProxyInternal::s_BackendReady.load(std::memory_order_acquire))
			return 0;
		return D3D9ProxyInternal::s_Backend.endEvent ? D3D9ProxyInternal::s_Backend.endEvent() : 0;
	}

	DWORD WINAPI D3DPERF_GetStatus()
	{
		if (!D3D9ProxyInternal::s_BackendReady.load(std::memory_order_acquire))
			return 0;
		return D3D9ProxyInternal::s_Backend.getStatus ? D3D9ProxyInternal::s_Backend.getStatus() : 0;
	}

	BOOL WINAPI D3DPERF_QueryRepeatFrame()
	{
		if (!D3D9ProxyInternal::s_BackendReady.load(std::memory_order_acquire))
			return FALSE;
		return D3D9ProxyInternal::s_Backend.queryRepeat ? D3D9ProxyInternal::s_Backend.queryRepeat() : FALSE;
	}

	void WINAPI D3DPERF_SetMarker(D3DCOLOR col, LPCWSTR wszName)
	{
		if (D3D9ProxyInternal::s_BackendReady.load(std::memory_order_acquire) && D3D9ProxyInternal::s_Backend.setMarker)
			D3D9ProxyInternal::s_Backend.setMarker(col, wszName);
	}

	void WINAPI D3DPERF_SetOptions(DWORD dwOptions)
	{
		if (D3D9ProxyInternal::s_BackendReady.load(std::memory_order_acquire) && D3D9ProxyInternal::s_Backend.setOptions)
			D3D9ProxyInternal::s_Backend.setOptions(dwOptions);
	}

	void WINAPI D3DPERF_SetRegion(D3DCOLOR col, LPCWSTR wszName)
	{
		if (D3D9ProxyInternal::s_BackendReady.load(std::memory_order_acquire) && D3D9ProxyInternal::s_Backend.setRegion)
			D3D9ProxyInternal::s_Backend.setRegion(col, wszName);
	}

	int WINAPI DebugSetLevel()
	{
		if (!D3D9ProxyInternal::s_BackendReady.load(std::memory_order_acquire))
			return 0;
		return D3D9ProxyInternal::s_Backend.debugLevel ? D3D9ProxyInternal::s_Backend.debugLevel() : 0;
	}

	void WINAPI DebugSetMute()
	{
		if (D3D9ProxyInternal::s_BackendReady.load(std::memory_order_acquire) && D3D9ProxyInternal::s_Backend.debugMute)
			D3D9ProxyInternal::s_Backend.debugMute();
	}

	int WINAPI Direct3D9EnableMaximizedWindowedModeShim(UINT a)
	{
		bool flatFallback = false;
		if (!D3D9ProxyInternal::PrepareCreate9Backend(flatFallback) || !D3D9ProxyInternal::s_Backend.shim)
			return 0;
		return D3D9ProxyInternal::s_Backend.shim(a);
	}
}
