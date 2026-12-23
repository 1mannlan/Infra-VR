#include "audio_internal.h"

#include "../core/log.h"
#include "../core/vr_math.h"

#include <intrin.h>

#include <cmath>
#include <cstring>
#include <filesystem>

namespace VRAudioInternal
{
	namespace
	{
		IPLSIMDLevel DetectBestSimdLevel() noexcept
		{
			int regs[4]{};
			__cpuid(regs, 0);
			const int maxLeaf = regs[0];
			if (maxLeaf < 1)
				return IPL_SIMDLEVEL_SSE2;

			__cpuid(regs, 1);
			const bool hasSse42 = (regs[2] & (1 << 20)) != 0;
			const bool hasOsxsave = (regs[2] & (1 << 27)) != 0;
			const bool hasAvxCpu = (regs[2] & (1 << 28)) != 0;

			bool avxOsEnabled = false;
			if (hasOsxsave && hasAvxCpu)
			{
				const unsigned long long xcr0 = _xgetbv(0);
				avxOsEnabled = ((xcr0 & 0x6ULL) == 0x6ULL);
			}

			if (avxOsEnabled && maxLeaf >= 7)
			{
				int ext[4]{};
				__cpuidex(ext, 7, 0);
				if ((ext[1] & (1 << 5)) != 0)
					return IPL_SIMDLEVEL_AVX2;
				return IPL_SIMDLEVEL_AVX;
			}
			if (avxOsEnabled)
				return IPL_SIMDLEVEL_AVX;
			if (hasSse42)
				return IPL_SIMDLEVEL_SSE4;
			return IPL_SIMDLEVEL_SSE2;
		}

		const char* SimdLevelName(IPLSIMDLevel lvl) noexcept
		{
			switch (lvl)
			{
			case IPL_SIMDLEVEL_AVX512: return "AVX512";
			case IPL_SIMDLEVEL_AVX2:   return "AVX2";
			case IPL_SIMDLEVEL_AVX:    return "AVX";
			case IPL_SIMDLEVEL_SSE4:   return "SSE4";
			case IPL_SIMDLEVEL_SSE2:   return "SSE2";
			default:                   return "Unknown";
			}
		}
	}

	void ResetChannelFifo(ChannelAudioState& st, int32_t newGuid, uint32_t epoch)
	{
		st.lastGuid = newGuid;
		st.lastEpoch = epoch;
		st.lpfState = 0.0f;
		st.cachedLpfOccFrac = -1.0f;
		st.cachedLpfAlpha = 0.0f;
		st.inCount = 0;
		st.outRead = 0u;
		for (int i = 0; i < kFrameSize; ++i)
		{
			st.outL[i] = 0.0f;
			st.outR[i] = 0.0f;
		}
		st.outWrite = static_cast<uint32_t>(kFrameSize);
		if (st.effect && g_Phonon.binauralReset)
			g_Phonon.binauralReset(st.effect);
	}

	void ReleasePhononResourcesUnlocked()
	{
		g_PhononReady.store(false, std::memory_order_release);
		for (ChannelAudioState& st : g_ChannelsState)
		{
			if (st.effect && g_Phonon.binauralRelease)
				g_Phonon.binauralRelease(&st.effect);
			st.effect = nullptr;
			st.wasAudible = false;
			st.lastGuid = 0;
			st.lastEpoch = 0u;
			st.inCount = 0;
			st.outRead = 0u;
			st.outWrite = 0u;
			st.isSpatialized.store(false, std::memory_order_relaxed);
			st.spatialGuid.store(0, std::memory_order_relaxed);
			st.occlusionGain.store(1.0f, std::memory_order_relaxed);
			st.cachedOcclusionTarget = 1.0f;
			st.cachedTargetGuid = 0;
		}

		if (g_IplHrtf && g_Phonon.hrtfRelease)
		{
			g_Phonon.hrtfRelease(&g_IplHrtf);
			g_IplHrtf = nullptr;
		}
		if (g_IplContext && g_Phonon.contextRelease)
		{
			g_Phonon.contextRelease(&g_IplContext);
			g_IplContext = nullptr;
		}
		if (g_Phonon.dll)
		{
			FreeLibrary(g_Phonon.dll);
			g_Phonon = PhononAPI{};
		}
	}

