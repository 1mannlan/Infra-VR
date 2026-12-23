#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <mmsystem.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>

namespace VpkWavParser
{
	constexpr size_t kMaxVpkTreeBytes  = 32u * 1024u * 1024u;
	constexpr size_t kMaxVpkEntryBytes = 16u * 1024u * 1024u;

	struct PcmWavInfo
	{
		WAVEFORMATEX         format{};
		std::vector<uint8_t> pcmBytes;
	};

	struct VpkFileRequest
	{
		const char*           ext = nullptr;
		const char*           dir = nullptr;
		const char*           name = nullptr;
		std::vector<uint8_t>* outBytes = nullptr;
		bool                  found = false;
	};

	bool IsSafeVpkComponent(const char* value, bool allowForwardSlashes);
	bool ReadFilesFromVpk(const std::filesystem::path& dirVpkPath, std::vector<VpkFileRequest>& requests);
	bool ReadFileFromVpk(const std::filesystem::path& dirVpkPath, const char* targetExt, const char* targetDir, const char* targetName, std::vector<uint8_t>& outBytes);
	bool ParsePcmWav(const std::vector<uint8_t>& wavBytes, PcmWavInfo& outInfo, float gain = 1.0f, float maxDurationSec = 0.0f, float fadeInSec = 0.0f, float fadeOutSec = 0.0f);

	class SplashAudioPlayer
	{
	public:
		SplashAudioPlayer() = default;
		~SplashAudioPlayer() { StopAndJoinAll(); }

		SplashAudioPlayer(const SplashAudioPlayer&) = delete;
		SplashAudioPlayer& operator=(const SplashAudioPlayer&) = delete;

		void PlayAsync(const std::vector<uint8_t>& wavBytes, float gain = 1.0f, float maxDurationSec = 0.0f, float fadeInSec = 0.0f, float fadeOutSec = 0.0f);
		void ResetStopFlag();
		void StopAndJoinAll();

	private:
		std::atomic<bool>        m_Stop{ false };
		std::mutex               m_Mutex;
		std::vector<std::thread> m_Threads;
	};
}
