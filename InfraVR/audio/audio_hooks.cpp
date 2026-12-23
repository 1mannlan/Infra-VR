#include "audio_internal.h"
#include "vr_audio.h"

#include "../core/crash_handler.h"
#include "../core/hook_util.h"
#include "../core/log.h"
#include "../core/vr_math.h"
#include "../engine/game.h"
#include "../engine/offsets.h"
#include "../engine/sigscanner.h"
#include "MinHook.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace VRAudioInternal
{
	namespace
	{
		struct MonoCaptureState
		{
			bool   active   = false;
			float* monoBuf  = nullptr;
			int    capacity = 0;
		};

		thread_local void*           tl_SpatializingChannel = nullptr;
		thread_local int             tl_SpatializingSlot    = -1;
		thread_local bool            tl_SpatializeCalled    = false;
		thread_local float           tl_CapturedDir[3]{ 1.0f, 0.0f, 0.0f };
		thread_local bool            tl_HasCapturedDir      = false;
		thread_local float           tl_CapturedMinDist     = 0.0f;
		thread_local MonoCaptureState tl_Capture{};
		thread_local ListenerPosePod  tl_LastListenerPose{};
		thread_local std::array<ChannelMetaPod, kMaxChannels> tl_LastChannelMeta{};

		AtomicFnPtr<tS_SpatializeChannel>          g_OrigS_SpatializeChannel{};
		AtomicFnPtr<tSpatializeChannelOpStack>     g_OrigSpatializeOpStack{};
		AtomicFnPtr<tSpatializeChannelLegacy>      g_OrigSpatializeLegacy{};
		AtomicFnPtr<tMIX_MixChannelsToPaintbuffer> g_OrigMIX_MixChannelsToPaintbuffer{};
		AtomicFnPtr<tMixMono>                      g_OrigMix8Mono{};
		AtomicFnPtr<tMixMono>                      g_OrigMix16Mono{};
		AtomicFnPtr<tS_FreeChannel>                g_OrigS_FreeChannel{};

		void* g_HookTargets[kHookCount]{};
		bool  g_HookCreated[kHookCount]{};

		struct ScopedAudioHookGuard
		{
			ScopedAudioHookGuard() noexcept { g_AudioHooksInFlight.fetch_add(1, std::memory_order_seq_cst); }
			~ScopedAudioHookGuard() noexcept { g_AudioHooksInFlight.fetch_sub(1, std::memory_order_seq_cst); }
		};

		void EnsureAudioThreadStackGuarantee() noexcept
		{
			thread_local static bool t_StackGuaranteeInstalled = false;
			if (!t_StackGuaranteeInstalled)
			{
				t_StackGuaranteeInstalled = true;
				CrashHandler::InstallThreadStackGuarantee();
			}
		}

		inline int32_t SaturateAddFloatSample(int32_t existing, float fSample) noexcept
		{
			if (!std::isfinite(fSample))
				return existing;
			const float clamped = std::clamp(fSample, -2147483000.0f, 2147483000.0f);
			const int64_t sum = static_cast<int64_t>(existing) + static_cast<int64_t>(clamped);
			constexpr int64_t kMin32 = std::numeric_limits<int32_t>::min();
			constexpr int64_t kMax32 = std::numeric_limits<int32_t>::max();
			if (sum < kMin32) return std::numeric_limits<int32_t>::min();
			if (sum > kMax32) return std::numeric_limits<int32_t>::max();
			return static_cast<int32_t>(sum);
		}

		inline void AccumulatePaintBuffer(
			PortableSamplePair* dst,
			const float* srcL,
			const float* srcR,
			int count,
			float gain) noexcept
		{
			const float scale = gain * 32767.0f;
			for (int s = 0; s < count; ++s)
			{
				dst[s].left  = SaturateAddFloatSample(dst[s].left,  srcL[s] * scale);
				dst[s].right = SaturateAddFloatSample(dst[s].right, srcR[s] * scale);
			}
		}

		bool TryCaptureSpatializedChannel(int soundChar, const Vector* pDir, float flMinDistFactor)
		{
			if (!VRAudio::IsSteamAudioActive() ||
			    tl_SpatializingChannel == nullptr ||
			    tl_SpatializingSlot < 0 ||
			    soundChar == '@' ||
			    flMinDistFactor >= 0.99f)
			{
				return false;
			}

			const uintptr_t chAddr = reinterpret_cast<uintptr_t>(tl_SpatializingChannel);
			const uint8_t flags0 = *reinterpret_cast<const uint8_t*>(chAddr + kChFlags0);
			if ((flags0 & kChFlags0_SkipHrtfMask) != 0u)
				return false;
			const float distMult = *reinterpret_cast<const float*>(chAddr + kChDistMult);
			const Vector chOrg = *reinterpret_cast<const Vector*>(chAddr + kChOrigin);
			const float orgLenSq = chOrg.x * chOrg.x + chOrg.y * chOrg.y + chOrg.z * chOrg.z;
			if (!std::isfinite(distMult) || !(distMult > 0.0f) ||
			    !std::isfinite(chOrg.x) || !std::isfinite(chOrg.y) || !std::isfinite(chOrg.z) ||
			    !std::isfinite(orgLenSq) || !(orgLenSq > 1.0f) || IsChannelStereo(tl_SpatializingChannel))
			{
				return false;
			}

			tl_SpatializeCalled = true;
			if (pDir && std::isfinite(pDir->x) && std::isfinite(pDir->y) && std::isfinite(pDir->z))
			{
				tl_CapturedDir[0] = pDir->x;
				tl_CapturedDir[1] = pDir->y;
				tl_CapturedDir[2] = pDir->z;
				tl_HasCapturedDir = true;
			}
			tl_CapturedMinDist = std::isfinite(flMinDistFactor) ? std::clamp(flMinDistFactor, 0.0f, 1.0f) : 0.0f;
			return true;
		}

		void __cdecl dS_SpatializeChannel(void* pChannel)
		{
			ScopedAudioHookGuard hookGuard;
			EnsureAudioThreadStackGuarantee();
			struct ScopeGuard
			{
				void* prevChan;
				int   prevSlot;
				bool  prevCalled;
				bool  prevHasDir;
				float prevDir[3];
				float prevMinDist;
				~ScopeGuard()
				{
					tl_SpatializingChannel = prevChan;
					tl_SpatializingSlot    = prevSlot;
					tl_SpatializeCalled    = prevCalled;
					tl_HasCapturedDir      = prevHasDir;
					tl_CapturedDir[0]      = prevDir[0];
					tl_CapturedDir[1]      = prevDir[1];
					tl_CapturedDir[2]      = prevDir[2];
					tl_CapturedMinDist     = prevMinDist;
				}
			} guard{
				tl_SpatializingChannel, tl_SpatializingSlot, tl_SpatializeCalled, tl_HasCapturedDir,
				{ tl_CapturedDir[0], tl_CapturedDir[1], tl_CapturedDir[2] }, tl_CapturedMinDist
			};

			const int slot = ChannelPtrToSlot(pChannel);
			tl_SpatializingChannel = pChannel;
			tl_SpatializingSlot    = slot;
			tl_SpatializeCalled    = false;
			tl_HasCapturedDir      = false;
			tl_CapturedDir[0] = 1.0f; tl_CapturedDir[1] = 0.0f; tl_CapturedDir[2] = 0.0f;
			tl_CapturedMinDist = 0.0f;

			if (const tS_SpatializeChannel orig = g_OrigS_SpatializeChannel.Load())
				orig(pChannel);

			if (slot >= 0)
			{
				ChannelAudioState& st = g_ChannelsState[slot];
				if (tl_SpatializeCalled && VRAudio::IsSteamAudioActive())
				{
					const uintptr_t chAddr = reinterpret_cast<uintptr_t>(pChannel);
					const int32_t guid = *reinterpret_cast<const int32_t*>(chAddr + kChGuid);
					const Vector chOrg = *reinterpret_cast<const Vector*>(chAddr + kChOrigin);
					const ChannelOriginPod orgPod{ guid, chOrg.x, chOrg.y, chOrg.z };
					g_ChannelOriginSlots[slot].Write(orgPod);

					ChannelMetaPod metaPod{};
					metaPod.guid = guid;
					metaPod.dirX = tl_HasCapturedDir ? tl_CapturedDir[0] : 1.0f;
					metaPod.dirY = tl_HasCapturedDir ? tl_CapturedDir[1] : 0.0f;
					metaPod.dirZ = tl_HasCapturedDir ? tl_CapturedDir[2] : 0.0f;
					metaPod.minDistFactor = tl_CapturedMinDist;
					metaPod.valid = 1u;
					g_ChannelMetaSlots[slot].Write(metaPod);

					st.spatialGuid.store(guid, std::memory_order_release);
					st.isSpatialized.store(true, std::memory_order_release);
				}
				else
				{
					st.isSpatialized.store(false, std::memory_order_release);
					st.spatialGuid.store(0, std::memory_order_release);
				}
			}
		}

		void __fastcall dSpatializeChannelOpStack(
			void* ecx, void* edx, int nSlot, float* pVolumes,
			const Vector* pDir, float flMinDistFactor, float flMaxGain)
		{
			(void)edx;
			ScopedAudioHookGuard hookGuard;
			if (pVolumes != nullptr && tl_SpatializingChannel != nullptr)
			{
				const uint8_t soundChar = *reinterpret_cast<const uint8_t*>(
					reinterpret_cast<uintptr_t>(tl_SpatializingChannel) + kChSoundChar);
				if (TryCaptureSpatializedChannel(static_cast<int>(soundChar), pDir, flMinDistFactor))
				{
					pVolumes[0] = 1.0f;
					pVolumes[1] = 1.0f;
					pVolumes[2] = 0.0f;
					pVolumes[3] = 0.0f;
					pVolumes[4] = 0.0f;
					pVolumes[5] = 0.0f;
					return;
				}
			}
			if (const tSpatializeChannelOpStack orig = g_OrigSpatializeOpStack.Load())
				orig(ecx, nSlot, pVolumes, pDir, flMinDistFactor, flMaxGain);
		}

		void __fastcall dSpatializeChannelLegacy(
			void* ecx, void* edx, int nSlot, int* pVolumes, int masterVol,
			const Vector* pDir, float gain, float flMinDistFactor, int soundChar)
		{
			(void)edx;
			ScopedAudioHookGuard hookGuard;
			if (pVolumes != nullptr && TryCaptureSpatializedChannel(soundChar, pDir, flMinDistFactor))
			{
				const float safeGain = std::isfinite(gain) ? std::clamp(gain, 0.0f, 16.0f) : 0.0f;
				const float scaledVol = static_cast<float>(masterVol) * safeGain;
				const int vol = std::isfinite(scaledVol) ? static_cast<int>(std::clamp(scaledVol, 0.0f, 255.0f)) : 0;
				pVolumes[0] = vol;
				pVolumes[1] = vol;
				pVolumes[2] = 0;
				pVolumes[3] = 0;
				pVolumes[4] = 0;
				pVolumes[5] = 0;
				return;
			}
			if (const tSpatializeChannelLegacy orig = g_OrigSpatializeLegacy.Load())
				orig(ecx, nSlot, pVolumes, masterVol, pDir, gain, flMinDistFactor, soundChar);
		}

		template <typename SampleT>
		void CaptureMonoSamples(const SampleT* pData, int outputOffset, int inputOffset, int rateScaleFix, int outCount, float scale)
		{
			if (!pData || !tl_Capture.monoBuf || tl_Capture.capacity <= 0 ||
			    outCount <= 0 || outputOffset < 0 || outputOffset >= tl_Capture.capacity ||
			    inputOffset < 0 || rateScaleFix <= 0)
			{
				return;
			}

			const uint32_t step14 = static_cast<uint32_t>(rateScaleFix) >> 14;
			uint32_t frac14 = static_cast<uint32_t>(inputOffset) >> 14;
			int idx = static_cast<int>(frac14 >> 14);
			frac14 &= 0x3FFFu;

			const int safeOut = std::min(outCount, tl_Capture.capacity - outputOffset);
			if (safeOut <= 0)
				return;

			const uint64_t endFrac = static_cast<uint64_t>(frac14) +
				static_cast<uint64_t>(safeOut - 1) * static_cast<uint64_t>(step14);
			const int maxValidIdx = idx + static_cast<int>(endFrac >> 14);

			for (int i = 0; i < safeOut; ++i)
			{
				if (idx < 0)
					break;
				const int dstIdx = outputOffset + i;
				int sampleInt = static_cast<int>(pData[idx]);
				if (frac14 != 0 && idx < maxValidIdx)
				{
					const int s1 = static_cast<int>(pData[idx + 1]);
					sampleInt += ((s1 - sampleInt) * static_cast<int>(frac14)) >> 14;
				}
				const float contrib = static_cast<float>(sampleInt) * scale;
				if (std::isfinite(contrib))
					tl_Capture.monoBuf[dstIdx] += contrib;

				frac14 += step14;
				idx += static_cast<int>(frac14 >> 14);
				frac14 &= 0x3FFFu;
			}
		}

		void __fastcall dMix8Mono(
			void* ecx, void* edx, void* pChannel, const void* pData,
			int outputOffset, int inputOffset, int rateScaleFix, int outCount, int timecompress)
		{
			(void)edx;
			ScopedAudioHookGuard hookGuard;
			if (tl_Capture.active)
			{
				CaptureMonoSamples<int8_t>(
					reinterpret_cast<const int8_t*>(pData), outputOffset, inputOffset, rateScaleFix, outCount, 1.0f / 128.0f);
				return;
			}
			if (const tMixMono orig = g_OrigMix8Mono.Load())
				orig(ecx, pChannel, pData, outputOffset, inputOffset, rateScaleFix, outCount, timecompress);
		}

		void __fastcall dMix16Mono(
			void* ecx, void* edx, void* pChannel, const void* pData,
			int outputOffset, int inputOffset, int rateScaleFix, int outCount, int timecompress)
		{
			(void)edx;
			ScopedAudioHookGuard hookGuard;
			if (tl_Capture.active)
			{
				CaptureMonoSamples<int16_t>(
					reinterpret_cast<const int16_t*>(pData), outputOffset, inputOffset, rateScaleFix, outCount, 1.0f / 32768.0f);
				return;
			}
			if (const tMixMono orig = g_OrigMix16Mono.Load())
				orig(ecx, pChannel, pData, outputOffset, inputOffset, rateScaleFix, outCount, timecompress);
		}

		ChannelMetaPod ReadChannelMetaConsistent(int slot, int32_t expectedGuid)
		{
			ChannelMetaPod pod{};
			if (g_ChannelMetaSlots[slot].TryRead(pod) && pod.valid && pod.guid == expectedGuid)
			{
				tl_LastChannelMeta[slot] = pod;
				return pod;
			}
			if (tl_LastChannelMeta[slot].valid && tl_LastChannelMeta[slot].guid == expectedGuid)
				return tl_LastChannelMeta[slot];
			return pod;
		}

		void __cdecl dS_FreeChannel(void* pChannel)
		{
			ScopedAudioHookGuard hookGuard;
			const int slot = ChannelPtrToSlot(pChannel);
			if (const tS_FreeChannel orig = g_OrigS_FreeChannel.Load())
				orig(pChannel);
			if (slot >= 0)
			{
				ChannelAudioState& st = g_ChannelsState[slot];
				st.isSpatialized.store(false, std::memory_order_release);
				st.spatialGuid.store(0, std::memory_order_release);
			}
		}

		void __cdecl dMIX_MixChannelsToPaintbuffer(CChannelList* pList, int64_t end, int flags, int rate, int rateMax)
		{
			ScopedAudioHookGuard hookGuard;
			EnsureAudioThreadStackGuarantee();
			const tMIX_MixChannelsToPaintbuffer origMix = g_OrigMIX_MixChannelsToPaintbuffer.Load();
			if (!origMix)
				return;
			if (!VRAudio::IsSteamAudioActive() || !pList || flags != 0 || rateMax != 44100 ||
			    (rate != 11025 && rate != 22050 && rate != 44100))
			{
#ifdef _DEBUG
				if (pList && rate == 44100 && flags == 0)
					g_StatNativeChunks.fetch_add(static_cast<uint64_t>(std::max(0, pList->count)), std::memory_order_relaxed);
#endif
				origMix(pList, end, flags, rate, rateMax);
				return;
			}

			const int64_t paintedTime = *reinterpret_cast<const int64_t*>(g_EngineBase + kRvaPaintedTime);
			const int64_t rawSamples64 = end - paintedTime;
			if (rawSamples64 <= 0 || rawSamples64 > kMaxMixTotalSamples)
			{
				origMix(pList, end, flags, rate, rateMax);
				return;
			}
			const int sampleCount = static_cast<int>(rawSamples64);

			PaintBuffer* paintBuffers = *reinterpret_cast<PaintBuffer* const*>(g_EngineBase + kRvaPaintBuffers);
			void* audioDevice = *reinterpret_cast<void* const*>(g_EngineBase + kRvaAudioDevice);
			if (!paintBuffers || !audioDevice ||
			    (rate == 44100 && (paintBuffers[2].factive == 0 || !paintBuffers[2].pbuf)))
			{
#ifdef _DEBUG
				if (rate == 44100)
					g_StatNativeChunks.fetch_add(static_cast<uint64_t>(std::max(0, pList->count)), std::memory_order_relaxed);
#endif
				origMix(pList, end, flags, rate, rateMax);
				return;
			}

			struct SavedEntry
			{
				int16_t chanIdx;
				uint8_t quashed;
			};
			SavedEntry saved[kMaxChannels]{};
			int savedCount = 0;

			// Filter into temporary nativeList so pList stays intact unless explicitly rebuilt.
			CChannelList nativeList{};
			nativeList.count = 0;
			const int origCount = std::clamp(static_cast<int>(pList->count), 0, kMaxChannels);
			for (int i = 0; i < origCount; ++i)
			{
				const int16_t chanIdx = pList->list[i];
				const uint8_t quashed = pList->quashed[i];
				bool isHrtf = false;
				if (chanIdx >= 0 && chanIdx < kMaxChannels)
				{
					const uint8_t* chPtr = GetChannelPtr(chanIdx);
					const int32_t guid = *reinterpret_cast<const int32_t*>(chPtr + kChGuid);
					void* sfx = *reinterpret_cast<void* const*>(chPtr + kChSfx);
					void* mixer = *reinterpret_cast<void* const*>(chPtr + kChMixer);
					const uint8_t flags0 = *reinterpret_cast<const uint8_t*>(chPtr + kChFlags0);
					const ChannelAudioState& st = g_ChannelsState[chanIdx];
					if (sfx && mixer && !(flags0 & kChFlags0_SkipHrtfMask) &&
					    st.isSpatialized.load(std::memory_order_acquire) &&
					    st.spatialGuid.load(std::memory_order_acquire) == guid &&
					    !IsChannelStereo(chPtr))
					{
						isHrtf = true;
					}
				}

				if (isHrtf)
				{
					saved[savedCount++] = { chanIdx, quashed };
				}
				else if (nativeList.count < kMaxChannels)
				{
					const int dst = nativeList.count++;
					nativeList.list[dst] = chanIdx;
					nativeList.quashed[dst] = quashed;
				}
			}

#ifdef _DEBUG
			if (rate == 44100 && nativeList.count > 0)
				g_StatNativeChunks.fetch_add(static_cast<uint64_t>(nativeList.count), std::memory_order_relaxed);
#endif

			origMix(&nativeList, end, flags, rate, rateMax);

			const int survivingNative = std::clamp(static_cast<int>(nativeList.count), 0, kMaxChannels);
			pList->count = survivingNative;
			for (int i = 0; i < survivingNative; ++i)
			{
				pList->list[i] = nativeList.list[i];
				pList->quashed[i] = nativeList.quashed[i];
			}

			if (savedCount == 0)
				return;

			// Preserve HRTF channels across 11025 and 22050 passes until the 44100 pass runs.
			if (rate != 44100 || rateMax != 44100)
			{
				for (int i = 0; i < savedCount && pList->count < kMaxChannels; ++i)
				{
					const int dst = pList->count++;
					pList->list[dst] = saved[i].chanIdx;
					pList->quashed[dst] = saved[i].quashed;
				}
				return;
			}

			ListenerPosePod snap{};
			if (g_ListenerPoseSlot.TryRead(snap))
				tl_LastListenerPose = snap;
			else
				snap = tl_LastListenerPose;

			const Vector listenerOrigin(snap.origin[0], snap.origin[1], snap.origin[2]);
			const Vector listenerFwd(snap.forward[0], snap.forward[1], snap.forward[2]);
			const Vector listenerRight(snap.right[0], snap.right[1], snap.right[2]);
			const Vector listenerUp(snap.up[0], snap.up[1], snap.up[2]);
			const bool poseValid = (snap.valid != 0u);

			void* soundOpSystem = reinterpret_cast<void*>(g_EngineBase + kRvaSoundOpSystem);
			const float timescale = g_PublishedTimescale.load(std::memory_order_acquire);
			const int sndPauseAll = g_PublishedSndPauseAll.load(std::memory_order_acquire);
			const bool gamePaused = g_PublishedGamePaused.load(std::memory_order_acquire);
			const float rawRoomScale = g_RoomSendScale.load(std::memory_order_relaxed);
			const float roomSendScale = std::isfinite(rawRoomScale) ? std::clamp(rawRoomScale, 0.0f, 1.5f) : 1.0f;
			const bool roomActive = (paintBuffers[1].factive != 0 && paintBuffers[1].pbuf != nullptr);
			const bool awayActive = (paintBuffers[3].factive != 0);

			typedef int  (__thiscall* tMixDataToDevice)(void* thisptr, void* pDevice, void* pChannel, int nSamples, int outputRate, int outputOffset);
			typedef int  (__thiscall* tSkipSamples)(void* thisptr, void* pChannel, int nSamples, int outputRate, int outputOffset);
			typedef bool (__thiscall* tShouldContinueMixing)(void* thisptr);

			float monoBuf[kMaxMixSamples + 4]{};
			float directMonoBuf[kMaxMixSamples + 4]{};
			float binL[kMaxMixSamples + 4]{};
			float binR[kMaxMixSamples + 4]{};

			for (int i = 0; i < savedCount; ++i)
			{
				const int16_t chanIdx = saved[i].chanIdx;
				const uint8_t quashed = saved[i].quashed;
				uint8_t* chPtr = GetChannelPtr(chanIdx);

				void* sfx = *reinterpret_cast<void* const*>(chPtr + kChSfx);
				const uint8_t flags1 = *reinterpret_cast<const uint8_t*>(chPtr + kChFlags1);
				bool pauseable = ((flags1 & kChFlags1_FromServer) != 0);
				if (sndPauseAll != 0 && sfx)
				{
					const uint8_t sfxFlags = *reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(sfx) + 0x0Cu);
					pauseable = ((sfxFlags & 0x02u) == 0);
				}
				if (pauseable && gamePaused)
				{
					if (pList->count < kMaxChannels)
					{
						const int dst = pList->count++;
						pList->list[dst] = chanIdx;
						pList->quashed[dst] = quashed;
					}
					continue;
				}

				void* mixer = *reinterpret_cast<void* const*>(chPtr + kChMixer);
				if (!mixer)
					continue;

				void** mixerVt = *reinterpret_cast<void***>(mixer);
				if (!mixerVt)
					continue;
				auto fnMixDataToDevice = reinterpret_cast<tMixDataToDevice>(mixerVt[1]);
				auto fnSkipSamples     = reinterpret_cast<tSkipSamples>(mixerVt[2]);
				auto fnShouldContinue  = reinterpret_cast<tShouldContinueMixing>(mixerVt[3]);

				float* pPitch = reinterpret_cast<float*>(chPtr + kChPitch);
				const float origPitch = *pPitch;

				if (quashed != 0)
				{
					*pPitch = origPitch * timescale;
					if (fnSkipSamples)
						fnSkipSamples(mixer, chPtr, sampleCount, kSampleRate, 0);
					g_ChannelsState[chanIdx].wasAudible = false;
				}
				else if (fnMixDataToDevice && g_FnScaleChannelVolume)
				{
					void* pSource = sfx ? *reinterpret_cast<void* const*>(reinterpret_cast<const uint8_t*>(sfx) + 0x08u) : nullptr;
					ChannelAudioState& st = g_ChannelsState[chanIdx];
					const int32_t guid = *reinterpret_cast<const int32_t*>(chPtr + kChGuid);
					const ChannelMetaPod meta = ReadChannelMetaConsistent(chanIdx, guid);

					for (int chunkOffset = 0; chunkOffset < sampleCount; chunkOffset += kMaxMixSamples)
					{
						const int chunkSamples = std::min(kMaxMixSamples, sampleCount - chunkOffset);

						const tS_UpdateMouth fnMouth = g_FnUpdateMouth.load(std::memory_order_acquire);
						if (fnMouth && pSource && (flags1 & kChFlags1_FromServer) != 0)
							fnMouth(chPtr, pSource, chunkSamples);

						*pPitch = origPitch * timescale;
						std::memset(monoBuf, 0, static_cast<size_t>(chunkSamples) * sizeof(float));

						{
							struct PaintCaptureScopeGuard
							{
								PaintBuffer* pb;
								uint8_t savedActive[6]{};
								PaintCaptureScopeGuard(PaintBuffer* buffers, float* buf, int cap) noexcept
									: pb(buffers)
								{
									for (int idx = 0; idx < 6; ++idx)
									{
										savedActive[idx] = pb[idx].factive;
										pb[idx].factive = (idx == 2) ? 1 : 0;
									}
									tl_Capture.monoBuf = buf;
									tl_Capture.capacity = cap;
									tl_Capture.active = true;
								}
								~PaintCaptureScopeGuard() noexcept
								{
									tl_Capture.active = false;
									tl_Capture.monoBuf = nullptr;
									tl_Capture.capacity = 0;
									for (int idx = 0; idx < 6; ++idx)
										pb[idx].factive = savedActive[idx];
								}
								PaintCaptureScopeGuard(const PaintCaptureScopeGuard&) = delete;
								PaintCaptureScopeGuard& operator=(const PaintCaptureScopeGuard&) = delete;
							} captureGuard(paintBuffers, monoBuf, chunkSamples);

							fnMixDataToDevice(mixer, audioDevice, chPtr, chunkSamples, kSampleRate, 0);
						}

						int32_t dryVol[12]{};
						int32_t totalDryInt = 0;
						if (g_FnScaleChannelVolume(&paintBuffers[2], chPtr, dryVol, 1))
							totalDryInt += dryVol[0];
						if (awayActive)
						{
							int32_t awayVol[12]{};
							if (g_FnScaleChannelVolume(&paintBuffers[3], chPtr, awayVol, 1))
								totalDryInt += awayVol[0];
						}
						const float dryGain = static_cast<float>(totalDryInt) / 256.0f;

						float roomGain = 0.0f;
						if (roomActive)
						{
							int32_t roomVol[12]{};
							if (g_FnScaleChannelVolume(&paintBuffers[1], chPtr, roomVol, 1))
								roomGain = (static_cast<float>(roomVol[0]) / 256.0f) * roomSendScale;
						}

						const float occ = g_OcclusionEnabled.load(std::memory_order_relaxed)
							? st.occlusionGain.load(std::memory_order_relaxed)
							: 1.0f;
						const float directGain = dryGain * occ;
						const uint32_t curEpoch = g_AudioModeEpoch.load(std::memory_order_acquire);

						if (directGain > 1e-5f)
						{
							// Execute GUID/Epoch/wasAudible FIFO reset before occlusion LPF so chunk 1 starts clean (R2-28).
							if (!st.wasAudible || st.lastGuid != guid || st.lastEpoch != curEpoch)
							{
								ResetChannelFifo(st, guid, curEpoch);
								st.wasAudible = true;
							}

							Vector dirWorld(meta.dirX, meta.dirY, meta.dirZ);
							if (poseValid)
							{
								ChannelOriginPod orgPod{};
								if (g_ChannelOriginSlots[chanIdx].TryRead(orgPod) && orgPod.guid == guid)
								{
									const Vector srcOrigin(orgPod.x, orgPod.y, orgPod.z);
									const float srcOrigLenSq = srcOrigin.x * srcOrigin.x + srcOrigin.y * srcOrigin.y + srcOrigin.z * srcOrigin.z;
									if (std::isfinite(srcOrigLenSq) && srcOrigLenSq > 1.0f)
									{
										const Vector toSrc = srcOrigin - listenerOrigin;
										const float lenSq = toSrc.x * toSrc.x + toSrc.y * toSrc.y + toSrc.z * toSrc.z;
										if (std::isfinite(lenSq) && lenSq > 1e-4f)
										{
											const float invLen = 1.0f / std::sqrt(lenSq);
											dirWorld = Vector(toSrc.x * invLen, toSrc.y * invLen, toSrc.z * invLen);
										}
									}
								}
							}

							IPLVector3 dirLocal{ 0.0f, 0.0f, -1.0f };
							if (poseValid)
							{
								dirLocal.x = DotProduct(dirWorld, listenerRight);
								dirLocal.y = DotProduct(dirWorld, listenerUp);
								dirLocal.z = -DotProduct(dirWorld, listenerFwd);
								const float dLenSq = dirLocal.x * dirLocal.x + dirLocal.y * dirLocal.y + dirLocal.z * dirLocal.z;
								if (std::isfinite(dLenSq) && dLenSq > 1e-6f)
								{
									const float invD = 1.0f / std::sqrt(dLenSq);
									dirLocal.x *= invD;
									dirLocal.y *= invD;
									dirLocal.z *= invD;
								}
								else
								{
									dirLocal = { 0.0f, 0.0f, -1.0f };
								}
							}

							const float spatialBlend = std::isfinite(meta.minDistFactor) ? std::clamp(1.0f - meta.minDistFactor, 0.0f, 1.0f) : 1.0f;
							const float rawOccFrac = std::isfinite(occ) ? ((1.0f - occ) / (1.0f - kOccludedGain)) : 0.0f;
							const float occFrac = std::isfinite(rawOccFrac) ? std::clamp(rawOccFrac, 0.0f, 1.0f) : 0.0f;
							for (int s = 0; s < chunkSamples; ++s)
							{
								if (!std::isfinite(monoBuf[s]))
									monoBuf[s] = 0.0f;
							}
							const float* directInput = monoBuf;
							if (occFrac > 0.01f)
							{
								if (st.cachedLpfOccFrac < 0.0f || std::abs(occFrac - st.cachedLpfOccFrac) > 0.002f)
								{
									const float cutoffHz = 16000.0f * std::pow(2000.0f / 16000.0f, occFrac);
									st.cachedLpfAlpha = 1.0f - std::exp(-2.0f * VRMath::kPi * cutoffHz / static_cast<float>(kSampleRate));
									st.cachedLpfOccFrac = occFrac;
								}
								const float lpfAlpha = st.cachedLpfAlpha;
								for (int s = 0; s < chunkSamples; ++s)
								{
									const float m = std::isfinite(monoBuf[s]) ? monoBuf[s] : 0.0f;
									st.lpfState += lpfAlpha * (m - st.lpfState);
									directMonoBuf[s] = st.lpfState;
								}
								directInput = directMonoBuf;
							}
							else if (chunkSamples > 0)
							{
								const float tail = monoBuf[chunkSamples - 1];
								st.lpfState = std::isfinite(tail) ? tail : 0.0f;
							}

							if (ProcessChannelBinaural(st, guid, directInput, chunkSamples, dirLocal, spatialBlend, binL, binR))
							{
#ifdef _DEBUG
								g_StatHrtfChunks.fetch_add(1, std::memory_order_relaxed);
#endif
								AccumulatePaintBuffer(paintBuffers[2].pbuf + chunkOffset, binL, binR, chunkSamples, directGain);
							}
							else
							{
								AccumulatePaintBuffer(paintBuffers[2].pbuf + chunkOffset, directInput, directInput, chunkSamples, directGain);
							}
						}
						else if (st.wasAudible)
						{
							ResetChannelFifo(st, guid, curEpoch);
							st.wasAudible = false;
						}

						if (roomActive && roomGain > 1e-5f)
						{
							AccumulatePaintBuffer(paintBuffers[1].pbuf + chunkOffset, monoBuf, monoBuf, chunkSamples, roomGain);
						}
					}
				}

				*pPitch = origPitch;

				const bool cont = fnShouldContinue ? fnShouldContinue(mixer) : false;
				if (cont)
				{
					if (pList->count < kMaxChannels)
					{
						const int dst = pList->count++;
						pList->list[dst] = chanIdx;
						pList->quashed[dst] = quashed;
					}
				}
				else
				{
					void* pOpStack = *reinterpret_cast<void* const*>(chPtr + kChOpStack);
					if (pOpStack && g_FnSosOpStackExecute)
						g_FnSosOpStackExecute(pOpStack, 4, chPtr, soundOpSystem);
					if (const tS_FreeChannel origFree = g_OrigS_FreeChannel.Load())
						origFree(chPtr);
					else if (g_FnFreeChannel)
						g_FnFreeChannel(chPtr);
					g_ChannelsState[chanIdx].wasAudible = false;
					g_ChannelsState[chanIdx].isSpatialized.store(false, std::memory_order_release);
					g_ChannelsState[chanIdx].spatialGuid.store(0, std::memory_order_release);
				}
			}
		}

		bool CreateHookSlot(int slotIdx, void* target, void* detour, void** origOut, const char* name)
		{
			if (g_HookCreated[slotIdx])
			{
				VRLog::Error("[VRAudio] Hook slot %d (%s) is already created; refusing to overwrite active slot.", slotIdx, name);
				return false;
			}
			g_HookTargets[slotIdx] = nullptr;
			g_HookCreated[slotIdx] = false;
			const uintptr_t targetAddr = reinterpret_cast<uintptr_t>(target);
			const bool inEngine = g_EngineBase != 0 && targetAddr >= g_EngineBase &&
				SigScanner::IsWithinModuleRange(g_EngineBase, targetAddr - g_EngineBase, 5u);
			if (!target || !inEngine ||
			    !SigScanner::IsReadableMemoryRange(target, 5u) ||
			    !SigScanner::IsExecutableCodePtr(target, 5u))
			{
				VRLog::Error("[VRAudio] Invalid/non-executable target for hook %s (%p)", name, target);
				return false;
			}
			MH_STATUS st = MH_OK;
			{
				std::lock_guard<std::mutex> mhLock(MinHookSync::PatchSuspendMutex());
				st = MH_CreateHook(target, detour, origOut);
			}
			if (st != MH_OK)
			{
				VRLog::Error("[VRAudio] MH_CreateHook failed for %s (status=%d)", name, static_cast<int>(st));
				return false;
			}
			g_HookTargets[slotIdx] = target;
			g_HookCreated[slotIdx] = true;
			g_AnyAudioHookCreated.store(true, std::memory_order_release);
			return true;
		}
	}

	bool CreateAndEnableAudioHooksUnlocked(Game* game)
	{
		if (!game || !game->m_Offsets)
			return false;

		if (g_AnyAudioHookCreated.load(std::memory_order_acquire) ||
		    g_AudioHooksInFlight.load(std::memory_order_acquire) > 0)
		{
			if (!DisableAudioHooksUnlocked() || !DrainAudioHooksInFlight(250))
			{
				VRLog::Error("[VRAudio] Previous audio hooks could not be disabled/drained; aborting hook re-creation to prevent UAF.");
				return false;
			}
			RemoveAudioHooksUnlocked();
			g_AnyAudioHookCreated.store(false, std::memory_order_release);
		}

		const struct
		{
			uintptr_t   addr;
			void*       detour;
			void      (*storeOrig)(void*);
			const char* name;
		} specs[kHookCount] = {
			{
				game->m_Offsets->S_SpatializeChannel.address,
				reinterpret_cast<void*>(&dS_SpatializeChannel),
				[](void* p) { g_OrigS_SpatializeChannel.Store(reinterpret_cast<tS_SpatializeChannel>(p)); },
				"S_SpatializeChannel"
			},
			{
				game->m_Offsets->AudioDevice_SpatializeChannelOpStack.address,
				reinterpret_cast<void*>(&dSpatializeChannelOpStack),
				[](void* p) { g_OrigSpatializeOpStack.Store(reinterpret_cast<tSpatializeChannelOpStack>(p)); },
				"SpatializeChannelOpStack"
			},
			{
				game->m_Offsets->AudioDevice_SpatializeChannelLegacy.address,
				reinterpret_cast<void*>(&dSpatializeChannelLegacy),
				[](void* p) { g_OrigSpatializeLegacy.Store(reinterpret_cast<tSpatializeChannelLegacy>(p)); },
				"SpatializeChannelLegacy"
			},
			{
				game->m_Offsets->MIX_MixChannelsToPaintbuffer.address,
				reinterpret_cast<void*>(&dMIX_MixChannelsToPaintbuffer),
				[](void* p) { g_OrigMIX_MixChannelsToPaintbuffer.Store(reinterpret_cast<tMIX_MixChannelsToPaintbuffer>(p)); },
				"MIX_MixChannelsToPaintbuffer"
			},
			{
				game->m_Offsets->AudioDevice_Mix8Mono.address,
				reinterpret_cast<void*>(&dMix8Mono),
				[](void* p) { g_OrigMix8Mono.Store(reinterpret_cast<tMixMono>(p)); },
				"Mix8Mono"
			},
			{
				game->m_Offsets->AudioDevice_Mix16Mono.address,
				reinterpret_cast<void*>(&dMix16Mono),
				[](void* p) { g_OrigMix16Mono.Store(reinterpret_cast<tMixMono>(p)); },
				"Mix16Mono"
			},
			{
				game->m_Offsets->S_FreeChannel.address,
				reinterpret_cast<void*>(&dS_FreeChannel),
				[](void* p) { g_OrigS_FreeChannel.Store(reinterpret_cast<tS_FreeChannel>(p)); },
				"S_FreeChannel"
			},
		};

		// Phase 1: create all hooks before enabling any of them.
		for (int i = 0; i < kHookCount; ++i)
		{
			void* origPtr = nullptr;
			if (!CreateHookSlot(i, reinterpret_cast<void*>(specs[i].addr), specs[i].detour, &origPtr, specs[i].name))
			{
				RemoveAudioHooksUnlocked();
				return false;
			}
			specs[i].storeOrig(origPtr);
		}

		// Phase 2: enable audio hooks directly under PatchSuspendMutex() without global MH_ApplyQueued()
		// so live SetConfig() transitions can never accidentally commit another subsystem's MinHook queue.
		int failedSlot = -1;
		MH_STATUS failedStatus = MH_OK;
		{
			MinHookSync::ScopedBatchLock batchLock;
			for (int i = 0; i < kHookCount; ++i)
			{
				const MH_STATUS enStatus = MH_EnableHook(g_HookTargets[i]);
				if (enStatus != MH_OK && enStatus != MH_ERROR_ENABLED)
				{
					failedSlot = i;
					failedStatus = enStatus;
					break;
				}
			}
		}

		if (failedSlot >= 0)
		{
			VRLog::Error("[VRAudio] MH_EnableHook failed on slot %d (%s, status=%d)",
				failedSlot, specs[failedSlot].name, static_cast<int>(failedStatus));
			if (DisableAudioHooksUnlocked() && DrainAudioHooksInFlight(250))
				RemoveAudioHooksUnlocked();
			else
				VRLog::Error("[VRAudio] Audio hooks did not disable/drain during enable rollback; skipping RemoveHook.");
			return false;
		}
		return true;
	}

	bool DisableAudioHooksUnlocked()
	{
		// Disable audio hook slots directly under PatchSuspendMutex() without calling global MH_ApplyQueued(),
		// so unrelated subsystems' pending MinHook queue entries can never be committed during audio teardown.
		MH_STATUS slotStatuses[kHookCount]{};
		bool slotTried[kHookCount]{};
		{
			MinHookSync::ScopedBatchLock batchLock;
			for (int i = 0; i < kHookCount; ++i)
			{
				if (g_HookCreated[i] && g_HookTargets[i])
				{
					slotTried[i] = true;
					MH_QueueDisableHook(g_HookTargets[i]);
					slotStatuses[i] = MH_DisableHook(g_HookTargets[i]);
				}
			}
		}

		bool allDisabled = true;
		for (int i = 0; i < kHookCount; ++i)
		{
			if (slotTried[i] && slotStatuses[i] != MH_OK && slotStatuses[i] != MH_ERROR_DISABLED)
			{
				VRLog::Error("[VRAudio] MH_DisableHook failed on slot %d (status=%d)", i, static_cast<int>(slotStatuses[i]));
				allDisabled = false;
			}
		}
		return allDisabled;
	}

	bool DrainAudioHooksInFlight(int maxWaitMs)
	{
		const unsigned long long startMs = GetTickCount64();
		auto waitZero = [&]() -> bool {
			while (g_AudioHooksInFlight.load(std::memory_order_seq_cst) > 0)
			{
				if ((GetTickCount64() - startMs) >= static_cast<unsigned long long>(maxWaitMs))
					return false;
				Sleep(1);
			}
			return true;
		};
		if (!waitZero())
			return false;
		// Brief post-disable settle window for threads preempted between detour entry and fetch_add(1).
		Sleep(10);
		return waitZero();
	}

	bool RemoveAudioHooksUnlocked()
	{
		bool anyRemaining = false;
		auto clearSlotOrig = [](int idx) {
			switch (idx)
			{
			case 0: g_OrigS_SpatializeChannel.Store(nullptr); break;
			case 1: g_OrigSpatializeOpStack.Store(nullptr); break;
			case 2: g_OrigSpatializeLegacy.Store(nullptr); break;
			case 3: g_OrigMIX_MixChannelsToPaintbuffer.Store(nullptr); break;
			case 4: g_OrigMix8Mono.Store(nullptr); break;
			case 5: g_OrigMix16Mono.Store(nullptr); break;
			case 6: g_OrigS_FreeChannel.Store(nullptr); break;
			default: break;
			}
		};

		for (int i = 0; i < kHookCount; ++i)
		{
			if (g_HookCreated[i] && g_HookTargets[i])
			{
				const MH_STATUS disSt = MinHookSync::DisableHook(g_HookTargets[i]);
				if (disSt != MH_OK && disSt != MH_ERROR_DISABLED)
				{
					VRLog::Warn("[VRAudio] RemoveAudioHooksUnlocked: DisableHook failed on slot %d (status=%d); keeping slot tracked.",
						i, static_cast<int>(disSt));
					anyRemaining = true;
					continue;
				}
				const MH_STATUS remSt = MinHookSync::RemoveHook(g_HookTargets[i]);
				if (remSt != MH_OK && remSt != MH_ERROR_NOT_CREATED)
				{
					VRLog::Warn("[VRAudio] RemoveAudioHooksUnlocked: RemoveHook failed on slot %d (status=%d); keeping slot tracked.",
						i, static_cast<int>(remSt));
					anyRemaining = true;
					continue;
				}
			}
			g_HookTargets[i] = nullptr;
			g_HookCreated[i] = false;
			clearSlotOrig(i);
		}
		g_AnyAudioHookCreated.store(anyRemaining, std::memory_order_release);
		return !anyRemaining;
	}
}
