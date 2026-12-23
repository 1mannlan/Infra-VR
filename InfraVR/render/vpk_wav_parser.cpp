#include "vpk_wav_parser.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <string>

#pragma comment(lib, "winmm.lib")

namespace VpkWavParser
{
	bool IsSafeVpkComponent(const char* value, bool allowForwardSlashes)
	{
		if (!value || !value[0])
			return false;
		const size_t len = std::strlen(value);
		if (len > 512 || value[0] == '/' || value[0] == '\\')
			return false;
		for (size_t i = 0; i < len; ++i)
		{
			const unsigned char c = static_cast<unsigned char>(value[i]);
			if (c < 0x20 || c == ':' || c == '\\' || (!allowForwardSlashes && c == '/'))
				return false;
			if (c == '.' && i + 1 < len && value[i + 1] == '.')
				return false;
		}
		return true;
	}

	bool ReadFilesFromVpk(const std::filesystem::path& dirVpkPath, std::vector<VpkFileRequest>& requests)
	{
		for (auto& req : requests)
		{
			req.found = false;
			if (req.outBytes)
				req.outBytes->clear();
			if (!req.outBytes || !IsSafeVpkComponent(req.ext, false) ||
				!IsSafeVpkComponent(req.dir, true) || !IsSafeVpkComponent(req.name, false))
				return false;
		}
		if (requests.empty())
			return true;

		std::ifstream f(dirVpkPath, std::ios::binary);
		uint32_t sig = 0, ver = 0, treeSize = 0;
		f.read(reinterpret_cast<char*>(&sig), 4);
		f.read(reinterpret_cast<char*>(&ver), 4);
		f.read(reinterpret_cast<char*>(&treeSize), 4);
		if (!f || sig != 0x55AA1234u || (ver != 1u && ver != 2u) || treeSize == 0 || treeSize > kMaxVpkTreeBytes)
			return false;

		const uint64_t headerSize = (ver == 2u) ? 28ull : 12ull;
		if (ver == 2u && !f.seekg(16, std::ios::cur))
			return false;

		std::vector<uint8_t> tree(treeSize);
		f.read(reinterpret_cast<char*>(tree.data()), static_cast<std::streamsize>(treeSize));
		if (!f || static_cast<uint32_t>(f.gcount()) != treeSize)
			return false;

		size_t pos = 0;
		auto readStr = [&](std::string& s) -> bool {
			s.clear();
			while (pos < tree.size())
			{
				const char c = static_cast<char>(tree[pos++]);
				if (c == '\0') return true;
				if (s.size() >= 1024) return false;
				s.push_back(c);
			}
			return false;
		};

		size_t foundCount = 0;
		std::string ext, dir, name;
		while (readStr(ext) && !ext.empty())
		{
			while (readStr(dir) && !dir.empty())
			{
				while (readStr(name) && !name.empty())
				{
					if (pos + 18 > tree.size())
						return foundCount > 0;

					uint16_t preloadBytes = 0, archiveIndex = 0, term = 0;
					uint32_t entryOffset = 0, entryLength = 0;
					std::memcpy(&preloadBytes, &tree[pos + 4], 2);
					std::memcpy(&archiveIndex, &tree[pos + 6], 2);
					std::memcpy(&entryOffset,  &tree[pos + 8], 4);
					std::memcpy(&entryLength,  &tree[pos + 12], 4);
					std::memcpy(&term,         &tree[pos + 16], 2);
					pos += 18;
					if (term != 0xFFFFu || pos + preloadBytes > tree.size())
						return foundCount > 0;

					const size_t preloadPos = pos;
					pos += preloadBytes;

					for (auto& req : requests)
					{
						if (req.found || _stricmp(ext.c_str(), req.ext) != 0 ||
							_stricmp(dir.c_str(), req.dir) != 0 || _stricmp(name.c_str(), req.name) != 0)
							continue;

						const uint64_t total64 = static_cast<uint64_t>(preloadBytes) + static_cast<uint64_t>(entryLength);
						if (total64 == 0 || total64 > kMaxVpkEntryBytes)
							break;

						auto& out = *req.outBytes;
						out.resize(static_cast<size_t>(total64));
						if (preloadBytes > 0)
							std::memcpy(out.data(), &tree[preloadPos], preloadBytes);

						bool ok = true;
						if (entryLength > 0)
						{
							if (archiveIndex == 0x7FFFu)
							{
								f.clear();
								f.seekg(static_cast<std::streamoff>(headerSize + treeSize + entryOffset), std::ios::beg);
								f.read(reinterpret_cast<char*>(out.data() + preloadBytes), static_cast<std::streamsize>(entryLength));
								ok = f && (static_cast<uint32_t>(f.gcount()) == entryLength);
							}
							else
							{
								const std::wstring dirName = dirVpkPath.filename().wstring();
								if (dirName.size() <= 8u || _wcsicmp(dirName.c_str() + dirName.size() - 8u, L"_dir.vpk") != 0)
								{
									ok = false;
								}
								else
								{
									wchar_t suf[24]{};
									swprintf_s(suf, L"_%03u.vpk", static_cast<unsigned>(archiveIndex));
									std::ifstream cf(dirVpkPath.parent_path() / (dirName.substr(0, dirName.size() - 8u) + suf), std::ios::binary);
									cf.seekg(static_cast<std::streamoff>(entryOffset), std::ios::beg);
									cf.read(reinterpret_cast<char*>(out.data() + preloadBytes), static_cast<std::streamsize>(entryLength));
									ok = cf && (static_cast<uint32_t>(cf.gcount()) == entryLength);
								}
							}
						}

						if (ok) { req.found = true; ++foundCount; }
						else    { out.clear(); }
						break;
					}
					if (foundCount == requests.size())
						return true;
				}
			}
		}
		return foundCount > 0;
	}