	bool LoadPhononLibrary()
	{
		if (g_PhononReady.load(std::memory_order_acquire) && g_Phonon.IsLoaded() && g_IplHrtf && g_IplContext)
			return true;

		// Strict explicit DLL loading without CWD/PATH hijack fallback.
		const std::filesystem::path binPath = VRLog::ResolveGameRelativePathW(L"bin\\phonon.dll");
		const std::filesystem::path rootPath = VRLog::ResolveGameRelativePathW(L"phonon.dll");
		constexpr DWORD kLoadFlags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;

		HMODULE hDll = nullptr;
		DWORD lastLoadErr = ERROR_SUCCESS;
		std::error_code ec;
		if (!binPath.empty() && binPath.is_absolute() && std::filesystem::is_regular_file(binPath, ec))
		{
			hDll = LoadLibraryExW(binPath.c_str(), nullptr, kLoadFlags);
			if (!hDll)
				lastLoadErr = GetLastError();
		}
		if (!hDll && !rootPath.empty() && rootPath.is_absolute() && std::filesystem::is_regular_file(rootPath, ec))
		{
			hDll = LoadLibraryExW(rootPath.c_str(), nullptr, kLoadFlags);
			if (!hDll)
				lastLoadErr = GetLastError();
		}

		if (!hDll)
		{
			if (lastLoadErr == ERROR_SUCCESS)
				lastLoadErr = ERROR_MOD_NOT_FOUND;
			VRLog::Error("[VRAudio] Failed to load phonon.dll safely (Win32 err=%lu). Expected at: %s",
				lastLoadErr, binPath.u8string().c_str());
			return false;
		}

		auto resolveProc = [hDll](const char* decorated, const char* undecorated) -> FARPROC {
			FARPROC proc = GetProcAddress(hDll, decorated);
			return proc ? proc : GetProcAddress(hDll, undecorated);
		};

		g_Phonon.dll = hDll;
		g_Phonon.contextCreate   = reinterpret_cast<tIplContextCreate>(resolveProc("_iplContextCreate@8", "iplContextCreate"));
		g_Phonon.contextRelease  = reinterpret_cast<tIplContextRelease>(resolveProc("_iplContextRelease@4", "iplContextRelease"));
		g_Phonon.hrtfCreate      = reinterpret_cast<tIplHRTFCreate>(resolveProc("_iplHRTFCreate@16", "iplHRTFCreate"));
		g_Phonon.hrtfRelease     = reinterpret_cast<tIplHRTFRelease>(resolveProc("_iplHRTFRelease@4", "iplHRTFRelease"));
		g_Phonon.binauralCreate  = reinterpret_cast<tIplBinauralEffectCreate>(resolveProc("_iplBinauralEffectCreate@16", "iplBinauralEffectCreate"));
		g_Phonon.binauralRelease = reinterpret_cast<tIplBinauralEffectRelease>(resolveProc("_iplBinauralEffectRelease@4", "iplBinauralEffectRelease"));
		g_Phonon.binauralReset   = reinterpret_cast<tIplBinauralEffectReset>(resolveProc("_iplBinauralEffectReset@4", "iplBinauralEffectReset"));
		g_Phonon.binauralApply   = reinterpret_cast<tIplBinauralEffectApply>(resolveProc("_iplBinauralEffectApply@16", "iplBinauralEffectApply"));

		if (!g_Phonon.IsLoaded())
		{
			VRLog::Error("[VRAudio] phonon.dll loaded but missing required Steam Audio exports");
			ReleasePhononResourcesUnlocked();
			return false;
		}

		// Detect CPU SIMD level and fall back to SSE2 if initialization fails.
		IPLContextSettings ctxSettings{};
		ctxSettings.version = STEAMAUDIO_VERSION;
		ctxSettings.simdLevel = DetectBestSimdLevel();
		IPLerror err = g_Phonon.contextCreate(&ctxSettings, &g_IplContext);
		if ((err != IPL_STATUS_SUCCESS || !g_IplContext) && ctxSettings.simdLevel != IPL_SIMDLEVEL_SSE2)
		{
			VRLog::Warn("[VRAudio] iplContextCreate failed at SIMD=%s (err=%d); retrying SSE2 fallback",
				SimdLevelName(ctxSettings.simdLevel), static_cast<int>(err));
			g_IplContext = nullptr;
			ctxSettings.simdLevel = IPL_SIMDLEVEL_SSE2;
			err = g_Phonon.contextCreate(&ctxSettings, &g_IplContext);
		}
		if (err != IPL_STATUS_SUCCESS || !g_IplContext)
		{
			VRLog::Error("[VRAudio] iplContextCreate failed: err=%d", static_cast<int>(err));
			ReleasePhononResourcesUnlocked();
			return false;
		}

		IPLHRTFSettings hrtfSettings{};
		hrtfSettings.type = IPL_HRTFTYPE_DEFAULT;
		hrtfSettings.volume = 1.0f;
		hrtfSettings.normType = IPL_HRTFNORMTYPE_NONE;
		err = g_Phonon.hrtfCreate(g_IplContext, &g_IplAudioSettings, &hrtfSettings, &g_IplHrtf);
		if (err != IPL_STATUS_SUCCESS || !g_IplHrtf)
		{
			VRLog::Error("[VRAudio] iplHRTFCreate failed: err=%d", static_cast<int>(err));
			ReleasePhononResourcesUnlocked();
			return false;
		}

		// Pre-allocate all kMaxChannels binaural effects during Init() so audio mix never allocates.
		IPLBinauralEffectSettings effSettings{};
		effSettings.hrtf = g_IplHrtf;
		for (int i = 0; i < kMaxChannels; ++i)
		{
			ChannelAudioState& st = g_ChannelsState[i];
			st.effect = nullptr;
			if (g_Phonon.binauralCreate(g_IplContext, &g_IplAudioSettings, &effSettings, &st.effect) != IPL_STATUS_SUCCESS || !st.effect)
			{
				VRLog::Error("[VRAudio] Pre-allocation of IPLBinauralEffect failed on slot %d", i);
				ReleasePhononResourcesUnlocked();
				return false;
			}
			ResetChannelFifo(st, 0, g_AudioModeEpoch.load(std::memory_order_relaxed));
		}

		g_PhononReady.store(true, std::memory_order_release);
		VRLog::Info("[VRAudio] Steam Audio v%u.%u.%u ready (SIMD=%s, rate=%d, frameSize=%d, %d effects pre-allocated)",
			STEAMAUDIO_VERSION_MAJOR, STEAMAUDIO_VERSION_MINOR, STEAMAUDIO_VERSION_PATCH,
			SimdLevelName(ctxSettings.simdLevel), kSampleRate, kFrameSize, kMaxChannels);
		return true;
	}

