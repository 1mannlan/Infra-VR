#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "log.h"
#include "version.h"

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <mutex>
#include <vector>

namespace VRLog
{
	namespace
	{
		constexpr size_t kMaxLogFileBytes     = 10u * 1024u * 1024u;
		constexpr size_t kMaxCriticalLogBytes = 512u * 1024u;

		std::mutex g_LogMutex;
		FILE*  g_LogFile = nullptr;
		bool   g_OpenedOnce = false;
		bool   g_ErrorLogOpenedOnce = false;
		size_t g_BytesWritten = 0;
		bool   g_LogCapReached = false;
		std::atomic<bool> g_Initialized{ false };
		std::atomic<bool> g_ShuttingDown{ false };
		std::atomic<bool> g_FileLoggingEnabled{ false };
		std::atomic<bool> g_EnvLogForced{ false };
		std::atomic<const char*> g_CurrentPhase{ "startup" };

		wchar_t g_CrashVrDir[MAX_PATH * 2]{};
		wchar_t g_CrashLogPath[MAX_PATH * 2]{};
		std::atomic<bool> g_CrashPathReady{ false };

		std::mutex g_GameRootOverrideMutex;
		std::filesystem::path g_GameRootOverride;
		bool g_HasGameRootOverride = false;

		std::filesystem::path QueryModuleDirectoryByAddress(const void* addressInModule)
		{
			HMODULE hMod = nullptr;
			if (addressInModule && !GetModuleHandleExW(
				GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(addressInModule), &hMod))
			{
				return {};
			}

			std::vector<wchar_t> buf(1024, L'\0');
			for (;;)
			{
				const DWORD copied = GetModuleFileNameW(hMod, buf.data(), static_cast<DWORD>(buf.size()));
				if (copied == 0)
					return addressInModule ? std::filesystem::path{} : std::filesystem::current_path();
				if (copied < buf.size() - 1)
				{
					buf[copied] = L'\0';
					return std::filesystem::path(buf.data()).parent_path();
				}
				if (buf.size() >= 32768)
					return addressInModule ? std::filesystem::path{} : std::filesystem::current_path();
				buf.resize(buf.size() * 2, L'\0');
			}
		}

		void CacheCrashPaths(bool forceRefresh = false)
		{
			if (!forceRefresh && g_CrashPathReady.load(std::memory_order_acquire))
				return;
			const std::filesystem::path vrDir = ResolveGameRelativePathW(L"VR");
			if (vrDir.empty())
				return;
			const std::filesystem::path crashPath = vrDir / L"infra_vr_crash.log";
			if (vrDir.native().size() + 1 < _countof(g_CrashVrDir) &&
				crashPath.native().size() + 1 < _countof(g_CrashLogPath))
			{
				std::lock_guard<std::mutex> lock(g_LogMutex);
				wcsncpy_s(g_CrashVrDir, _countof(g_CrashVrDir), vrDir.c_str(), _TRUNCATE);
				wcsncpy_s(g_CrashLogPath, _countof(g_CrashLogPath), crashPath.c_str(), _TRUNCATE);
				g_CrashPathReady.store(true, std::memory_order_release);
			}
		}

		int FormatLine(const char* tag, const char* fmt, va_list args, char* outLine, size_t outCap)
		{
			char msgBuf[2048]{};
			vsnprintf_s(msgBuf, sizeof(msgBuf), _TRUNCATE, fmt, args);
			SYSTEMTIME st{};
			GetLocalTime(&st);
			const int len = std::snprintf(outLine, outCap,
				"%04u-%02u-%02u %02u:%02u:%02u.%03u [%s] [T:%lu] %s\n",
				static_cast<unsigned>(st.wYear), static_cast<unsigned>(st.wMonth), static_cast<unsigned>(st.wDay),
				static_cast<unsigned>(st.wHour), static_cast<unsigned>(st.wMinute), static_cast<unsigned>(st.wSecond),
				static_cast<unsigned>(st.wMilliseconds), tag, static_cast<unsigned long>(GetCurrentThreadId()), msgBuf);
			if (len <= 0)
				return 0;
			return (static_cast<size_t>(len) < outCap) ? len : static_cast<int>(outCap - 1);
		}

