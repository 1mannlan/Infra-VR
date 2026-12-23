#pragma once

#include <sal.h>

#include <filesystem>
#include <string>

namespace VRLog
{
	void Init();
	void Shutdown();
	bool IsInitialized();
	void SetFileLoggingEnabled(bool enabled);
	bool IsFileLoggingEnabled();

	void Info(_Printf_format_string_ const char* fmt, ...);
	void Warn(_Printf_format_string_ const char* fmt, ...);
	void Error(_Printf_format_string_ const char* fmt, ...);
	void Debug(_Printf_format_string_ const char* fmt, ...);

	// Always writes fatal/startup diagnostics to VR\infra_vr_error.log even when EnableDebugLog=false.
	void LogCriticalError(_Printf_format_string_ const char* fmt, ...);

	// Strictly lock-free and allocation-free crash logger safe for SEH exception filters.
	void WriteCrashMessage(_Printf_format_string_ const char* fmt, ...);

	void Flush();

	// Tracks current execution phase for unhandled exception reporting.
	void SetCurrentPhase(const char* phase);
	const char* GetCurrentPhase();

	// Dynamic-buffer Win32 module directory & game-root helpers (safe > MAX_PATH / Unicode).
	std::filesystem::path GetCurrentModuleDirectory(const void* addressInModule = nullptr);
	std::filesystem::path GetGameRootDirectory();
	void SetGameRootOverrideForTests(const std::filesystem::path& rootOverride);
	void ClearGameRootOverrideForTests();
	std::filesystem::path ResolveGameRelativePathW(const std::wstring& relPath);
}

// Opt-in CPU section timing breakdown (zero overhead when EnableDebugLog=false).
namespace VRPerf
{
	enum Section : size_t
	{
		MainThreadUpdate = 0,
		HandPhysics,
		UseSelection,
		Eye1RenderView,
		Eye2RenderView,
		ShadowDepth,
		WaterPasses,
		OpenHand,
		SubmitAndWait,
		Count
	};

	uint64_t NowUs() noexcept;
	void RecordUs(Section s, uint64_t dtUs) noexcept;
	void MaybeLogSummary(unsigned long long nowMs) noexcept;

	struct ScopedTimer
	{
		Section sec;
		uint64_t startUs;
		explicit ScopedTimer(Section s) noexcept
			: sec(s)
			, startUs(VRLog::IsFileLoggingEnabled() ? NowUs() : 0ULL)
		{
		}
		~ScopedTimer() noexcept
		{
			if (startUs != 0ULL)
				RecordUs(sec, NowUs() - startUs);
		}
		ScopedTimer(const ScopedTimer&) = delete;
		ScopedTimer& operator=(const ScopedTimer&) = delete;
	};
}