	bool ProcessChannelBinaural(
		ChannelAudioState& st,
		int32_t            guid,
		const float*       monoIn,
		int                sampleCount,
		const IPLVector3&  dirLocal,
		float              spatialBlend,
		float*             outLeft,
		float*             outRight)
	{
		if (!g_PhononReady.load(std::memory_order_acquire) ||
		    !st.effect || !g_IplContext || !g_IplHrtf || !g_Phonon.binauralApply ||
		    !monoIn || !outLeft || !outRight ||
		    sampleCount <= 0 || sampleCount > kMaxMixTotalSamples)
		{
			return false;
		}

		IPLVector3 safeDir = dirLocal;
		if (!std::isfinite(safeDir.x) || !std::isfinite(safeDir.y) || !std::isfinite(safeDir.z))
			safeDir = IPLVector3{ 0.0f, 0.0f, -1.0f };
		const float safeBlend = VRMath::ClampFinite(spatialBlend, 0.0f, 1.0f, 1.0f);

		const uint32_t curEpoch = g_AudioModeEpoch.load(std::memory_order_acquire);
		if (!st.wasAudible || st.lastGuid != guid || st.lastEpoch != curEpoch ||
		    st.inCount < 0 || st.inCount >= kFrameSize)
		{
			ResetChannelFifo(st, guid, curEpoch);
			st.wasAudible = true;
		}

		int consumed = 0;
		while (consumed < sampleCount)
		{
			const int needed = kFrameSize - st.inCount;
			const int avail = sampleCount - consumed;
			const int copyCount = (avail < needed) ? avail : needed;
			std::memcpy(st.inFifo + st.inCount, monoIn + consumed, static_cast<size_t>(copyCount) * sizeof(float));
			st.inCount += copyCount;
			consumed += copyCount;

			if (st.inCount == kFrameSize)
			{
				float* inPtrs[1] = { st.inFifo };
				float blkL[kFrameSize]{};
				float blkR[kFrameSize]{};
				float* outPtrs[2] = { blkL, blkR };

				IPLAudioBuffer inBuf{};
				inBuf.numChannels = 1;
				inBuf.numSamples = kFrameSize;
				inBuf.data = inPtrs;

				IPLAudioBuffer outBuf{};
				outBuf.numChannels = 2;
				outBuf.numSamples = kFrameSize;
				outBuf.data = outPtrs;

				IPLBinauralEffectParams params{};
				params.direction = safeDir;
				params.interpolation = IPL_HRTFINTERPOLATION_BILINEAR;
				params.spatialBlend = safeBlend;
				params.hrtf = g_IplHrtf;
				params.peakDelays = nullptr;

				g_Phonon.binauralApply(st.effect, &params, &inBuf, &outBuf);

				for (int i = 0; i < kFrameSize; ++i)
				{
					const uint32_t w = (st.outWrite + static_cast<uint32_t>(i)) & kOutRingMask;
					st.outL[w] = std::isfinite(blkL[i]) ? blkL[i] : 0.0f;
					st.outR[w] = std::isfinite(blkR[i]) ? blkR[i] : 0.0f;
				}
				st.outWrite += static_cast<uint32_t>(kFrameSize);
				st.inCount = 0;
			}
		}

		while (static_cast<int>(st.outWrite - st.outRead) < sampleCount)
		{
			const uint32_t w = st.outWrite & kOutRingMask;
			st.outL[w] = 0.0f;
			st.outR[w] = 0.0f;
			++st.outWrite;
		}

		for (int i = 0; i < sampleCount; ++i)
		{
			const uint32_t r = (st.outRead + static_cast<uint32_t>(i)) & kOutRingMask;
			outLeft[i] = st.outL[r];
			outRight[i] = st.outR[r];
		}
		st.outRead += static_cast<uint32_t>(sampleCount);
		return true;
	}
}