		void OpenLogFileLocked()
		{
			if (g_LogFile || g_ShuttingDown.load(std::memory_order_acquire))
				return;
			const std::filesystem::path vrDir = ResolveGameRelativePathW(L"VR");
			if (vrDir.empty())
				return;
			std::error_code ec;
			std::filesystem::create_directories(vrDir, ec);
			_wfopen_s(&g_LogFile, (vrDir / L"infra_vr.log").c_str(), g_OpenedOnce ? L"a" : L"w");
			if (g_LogFile && !g_OpenedOnce)
			{
				static constexpr const char kBanner[] = "=== INFRA VR " INFRA_VR_VERSION_TAG " Log Initialized ===\n";
				fputs(kBanner, g_LogFile);
				fflush(g_LogFile);
				g_OpenedOnce = true;
				g_BytesWritten = sizeof(kBanner) - 1;
				g_LogCapReached = false;
			}
		}

		void WriteMainLogLineLocked(const char* lineBuf, size_t len, bool forceFlush)
		{
			if (!g_FileLoggingEnabled.load(std::memory_order_acquire) || g_ShuttingDown.load(std::memory_order_acquire))
				return;
			if (!g_LogFile)
				OpenLogFileLocked();
			if (!g_LogFile || g_LogCapReached)
				return;
			if (g_BytesWritten + len > kMaxLogFileBytes)
			{
				fputs("=== INFRA VR log size limit (10 MiB) reached; further entries suppressed ===\n", g_LogFile);
				fflush(g_LogFile);
				g_LogCapReached = true;
				return;
			}
			fputs(lineBuf, g_LogFile);
			g_BytesWritten += len;
			if (forceFlush)
				fflush(g_LogFile);
		}

		void WriteLogV(const char* tag, bool isDebug, bool flush, const char* fmt, va_list args)
		{
			if (!fmt || g_ShuttingDown.load(std::memory_order_acquire))
				return;
#ifndef _DEBUG
			if (isDebug || !g_FileLoggingEnabled.load(std::memory_order_acquire))
				return;
#else
			(void)isDebug;
#endif
			char lineBuf[2304]{};
			const int len = FormatLine(tag, fmt, args, lineBuf, sizeof(lineBuf));
			if (len <= 0)
				return;
			std::lock_guard<std::mutex> lock(g_LogMutex);
			if (g_ShuttingDown.load(std::memory_order_acquire))
				return;
			WriteMainLogLineLocked(lineBuf, static_cast<size_t>(len), flush);
#ifdef _DEBUG
			OutputDebugStringA(lineBuf);
#endif
		}
	}

	std::filesystem::path GetCurrentModuleDirectory(const void* addressInModule)
	{
		return QueryModuleDirectoryByAddress(addressInModule ? addressInModule : reinterpret_cast<const void*>(&GetCurrentModuleDirectory));
	}

	std::filesystem::path GetGameRootDirectory()
	{
		{
			std::lock_guard<std::mutex> lock(g_GameRootOverrideMutex);
			if (g_HasGameRootOverride)
				return g_GameRootOverride;
		}
		static const std::filesystem::path s_GameRoot = []() -> std::filesystem::path {
			const std::filesystem::path exeDir = QueryModuleDirectoryByAddress(nullptr);
			std::error_code ec;
			if (!std::filesystem::exists(exeDir / L"VR", ec) &&
				_wcsicmp(exeDir.filename().wstring().c_str(), L"bin") == 0 &&
				std::filesystem::exists(exeDir.parent_path() / L"VR", ec))
			{
				return exeDir.parent_path();
			}
			return exeDir;
		}();
		return s_GameRoot;
	}

	void SetGameRootOverrideForTests(const std::filesystem::path& rootOverride)
	{
		{
			std::lock_guard<std::mutex> lock(g_GameRootOverrideMutex);
			g_GameRootOverride = rootOverride;
			g_HasGameRootOverride = !rootOverride.empty();
		}
		CacheCrashPaths(true);
	}

	void ClearGameRootOverrideForTests()
	{
		{
			std::lock_guard<std::mutex> lock(g_GameRootOverrideMutex);
			g_GameRootOverride.clear();
			g_HasGameRootOverride = false;
		}
		CacheCrashPaths(true);
	}

	std::filesystem::path ResolveGameRelativePathW(const std::wstring& relPath)
	{
		if (relPath.empty())
			return {};
		std::filesystem::path p(relPath);
		if (p.is_absolute() || p.has_root_name() || p.has_root_directory())
			return {};
		for (const auto& part : p)
			if (part == L"..")
				return {};
		return GetGameRootDirectory() / p;
	}

	void Init()
	{
		CacheCrashPaths();
		wchar_t envBuf[16]{};
		const bool envForced = (GetEnvironmentVariableW(L"INFRA_VR_LOG", envBuf, _countof(envBuf)) == 1 && envBuf[0] == L'1');

		std::lock_guard<std::mutex> lock(g_LogMutex);
		g_ShuttingDown.store(false, std::memory_order_release);
		g_EnvLogForced.store(envForced, std::memory_order_release);
		if (envForced)
			g_FileLoggingEnabled.store(true, std::memory_order_release);
		g_Initialized.store(true, std::memory_order_release);
		if (g_FileLoggingEnabled.load(std::memory_order_acquire) && !g_LogFile)
			OpenLogFileLocked();
	}