	bool ReadFileFromVpk(const std::filesystem::path& dirVpkPath, const char* targetExt, const char* targetDir, const char* targetName, std::vector<uint8_t>& outBytes)
	{
		std::vector<VpkFileRequest> reqs = { { targetExt, targetDir, targetName, &outBytes, false } };
		return ReadFilesFromVpk(dirVpkPath, reqs) && reqs[0].found;
	}

	bool ParsePcmWav(const std::vector<uint8_t>& wavBytes, PcmWavInfo& outInfo, float gain, float maxDurationSec, float fadeInSec, float fadeOutSec)
	{
		outInfo = {};
		if (wavBytes.size() < 44 || wavBytes.size() > kMaxVpkEntryBytes ||
			std::memcmp(wavBytes.data(), "RIFF", 4) != 0 || std::memcmp(wavBytes.data() + 8, "WAVE", 4) != 0)
			return false;

		WAVEFORMATEX wfx{};
		bool hasFmt = false;
		const uint8_t* pcmData = nullptr;
		uint32_t pcmSize = 0;

		for (size_t pos = 12; pos + 8 <= wavBytes.size();)
		{
			uint32_t chunkSize = 0;
			std::memcpy(&chunkSize, wavBytes.data() + pos + 4, 4);
			if (chunkSize > wavBytes.size() - (pos + 8))
				break;

			if (std::memcmp(wavBytes.data() + pos, "fmt ", 4) == 0 && chunkSize >= 16)
			{
				std::memcpy(&wfx, wavBytes.data() + pos + 8, std::min<size_t>(chunkSize, sizeof(WAVEFORMATEX)));
				wfx.cbSize = 0;
				hasFmt = (wfx.wFormatTag == WAVE_FORMAT_PCM) &&
				         (wfx.nChannels >= 1 && wfx.nChannels <= 8) &&
				         (wfx.nSamplesPerSec > 0 && wfx.nSamplesPerSec <= 192000u) &&
				         (wfx.wBitsPerSample == 8 || wfx.wBitsPerSample == 16) &&
				         (wfx.nBlockAlign > 0 && wfx.nBlockAlign == (wfx.nChannels * wfx.wBitsPerSample) / 8u) &&
				         (wfx.nAvgBytesPerSec == wfx.nSamplesPerSec * static_cast<uint32_t>(wfx.nBlockAlign));
			}
			else if (std::memcmp(wavBytes.data() + pos, "data", 4) == 0)
			{
				pcmData = wavBytes.data() + pos + 8;
				pcmSize = chunkSize;
			}

			const size_t step = 8u + static_cast<size_t>(chunkSize) + static_cast<size_t>(chunkSize & 1u);
			if (step > wavBytes.size() - pos)
				break;
			pos += step;
		}
		if (!hasFmt || !pcmData || pcmSize == 0)
			return false;

		uint32_t useBytes = pcmSize - (pcmSize % wfx.nBlockAlign);
		if (std::isfinite(maxDurationSec) && maxDurationSec > 0.0f)
		{
			const double maxFrames = std::min<double>(maxDurationSec, 3600.0) * static_cast<double>(wfx.nSamplesPerSec);
			const uint64_t cap = static_cast<uint64_t>(maxFrames) * wfx.nBlockAlign;
			if (cap < useBytes)
				useBytes = static_cast<uint32_t>(cap);
		}
		if (useBytes == 0)
			return false;

		outInfo.format = wfx;
		outInfo.pcmBytes.assign(pcmData, pcmData + useBytes);

		const float safeGain = std::isfinite(gain) ? std::clamp(gain, 0.0f, 8.0f) : 1.0f;
		const float safeIn   = std::isfinite(fadeInSec) ? std::clamp(fadeInSec, 0.0f, 3600.0f) : 0.0f;
		const float safeOut  = std::isfinite(fadeOutSec) ? std::clamp(fadeOutSec, 0.0f, 3600.0f) : 0.0f;
		if (safeGain == 1.0f && safeIn == 0.0f && safeOut == 0.0f)
			return true;

		const size_t ch = wfx.nChannels;
		const size_t frames = outInfo.pcmBytes.size() / wfx.nBlockAlign;
		const size_t inFrames  = static_cast<size_t>(std::min<double>(safeIn  * static_cast<double>(wfx.nSamplesPerSec), static_cast<double>(frames)));
		const size_t outFrames = static_cast<size_t>(std::min<double>(safeOut * static_cast<double>(wfx.nSamplesPerSec), static_cast<double>(frames)));

		for (size_t fi = 0; fi < frames; ++fi)
		{
			float env = safeGain;
			if (inFrames > 0 && fi < inFrames)
				env *= static_cast<float>(fi) / static_cast<float>(inFrames);
			if (outFrames > 0 && (frames - fi) < outFrames)
				env *= static_cast<float>(frames - fi) / static_cast<float>(outFrames);

			if (wfx.wBitsPerSample == 16)
			{
				for (size_t c = 0; c < ch; ++c)
				{
					const size_t off = (fi * ch + c) * 2u;
					int16_t s = 0;
					std::memcpy(&s, outInfo.pcmBytes.data() + off, 2u);
					const int16_t out = static_cast<int16_t>(std::clamp(static_cast<float>(s) * env, -32768.0f, 32767.0f));
					std::memcpy(outInfo.pcmBytes.data() + off, &out, 2u);
				}
			}
			else
			{
				for (size_t c = 0; c < ch; ++c)
				{
					const size_t idx = fi * ch + c;
					const float v = (static_cast<float>(outInfo.pcmBytes[idx]) - 128.0f) * env + 128.0f;
					outInfo.pcmBytes[idx] = static_cast<uint8_t>(std::clamp(std::lround(v), 0L, 255L));
				}
			}
		}
		return true;
	}

