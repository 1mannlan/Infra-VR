#pragma once

namespace InfraVRStartup
{
	bool IsShutdownRequested() noexcept;
	void EnsureLoggingAndCrashInitialized();
	void EnsureVRStartupEnvironmentPrepared();
	void PerformCleanShutdown();
}