	void SetFileLoggingEnabled(bool enabled)
	{
		std::lock_guard<std::mutex> lock(g_LogMutex);
		if (g_ShuttingDown.load(std::memory_order_acquire))
			return;
		const bool effective = enabled || g_EnvLogForced.load(std::memory_order_acquire);
		g_FileLoggingEnabled.store(effective, std::memory_order_release);
		if (effective)
		{
			if (!g_LogFile)
				OpenLogFileLocked();
		}
		else if (g_LogFile)
		{
			fflush(g_LogFile);
			fclose(g_LogFile);
			g_LogFile = nullptr;
		}
	}

	bool IsFileLoggingEnabled() { return g_FileLoggingEnabled.load(std::memory_order_acquire); }

	void LogCriticalError(const char* fmt, ...)
	{
		if (!fmt)
			return;
		CacheCrashPaths();

		char lineBuf[2304]{};
		va_list args;
		va_start(args, fmt);
		const int len = FormatLine("ERR ", fmt, args, lineBuf, sizeof(lineBuf));
		va_end(args);
		if (len <= 0)
			return;

		std::lock_guard<std::mutex> lock(g_LogMutex);
		WriteMainLogLineLocked(lineBuf, static_cast<size_t>(len), true);

		const std::filesystem::path vrDir = ResolveGameRelativePathW(L"VR");
		if (!vrDir.empty())
		{
			std::error_code ec;
			std::filesystem::create_directories(vrDir, ec);
			const std::filesystem::path errPath = vrDir / L"infra_vr_error.log";
			const bool tooLarge = g_ErrorLogOpenedOnce &&
				std::filesystem::exists(errPath, ec) && !ec &&
				(std::filesystem::file_size(errPath, ec) > kMaxCriticalLogBytes) && !ec;
			if (!tooLarge)
			{
				FILE* fErr = nullptr;
				_wfopen_s(&fErr, errPath.c_str(), g_ErrorLogOpenedOnce ? L"a" : L"w");
				if (fErr)
				{
					if (!g_ErrorLogOpenedOnce)
					{
						fputs("=== INFRA VR " INFRA_VR_VERSION_TAG " Startup / Critical Error Log ===\n", fErr);
						g_ErrorLogOpenedOnce = true;
					}
					fputs(lineBuf, fErr);
					fclose(fErr);
				}
			}
		}
#ifdef _DEBUG
		OutputDebugStringA(lineBuf);
#endif
	}

	void WriteCrashMessage(const char* fmt, ...)
	{
		if (!fmt || !g_CrashPathReady.load(std::memory_order_acquire) || !g_CrashLogPath[0])
			return;

		char lineBuf[2304]{};
		va_list args;
		va_start(args, fmt);
		const int len = FormatLine("CRASH", fmt, args, lineBuf, sizeof(lineBuf));
		va_end(args);
		if (len <= 0)
			return;

		if (g_CrashVrDir[0])
			CreateDirectoryW(g_CrashVrDir, nullptr);
		HANDLE hFile = CreateFileW(g_CrashLogPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
			nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hFile != INVALID_HANDLE_VALUE)
		{
			DWORD written = 0;
			WriteFile(hFile, lineBuf, static_cast<DWORD>(len), &written, nullptr);
			CloseHandle(hFile);
		}
	}

	void Shutdown()
	{
		std::lock_guard<std::mutex> lock(g_LogMutex);
		g_ShuttingDown.store(true, std::memory_order_release);
		g_FileLoggingEnabled.store(false, std::memory_order_release);
		if (g_LogFile)
		{
			fputs("=== INFRA VR Log Shutdown ===\n", g_LogFile);
			fflush(g_LogFile);
			fclose(g_LogFile);
			g_LogFile = nullptr;
		}
		g_Initialized.store(false, std::memory_order_release);
	}

	bool IsInitialized() { return g_Initialized.load(std::memory_order_acquire); }

	void Info(const char* fmt, ...)  { va_list a; va_start(a, fmt); WriteLogV("INFO", false, false, fmt, a); va_end(a); }
	void Warn(const char* fmt, ...)  { va_list a; va_start(a, fmt); WriteLogV("WARN", false, true,  fmt, a); va_end(a); }
	void Error(const char* fmt, ...) { va_list a; va_start(a, fmt); WriteLogV("ERR ", false, true,  fmt, a); va_end(a); }
	void Debug(const char* fmt, ...) { va_list a; va_start(a, fmt); WriteLogV("DBG ", true,  false, fmt, a); va_end(a); }