	void SplashAudioPlayer::ResetStopFlag()
	{
		StopAndJoinAll();
		m_Stop.store(false, std::memory_order_release);
	}

	void SplashAudioPlayer::PlayAsync(const std::vector<uint8_t>& wavBytes, float gain, float maxDurationSec, float fadeInSec, float fadeOutSec)
	{
		if (wavBytes.empty() || m_Stop.load(std::memory_order_acquire))
			return;

		std::lock_guard<std::mutex> lock(m_Mutex);
		if (m_Stop.load(std::memory_order_acquire))
			return;

		m_Threads.emplace_back([this, raw = wavBytes, gain, maxDurationSec, fadeInSec, fadeOutSec]() mutable {
			PcmWavInfo info;
			if (!ParsePcmWav(raw, info, gain, maxDurationSec, fadeInSec, fadeOutSec) || m_Stop.load(std::memory_order_acquire))
				return;

			HWAVEOUT hOut = nullptr;
			if (waveOutOpen(&hOut, WAVE_MAPPER, &info.format, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR || !hOut)
				return;

			WAVEHDR hdr{};
			hdr.lpData = reinterpret_cast<LPSTR>(info.pcmBytes.data());
			hdr.dwBufferLength = static_cast<DWORD>(info.pcmBytes.size());
			if (waveOutPrepareHeader(hOut, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR)
			{
				if (waveOutWrite(hOut, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR)
				{
					while ((hdr.dwFlags & WHDR_DONE) == 0 && !m_Stop.load(std::memory_order_acquire))
						std::this_thread::sleep_for(std::chrono::milliseconds(20));
					if ((hdr.dwFlags & WHDR_DONE) == 0)
						waveOutReset(hOut);
				}
				waveOutUnprepareHeader(hOut, &hdr, sizeof(hdr));
			}
			waveOutClose(hOut);
		});
	}

	void SplashAudioPlayer::StopAndJoinAll()
	{
		m_Stop.store(true, std::memory_order_release);
		std::vector<std::thread> toJoin;
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			toJoin.swap(m_Threads);
		}
		for (auto& t : toJoin)
			if (t.joinable())
				t.join();
	}
}