	void Flush()
	{
		std::lock_guard<std::mutex> lock(g_LogMutex);
		if (g_LogFile)
			fflush(g_LogFile);
	}

	void SetCurrentPhase(const char* phase) { g_CurrentPhase.store(phase ? phase : "unknown", std::memory_order_release); }
	const char* GetCurrentPhase()           { return g_CurrentPhase.load(std::memory_order_acquire); }
}

namespace VRPerf
{
	namespace
	{
		struct Bucket
		{
			std::atomic<uint64_t> sumUs{ 0ULL };
			std::atomic<uint64_t> maxUs{ 0ULL };
			std::atomic<uint32_t> calls{ 0u };
		};

		Bucket g_Buckets[Count]{};
		std::atomic<unsigned long long> g_LastLogMs{ 0ULL };
	}

	uint64_t NowUs() noexcept
	{
		static const double s_UsPerTick = []() noexcept {
			LARGE_INTEGER freq{};
			QueryPerformanceFrequency(&freq);
			return (freq.QuadPart > 0) ? (1000000.0 / static_cast<double>(freq.QuadPart)) : 0.0;
		}();
		LARGE_INTEGER qpc{};
		QueryPerformanceCounter(&qpc);
		return static_cast<uint64_t>(static_cast<double>(qpc.QuadPart) * s_UsPerTick);
	}

	void RecordUs(Section s, uint64_t dtUs) noexcept
	{
		const size_t idx = static_cast<size_t>(s);
		if (idx >= static_cast<size_t>(Count))
			return;
		Bucket& b = g_Buckets[idx];
		b.sumUs.fetch_add(dtUs, std::memory_order_relaxed);
		b.calls.fetch_add(1u, std::memory_order_relaxed);
		uint64_t prev = b.maxUs.load(std::memory_order_relaxed);
		while (dtUs > prev && !b.maxUs.compare_exchange_weak(prev, dtUs, std::memory_order_relaxed)) {}
	}

	void MaybeLogSummary(unsigned long long nowMs) noexcept
	{
		if (!VRLog::IsFileLoggingEnabled())
			return;
		unsigned long long prev = g_LastLogMs.load(std::memory_order_relaxed);
		if (prev == 0ULL)
		{
			g_LastLogMs.compare_exchange_strong(prev, nowMs, std::memory_order_acq_rel);
			return;
		}
		if (nowMs < prev || (nowMs - prev) < 5000ULL)
			return;
		if (!g_LastLogMs.compare_exchange_strong(prev, nowMs, std::memory_order_acq_rel))
			return;

		double avgMs[Count]{};
		double maxMs[Count]{};
		uint32_t calls[Count]{};
		for (size_t i = 0; i < static_cast<size_t>(Count); ++i)
		{
			const uint64_t sum = g_Buckets[i].sumUs.exchange(0ULL, std::memory_order_relaxed);
			const uint64_t mx  = g_Buckets[i].maxUs.exchange(0ULL, std::memory_order_relaxed);
			const uint32_t cnt = g_Buckets[i].calls.exchange(0u, std::memory_order_relaxed);
			calls[i] = cnt;
			avgMs[i] = (cnt > 0u) ? (static_cast<double>(sum) / (static_cast<double>(cnt) * 1000.0)) : 0.0;
			maxMs[i] = static_cast<double>(mx) / 1000.0;
		}

		VRLog::Info(
			"CPU 5s avg/max (ms): Main=%.2f/%.2f HandPhys=%.2f/%.2f UseSel=%.2f/%.2f Eye1=%.2f/%.2f Eye2=%.2f/%.2f Shad=%.2f/%.2f Water=%.2f/%.2f OpenHand=%.2f/%.2f SubmitWait=%.2f/%.2f (frames=%u)",
			avgMs[MainThreadUpdate], maxMs[MainThreadUpdate],
			avgMs[HandPhysics],      maxMs[HandPhysics],
			avgMs[UseSelection],     maxMs[UseSelection],
			avgMs[Eye1RenderView],   maxMs[Eye1RenderView],
			avgMs[Eye2RenderView],   maxMs[Eye2RenderView],
			avgMs[ShadowDepth],      maxMs[ShadowDepth],
			avgMs[WaterPasses],      maxMs[WaterPasses],
			avgMs[OpenHand],         maxMs[OpenHand],
			avgMs[SubmitAndWait],    maxMs[SubmitAndWait],
			calls[Eye1RenderView]);
	}
}
