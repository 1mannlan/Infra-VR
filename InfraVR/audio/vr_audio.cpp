#include "vr_audio.h"
#include "audio_internal.h"

#include "../core/log.h"
#include "../core/vr_math.h"
#include "../engine/cvar.h"
#include "../engine/game.h"
#include "../engine/offsets.h"
#include "../engine/sigscanner.h"
#include "../engine/source_trace.h"
#include "../sdk/trace.h"
#include "../vr/vr_session.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace VRAudioInternal
{
	std::mutex g_StateMutex;
	std::atomic<bool> g_Initialized{ false };
	std::atomic<bool> g_HooksInstalled{ false };
	std::atomic<bool> g_AnyAudioHookCreated{ false };
	std::atomic<bool> g_ShuttingDown{ false };
	std::atomic<int>  g_AudioHooksInFlight{ 0 };
	std::atomic<uint32_t> g_AudioModeEpoch{ 1u };
	Game* g_GamePtr = nullptr;
	uintptr_t g_EngineBase = 0;

	std::atomic<VRCvar::RawConVarView*> g_CvarHostTimescale{ nullptr };
	std::atomic<VRCvar::RawConVarView*> g_CvarSndPauseAll{ nullptr };
	std::atomic<VRCvar::RawConVarView*> g_CvarDspEnhanceStereo{ nullptr };

	std::atomic<AudioMode> g_ConfiguredMode{ AudioMode::SteamAudio };
	std::atomic<bool>      g_OcclusionEnabled{ true };
	std::atomic<float>     g_RoomSendScale{ 1.0f };
	std::atomic<float>     g_PublishedTimescale{ 1.0f };
	std::atomic<int>       g_PublishedSndPauseAll{ 0 };
	std::atomic<bool>      g_PublishedGamePaused{ false };
	std::atomic<bool>      g_PhononReady{ false };

	PhononAPI        g_Phonon{};
	IPLContext       g_IplContext = nullptr;
	IPLHRTF          g_IplHrtf = nullptr;
	IPLAudioSettings g_IplAudioSettings{ kSampleRate, kFrameSize };

	std::array<ChannelAudioState, kMaxChannels>             g_ChannelsState;
	std::array<SeqlockSlot<ChannelOriginPod>, kMaxChannels> g_ChannelOriginSlots;
	std::array<SeqlockSlot<ChannelMetaPod>, kMaxChannels>   g_ChannelMetaSlots;
	SeqlockSlot<ListenerPosePod>                            g_ListenerPoseSlot;

	tMIX_ScaleChannelVolume     g_FnScaleChannelVolume = nullptr;
	tS_FreeChannel              g_FnFreeChannel        = nullptr;
	tCSosOpStack_Execute        g_FnSosOpStackExecute  = nullptr;
	std::atomic<tS_UpdateMouth> g_FnUpdateMouth{ nullptr };

#ifdef _DEBUG
	std::atomic<uint64_t> g_StatHrtfChunks{ 0 };
	std::atomic<uint64_t> g_StatNativeChunks{ 0 };
	std::atomic<uint64_t> g_StatOcclusionRays{ 0 };
	std::atomic<uint64_t> g_StatOccludedHits{ 0 };
#endif

	namespace
	{
		std::atomic<bool> g_EnforcedSteamAudioCvars{ false };
		std::atomic<int>  g_PrevDspEnhanceStereo{ 0 };

		std::chrono::steady_clock::time_point g_LastOccTime{};
		std::chrono::steady_clock::time_point g_LastOccTraceTime{};
		bool g_HasLastOccTime = false;
		bool g_HasLastOccTraceTime = false;
		int  g_OcclusionCursor = 0;
		std::atomic<bool> g_ResetOcclusionCursorPending{ false };
		// Main-thread cached validated vtable pointers (avoids per-frame VirtualQuery syscalls).
		void* g_CachedDemoPlayerObj = nullptr;
		float (__thiscall* g_CachedDemoPlaybackRateFn)(void*) = nullptr;
		void* g_CachedSoundServicesObj = nullptr;
		bool  (__thiscall* g_CachedSoundIsPausedFn)(void*) = nullptr;
#ifdef _DEBUG
		std::chrono::steady_clock::time_point g_LastLogTime{};
#endif

		AudioMode ParseAudioMode(SpatialAudioMode mode) noexcept
		{
			return (mode == SpatialAudioMode::Native) ? AudioMode::Native : AudioMode::SteamAudio;
		}

		const char* AudioModeName(AudioMode mode) noexcept
		{
			switch (mode)
			{
			case AudioMode::SteamAudio: return "steam_audio";
			case AudioMode::Native:     return "native";
			}
			return "steam_audio";
		}
	}

	bool IsChannelStereo(const void* pChannel)
	{
		if (!pChannel)
			return false;
		const uintptr_t ch = reinterpret_cast<uintptr_t>(pChannel);
		void* sfx = *reinterpret_cast<void* const*>(ch + kChSfx);
		if (!sfx)
			return false;
		void* pSource = *reinterpret_cast<void* const*>(reinterpret_cast<uintptr_t>(sfx) + 0x08u);
		if (!pSource)
			return false;
		typedef bool(__thiscall* tIsStereoWav)(void*);
		void** vt = *reinterpret_cast<void***>(pSource);
		if (!vt || !vt[13])
			return false;
		auto fnIsStereo = reinterpret_cast<tIsStereoWav>(vt[13]);
		return fnIsStereo(pSource);
	}

	float GetHostTimescale()
	{
		float scale = 1.0f;
		if (VRCvar::RawConVarView* var = g_CvarHostTimescale.load(std::memory_order_acquire))
			scale = VRCvar::ReadFloatDirect(var, 1.0f);

		if (g_EngineBase)
		{
			void* pDemoPlayer = *reinterpret_cast<void* const*>(g_EngineBase + kRvaDemoPlayer);
			if (pDemoPlayer != g_CachedDemoPlayerObj)
			{
				g_CachedDemoPlayerObj = pDemoPlayer;
				g_CachedDemoPlaybackRateFn = SigScanner::ResolveVtableFnByOffset<float(__thiscall*)(void*)>(pDemoPlayer, 0x15Cu);
			}
			if (pDemoPlayer && g_CachedDemoPlaybackRateFn)
			{
				const float demoRate = g_CachedDemoPlaybackRateFn(pDemoPlayer);
				if (std::isfinite(demoRate) && demoRate > 0.0f && demoRate < 32.0f)
					scale = demoRate;
			}
		}

		if (!std::isfinite(scale) || scale <= 0.0f || scale > 32.0f)
			scale = 1.0f;
		return scale;
	}

	int GetSndPauseAll() noexcept
	{
		VRCvar::RawConVarView* var = g_CvarSndPauseAll.load(std::memory_order_acquire);
		return var ? VRCvar::ReadIntDirect(var, 0) : 0;
	}

	bool IsSoundEnginePaused(Game* game)
	{
		if (g_EngineBase)
		{
			void* pSvc = *reinterpret_cast<void* const*>(g_EngineBase + kRvaSoundServices);
			if (pSvc != g_CachedSoundServicesObj)
			{
				g_CachedSoundServicesObj = pSvc;
				g_CachedSoundIsPausedFn = SigScanner::ResolveVtableFn<bool(__thiscall*)(void*)>(pSvc, 16u);
			}
			if (pSvc && g_CachedSoundIsPausedFn)
				return g_CachedSoundIsPausedFn(pSvc);
		}
		return (game && game->m_EngineClient) ? game->m_EngineClient->IsPaused() : false;
	}
}

namespace VRAudio
{
	using namespace VRAudioInternal;

	bool Init(Game* game)
	{
		std::lock_guard<std::mutex> lock(g_StateMutex);
		if (g_Initialized.load(std::memory_order_acquire))
			return true;

		g_ShuttingDown.store(false, std::memory_order_release);
		g_HasLastOccTime = false;
		g_HasLastOccTraceTime = false;
		g_OcclusionCursor = 0;
		g_EnforcedSteamAudioCvars.store(false, std::memory_order_relaxed);
		g_GamePtr = game;
		g_EngineBase = game ? game->m_BaseEngine : reinterpret_cast<uintptr_t>(GetModuleHandleA("engine.dll"));
#ifdef _DEBUG
		g_LastLogTime = std::chrono::steady_clock::now();
#endif

		if (!game || !game->m_Offsets || !g_EngineBase)
		{
			VRLog::Warn("[VRAudio] Missing Game/Offsets/engine.dll base; Steam Audio hooks skipped");
			return false;
		}

		// Validate all engine.dll global RVAs against the loaded PE image before enabling audio hooks (CR-33).
		auto validateEngineGlobal = [&](uintptr_t rva, size_t bytes, const char* label) -> bool {
			if (!SigScanner::IsWithinModuleRange(g_EngineBase, rva, bytes) ||
			    !SigScanner::IsReadableMemoryRange(reinterpret_cast<const void*>(g_EngineBase + rva), bytes))
			{
				VRLog::Error("[VRAudio] engine.dll global '%s' (RVA 0x%IX, %zu bytes) out of range or unreadable; falling back to native audio.",
					label, static_cast<size_t>(rva), bytes);
				return false;
			}
			return true;
		};
		if (!validateEngineGlobal(kRvaChannels,      static_cast<size_t>(kMaxChannels) * static_cast<size_t>(kChannelStride), "channels") ||
		    !validateEngineGlobal(kRvaPaintedTime,   sizeof(int64_t), "paintedtime") ||
		    !validateEngineGlobal(kRvaSoundOpSystem, sizeof(void*),   "g_pSoundOperatorSystem") ||
		    !validateEngineGlobal(kRvaPaintBuffers,  sizeof(void*),   "paintbuffers") ||
		    !validateEngineGlobal(kRvaAudioDevice,   sizeof(void*),   "g_AudioDevice") ||
		    !validateEngineGlobal(kRvaDemoPlayer,    sizeof(void*),   "demoplayer") ||
		    !validateEngineGlobal(kRvaSoundServices, sizeof(void*),   "g_pSoundServices"))
		{
			g_ConfiguredMode.store(AudioMode::Native, std::memory_order_release);
			g_HooksInstalled.store(false, std::memory_order_release);
			g_Initialized.store(false, std::memory_order_release);
			return false;
		}

		if (game->m_VR)
		{
			const float safeRoomSend = std::isfinite(game->m_VR->m_SpatialAudioRoomSend)
				? std::clamp(game->m_VR->m_SpatialAudioRoomSend, 0.0f, 1.5f)
				: 1.0f;
			g_ConfiguredMode.store(ParseAudioMode(game->m_VR->m_SpatialAudioMode), std::memory_order_relaxed);
			g_OcclusionEnabled.store(game->m_VR->m_SpatialAudioOcclusion, std::memory_order_relaxed);
			g_RoomSendScale.store(safeRoomSend, std::memory_order_relaxed);
		}

		g_CvarHostTimescale.store(VRCvar::FindVar("host_timescale"), std::memory_order_release);
		g_CvarSndPauseAll.store(VRCvar::FindVar("snd_pause_all"), std::memory_order_release);
		VRCvar::RawConVarView* pDsp = VRCvar::FindVar("dsp_enhance_stereo");
		g_CvarDspEnhanceStereo.store(pDsp, std::memory_order_release);
		if (pDsp)
			g_PrevDspEnhanceStereo.store(VRCvar::ReadIntDirect(pDsp, 0), std::memory_order_relaxed);

		g_FnScaleChannelVolume = reinterpret_cast<tMIX_ScaleChannelVolume>(game->m_Offsets->MIX_ScaleChannelVolume.address);
		g_FnFreeChannel        = reinterpret_cast<tS_FreeChannel>(game->m_Offsets->S_FreeChannel.address);
		g_FnSosOpStackExecute  = reinterpret_cast<tCSosOpStack_Execute>(game->m_Offsets->CSosOpStack_Execute.address);
		const bool requiredHelpersValid =
			g_FnScaleChannelVolume && SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(g_FnScaleChannelVolume)) &&
			g_FnFreeChannel && SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(g_FnFreeChannel)) &&
			g_FnSosOpStackExecute && SigScanner::IsExecutableCodePtr(reinterpret_cast<const void*>(g_FnSosOpStackExecute));
		if (!requiredHelpersValid)
		{
			VRLog::Error("[VRAudio] Missing required engine audio helper signature(s); leaving native audio active.");
			g_FnScaleChannelVolume = nullptr;
			g_FnFreeChannel = nullptr;
			g_FnSosOpStackExecute = nullptr;
			g_ConfiguredMode.store(AudioMode::Native, std::memory_order_release);
			g_HooksInstalled.store(false, std::memory_order_release);
			g_Initialized.store(false, std::memory_order_release);
			return false;
		}
		g_FnUpdateMouth.store(nullptr, std::memory_order_release);
		if (g_EngineBase && SigScanner::IsWithinModuleRange(g_EngineBase, kRvaUpdateMouth, 7u))
		{
			const uint8_t* pMouth = reinterpret_cast<const uint8_t*>(g_EngineBase + kRvaUpdateMouth);
			if (SigScanner::IsReadableMemoryRange(pMouth, 7u) &&
			    SigScanner::IsExecutableCodePtr(pMouth, 7u) &&
			    pMouth[0] == 0x55 && pMouth[1] == 0x8B && pMouth[2] == 0xEC &&
			    pMouth[3] == 0x53 && pMouth[4] == 0x8B && pMouth[5] == 0x5D && pMouth[6] == 0x08)
			{
				g_FnUpdateMouth.store(reinterpret_cast<tS_UpdateMouth>(const_cast<uint8_t*>(pMouth)), std::memory_order_release);
			}
		}

		if (g_ConfiguredMode.load(std::memory_order_acquire) == AudioMode::Native)
		{
			g_HooksInstalled.store(false, std::memory_order_release);
			g_Initialized.store(true, std::memory_order_release);
			VRLog::Info("[VRAudio] Init complete: mode=native (lazy phonon.dll load deferred).");
			return true;
		}

		if (!LoadPhononLibrary())
		{
			VRLog::Error("[VRAudio] Steam Audio load/init failed; leaving native audio untouched.");
			return false;
		}

		if (!CreateAndEnableAudioHooksUnlocked(game))
		{
			VRLog::Error("[VRAudio] Audio hook installation failed; releasing Steam Audio resources.");
			if (DisableAudioHooksUnlocked() && DrainAudioHooksInFlight(250))
			{
				if (RemoveAudioHooksUnlocked())
					ReleasePhononResourcesUnlocked();
				else
					VRLog::Error("[VRAudio] Some audio hooks could not be removed during Init rollback; keeping Phonon alive to avoid UAF.");
			}
			else
			{
				VRLog::Error("[VRAudio] Audio hooks could not be safely disabled/drained during Init rollback; keeping Phonon alive to avoid UAF.");
			}
			g_HooksInstalled.store(false, std::memory_order_release);
			g_Initialized.store(false, std::memory_order_release);
			return false;
		}

		g_HooksInstalled.store(true, std::memory_order_release);
		g_Initialized.store(true, std::memory_order_release);

		VRLog::Info("[VRAudio] Init complete: mode=%s active=%d",
			AudioModeName(g_ConfiguredMode.load(std::memory_order_relaxed)),
			IsSteamAudioActive() ? 1 : 0);
		return true;
	}

	bool Shutdown(bool allowResourceRelease)
	{
		std::lock_guard<std::mutex> lock(g_StateMutex);
		const bool wasInitialized = g_Initialized.load(std::memory_order_acquire);
		const bool needHookDrain = g_HooksInstalled.load(std::memory_order_acquire) ||
		                           g_AnyAudioHookCreated.load(std::memory_order_acquire) ||
		                           (g_AudioHooksInFlight.load(std::memory_order_acquire) > 0);
		if (!wasInitialized && !needHookDrain && !g_Phonon.IsLoaded() && !g_IplContext && !g_IplHrtf)
		{
			if (allowResourceRelease)
				g_GamePtr = nullptr;
			return true;
		}

		g_ShuttingDown.store(true, std::memory_order_seq_cst);
		g_ConfiguredMode.store(AudioMode::Native, std::memory_order_release);
		g_ResetOcclusionCursorPending.store(true, std::memory_order_release);

		if (g_EnforcedSteamAudioCvars.exchange(false, std::memory_order_acq_rel))
		{
			if (VRCvar::RawConVarView* pDsp = g_CvarDspEnhanceStereo.load(std::memory_order_acquire))
				VRCvar::WriteRawInt(pDsp, g_PrevDspEnhanceStereo.load(std::memory_order_relaxed));
		}

		bool audioDrained = true;
		if (needHookDrain)
		{
			const bool disabledOk = DisableAudioHooksUnlocked();
			audioDrained = disabledOk && DrainAudioHooksInFlight(250);
			if (!audioDrained)
			{
				const int remainingInFlight = g_AudioHooksInFlight.load(std::memory_order_acquire);
				VRLog::Error("[VRAudio] Audio hooks could not be safely disabled/drained (disabledOk=%d, remaining=%d); skipping hook removal and Phonon release to prevent UAF",
					disabledOk ? 1 : 0, remainingInFlight);
			}
		}

		if (audioDrained && allowResourceRelease)
		{
			g_HasLastOccTime = false;
			g_HasLastOccTraceTime = false;
			g_CachedDemoPlayerObj = nullptr;
			g_CachedDemoPlaybackRateFn = nullptr;
			g_CachedSoundServicesObj = nullptr;
			g_CachedSoundIsPausedFn = nullptr;
			bool allRemoved = true;
			if (needHookDrain)
				allRemoved = RemoveAudioHooksUnlocked();
			if (allRemoved)
				ReleasePhononResourcesUnlocked();
			else
				audioDrained = false;
			g_GamePtr = nullptr;
		}
		else if (audioDrained && !allowResourceRelease)
		{
			VRLog::Warn("[VRAudio] Deferring audio hook removal and Phonon release because main detours did not drain.");
		}

		g_CvarHostTimescale.store(nullptr, std::memory_order_release);
		g_CvarSndPauseAll.store(nullptr, std::memory_order_release);
		g_CvarDspEnhanceStereo.store(nullptr, std::memory_order_release);
		g_HooksInstalled.store(false, std::memory_order_release);
		g_Initialized.store(false, std::memory_order_release);
		g_FnUpdateMouth.store(nullptr, std::memory_order_release);
		if (audioDrained && allowResourceRelease)
			VRLog::Info("[VRAudio] Shutdown complete");
		return audioDrained;
	}

	void SetConfig(SpatialAudioMode mode, bool occlusion, float roomSend)
	{
		const AudioMode parsed = ParseAudioMode(mode);
		if (parsed == AudioMode::SteamAudio && g_Initialized.load(std::memory_order_acquire) &&
		    !g_HooksInstalled.load(std::memory_order_acquire))
		{
			std::lock_guard<std::mutex> lock(g_StateMutex);
			if (g_Initialized.load(std::memory_order_acquire) && !g_ShuttingDown.load(std::memory_order_acquire) &&
			    !g_HooksInstalled.load(std::memory_order_acquire))
			{
				if (!g_GamePtr)
					return;

				bool installed = false;
				if (LoadPhononLibrary())
				{
					if (CreateAndEnableAudioHooksUnlocked(g_GamePtr))
					{
						g_HooksInstalled.store(true, std::memory_order_release);
						installed = true;
					}
					else
					{
						VRLog::Error("[VRAudio] Live audio hook installation failed; rolling back Steam Audio resources.");
						if (DisableAudioHooksUnlocked() && DrainAudioHooksInFlight(250))
						{
							if (RemoveAudioHooksUnlocked())
								ReleasePhononResourcesUnlocked();
							else
								VRLog::Error("[VRAudio] Live rollback could not remove all audio hooks; keeping Phonon alive to avoid UAF.");
						}
						else
						{
							VRLog::Error("[VRAudio] Live rollback could not safely disable/drain audio hooks; keeping Phonon alive to avoid UAF.");
						}
					}
				}
				if (!installed)
				{
					const float safeRoomSend = std::isfinite(roomSend) ? std::clamp(roomSend, 0.0f, 1.5f) : 1.0f;
					g_ConfiguredMode.store(AudioMode::Native, std::memory_order_release);
					g_OcclusionEnabled.store(occlusion, std::memory_order_relaxed);
					g_RoomSendScale.store(safeRoomSend, std::memory_order_relaxed);
					return;
				}
			}
		}

		const float safeRoomSend = std::isfinite(roomSend) ? std::clamp(roomSend, 0.0f, 1.5f) : 1.0f;
		const AudioMode curMode = g_ConfiguredMode.load(std::memory_order_acquire);
		if (curMode != parsed)
			g_AudioModeEpoch.fetch_add(1u, std::memory_order_acq_rel);

		const AudioMode prev = g_ConfiguredMode.exchange(parsed, std::memory_order_release);
		g_OcclusionEnabled.store(occlusion, std::memory_order_relaxed);
		g_RoomSendScale.store(safeRoomSend, std::memory_order_relaxed);

		if (prev != parsed)
		{
			if (g_Initialized.load(std::memory_order_acquire))
			{
				VRLog::Info("[VRAudio] Live config update: mode=%s occlusion=%d roomSend=%.2f active=%d",
					AudioModeName(parsed), occlusion ? 1 : 0, safeRoomSend, IsSteamAudioActive() ? 1 : 0);
			}
		}
	}

	void OnLevelTransition()
	{
		std::lock_guard<std::mutex> lock(g_StateMutex);
		if (g_ShuttingDown.load(std::memory_order_acquire))
			return;
		g_AudioModeEpoch.fetch_add(1u, std::memory_order_acq_rel);
		g_ResetOcclusionCursorPending.store(true, std::memory_order_release);
		for (ChannelAudioState& st : g_ChannelsState)
		{
			st.isSpatialized.store(false, std::memory_order_release);
			st.spatialGuid.store(0, std::memory_order_relaxed);
			st.occlusionGain.store(1.0f, std::memory_order_relaxed);
			st.cachedOcclusionTarget = 1.0f;
			st.cachedTargetGuid = 0;
		}
	}

	bool IsSteamAudioActive()
	{
		return g_Initialized.load(std::memory_order_acquire) &&
		       g_HooksInstalled.load(std::memory_order_acquire) &&
		       !g_ShuttingDown.load(std::memory_order_acquire) &&
		       g_PhononReady.load(std::memory_order_acquire) &&
		       (g_ConfiguredMode.load(std::memory_order_acquire) == AudioMode::SteamAudio);
	}

	void UpdateListenerPose(const Vector& origin, const QAngle& angles, bool vrEnabled, Game* game)
	{
		if (!g_Initialized.load(std::memory_order_acquire) || g_ShuttingDown.load(std::memory_order_acquire))
			return;

		const bool activeNow = vrEnabled && IsSteamAudioActive() && g_EngineBase != 0;
		if (!activeNow)
		{
			if (g_EnforcedSteamAudioCvars.exchange(false, std::memory_order_acq_rel))
			{
				if (VRCvar::RawConVarView* pDsp = g_CvarDspEnhanceStereo.load(std::memory_order_acquire))
					VRCvar::WriteRawInt(pDsp, g_PrevDspEnhanceStereo.load(std::memory_order_relaxed));
			}
			g_HasLastOccTime = false;
			g_HasLastOccTraceTime = false;
			return;
		}

		if (!g_CvarHostTimescale.load(std::memory_order_relaxed))
			g_CvarHostTimescale.store(VRCvar::FindVar("host_timescale"), std::memory_order_release);
		if (!g_CvarSndPauseAll.load(std::memory_order_relaxed))
			g_CvarSndPauseAll.store(VRCvar::FindVar("snd_pause_all"), std::memory_order_release);
		if (!g_CvarDspEnhanceStereo.load(std::memory_order_relaxed))
			g_CvarDspEnhanceStereo.store(VRCvar::FindVar("dsp_enhance_stereo"), std::memory_order_release);

		// Publish main-thread-owned timescale, snd_pause_all, and pause state atomically for the audio mix thread.
		g_PublishedTimescale.store(GetHostTimescale(), std::memory_order_release);
		g_PublishedSndPauseAll.store(GetSndPauseAll(), std::memory_order_release);
		g_PublishedGamePaused.store(IsSoundEnginePaused(game), std::memory_order_release);

		Vector fwd{}, right{}, up{};
		QAngle::AngleVectors(angles, &fwd, &right, &up);
		if (VRMath::IsFiniteVec(origin) && VRMath::IsFiniteVec(fwd) &&
		    VRMath::IsFiniteVec(right) && VRMath::IsFiniteVec(up))
		{
			ListenerPosePod pod{};
			pod.valid = 1u;
			pod.origin[0] = origin.x; pod.origin[1] = origin.y; pod.origin[2] = origin.z;
			pod.forward[0] = fwd.x;   pod.forward[1] = fwd.y;   pod.forward[2] = fwd.z;
			pod.right[0] = right.x;   pod.right[1] = right.y;   pod.right[2] = right.z;
			pod.up[0] = up.x;         pod.up[1] = up.y;         pod.up[2] = up.z;
			g_ListenerPoseSlot.Write(pod);
		}

		if (VRCvar::RawConVarView* pDsp = g_CvarDspEnhanceStereo.load(std::memory_order_acquire))
		{
			if (!g_EnforcedSteamAudioCvars.exchange(true, std::memory_order_acq_rel))
			{
				g_PrevDspEnhanceStereo.store(VRCvar::ReadIntDirect(pDsp, 0), std::memory_order_relaxed);
				VRCvar::WriteRawInt(pDsp, 0);
			}
		}

		if (g_ResetOcclusionCursorPending.exchange(false, std::memory_order_acq_rel))
		{
			g_HasLastOccTime = false;
			g_HasLastOccTraceTime = false;
			g_OcclusionCursor = 0;
		}

		if (g_OcclusionEnabled.load(std::memory_order_relaxed) &&
		    game && game->m_EngineTrace && game->m_EngineClient && game->m_EngineClient->IsInGame())
		{
			const auto occNow = std::chrono::steady_clock::now();
			float occDt = 1.0f / 90.0f;
			if (g_HasLastOccTime)
				occDt = std::clamp(std::chrono::duration<float>(occNow - g_LastOccTime).count(), 0.001f, 0.1f);
			g_LastOccTime = occNow;
			g_HasLastOccTime = true;
			const float occAlpha = 1.0f - std::exp(-occDt / kOcclusionSmoothTauSec);

			const bool doTraceTick = !g_HasLastOccTraceTime ||
			                         (std::chrono::duration<float>(occNow - g_LastOccTraceTime).count() >= 0.05f);
			if (doTraceTick)
			{
				g_LastOccTraceTime = occNow;
				g_HasLastOccTraceTime = true;
			}

			CTraceFilterWorldOnly worldFilter;
			int tracesUsed = 0;
			int startCursor = g_OcclusionCursor;
			int nextCursor = startCursor;

			auto evaluateChannelTrace = [&](int slot, int32_t guid, int& ioTracesUsed, bool& outOriginValid) {
				outOriginValid = false;
				ChannelOriginPod orgPod{};
				if (!g_ChannelOriginSlots[slot].TryRead(orgPod) || orgPod.guid != guid)
					return 1.0f;
				const Vector srcOrigin(orgPod.x, orgPod.y, orgPod.z);
				if (!std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z) ||
				    !std::isfinite(srcOrigin.x) || !std::isfinite(srcOrigin.y) || !std::isfinite(srcOrigin.z))
				{
					return 1.0f;
				}

				const float srcOrigLenSq = srcOrigin.x * srcOrigin.x + srcOrigin.y * srcOrigin.y + srcOrigin.z * srcOrigin.z;
				if (!std::isfinite(srcOrigLenSq) || !(srcOrigLenSq > 1.0f))
					return 1.0f;

				const Vector delta = srcOrigin - origin;
				const float dist = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
				if (!std::isfinite(dist))
					return 1.0f;

				if (dist < kMinOcclusionDist || dist > kMaxOcclusionDist)
				{
					outOriginValid = true;
					return 1.0f;
				}

				if (ioTracesUsed >= kMaxOcclusionTracesPerFrame)
					return 1.0f;

				CGameTrace trLow;
				Ray_t rayLow;
				rayLow.Init(origin, srcOrigin + Vector(0.0f, 0.0f, 4.0f));
				game->m_EngineTrace->TraceRay(rayLow, CONTENTS_SOLID, &worldFilter, &trLow);
				++ioTracesUsed;

#ifdef _DEBUG
				g_StatOcclusionRays.fetch_add(1, std::memory_order_relaxed);
#endif
				// Short-circuit high raycast when the low ray already has clear line-of-sight.
				if (trLow.fraction >= 0.96f)
				{
					outOriginValid = true;
					return 1.0f;
				}

				// If budget hit 16 on trLow, skip trHigh and leave outOriginValid = false so caller does not clamp kOccludedGain.
				if (ioTracesUsed >= kMaxOcclusionTracesPerFrame)
					return 1.0f;

				float targetGain = 1.0f;
				CGameTrace trHigh;
				Ray_t rayHigh;
				rayHigh.Init(origin, srcOrigin + Vector(0.0f, 0.0f, 28.0f));
				game->m_EngineTrace->TraceRay(rayHigh, CONTENTS_SOLID, &worldFilter, &trHigh);
				++ioTracesUsed;
#ifdef _DEBUG
				g_StatOcclusionRays.fetch_add(1, std::memory_order_relaxed);
#endif
				if (trHigh.fraction < 0.96f)
				{
					targetGain = kOccludedGain;
#ifdef _DEBUG
					g_StatOccludedHits.fetch_add(1, std::memory_order_relaxed);
#endif
				}
				outOriginValid = true;
				return targetGain;
			};

			// First pass: trace any newly started sound guid immediately so occlusion snaps cleanly.
			bool tracedThisFrame[kMaxChannels]{};
			for (int slot = 0; slot < kMaxChannels; ++slot)
			{
				ChannelAudioState& st = g_ChannelsState[slot];
				if (!st.isSpatialized.load(std::memory_order_acquire))
				{
					st.cachedOcclusionTarget = 1.0f;
					st.cachedTargetGuid = 0;
					st.occlusionGain.store(1.0f, std::memory_order_relaxed);
					continue;
				}

				const int32_t guid = st.spatialGuid.load(std::memory_order_acquire);
				if (guid == 0)
					continue;

				const bool isNewGuid = (st.cachedTargetGuid != guid);
				if (isNewGuid)
				{
					bool resultValid = false;
					if (tracesUsed < kMaxOcclusionTracesPerFrame)
					{
						const int prevTraces = tracesUsed;
						const float targetGain = evaluateChannelTrace(slot, guid, tracesUsed, resultValid);
						if (resultValid)
						{
							st.cachedOcclusionTarget = targetGain;
							st.cachedTargetGuid = guid;
							st.occlusionGain.store(targetGain, std::memory_order_relaxed);
							if (tracesUsed > prevTraces)
								tracedThisFrame[slot] = true;
						}
					}
					if (!resultValid)
					{
						// Clear stale occlusion gain from the previous sound that owned this channel slot.
						st.cachedOcclusionTarget = 1.0f;
						st.cachedTargetGuid = 0;
						st.occlusionGain.store(1.0f, std::memory_order_relaxed);
					}
				}
			}

			// Second pass: round-robin up to 16 actual rays/frame across active spatialized slots.
			if (doTraceTick && tracesUsed < kMaxOcclusionTracesPerFrame)
			{
				for (int step = 0; step < kMaxChannels && tracesUsed < kMaxOcclusionTracesPerFrame; ++step)
				{
					const int slot = (startCursor + step) % kMaxChannels;
					nextCursor = (slot + 1) % kMaxChannels;
					if (tracedThisFrame[slot])
						continue;

					ChannelAudioState& st = g_ChannelsState[slot];
					if (!st.isSpatialized.load(std::memory_order_acquire))
						continue;

					const int32_t guid = st.spatialGuid.load(std::memory_order_acquire);
					if (guid == 0)
						continue;

					bool resultValid = false;
					const float targetGain = evaluateChannelTrace(slot, guid, tracesUsed, resultValid);
					if (resultValid)
					{
						st.cachedOcclusionTarget = targetGain;
						st.cachedTargetGuid = guid;
						tracedThisFrame[slot] = true;
					}
					else if (tracesUsed >= kMaxOcclusionTracesPerFrame)
					{
						nextCursor = slot;
						break;
					}
				}
				g_OcclusionCursor = nextCursor;
			}

			for (int slot = 0; slot < kMaxChannels; ++slot)
			{
				ChannelAudioState& st = g_ChannelsState[slot];
				if (!st.isSpatialized.load(std::memory_order_acquire))
					continue;
				const float cur = st.occlusionGain.load(std::memory_order_relaxed);
				const float next = cur + (st.cachedOcclusionTarget - cur) * occAlpha;
				st.occlusionGain.store(next, std::memory_order_relaxed);
			}
		}
		else
		{
			g_HasLastOccTime = false;
			g_HasLastOccTraceTime = false;
		}

#ifdef _DEBUG
		const auto now = std::chrono::steady_clock::now();
		if (std::chrono::duration<double>(now - g_LastLogTime).count() >= 5.0)
		{
			g_LastLogTime = now;
			const uint64_t hrtfC = g_StatHrtfChunks.exchange(0, std::memory_order_relaxed);
			const uint64_t natC = g_StatNativeChunks.exchange(0, std::memory_order_relaxed);
			const uint64_t rays = g_StatOcclusionRays.exchange(0, std::memory_order_relaxed);
			const uint64_t hits = g_StatOccludedHits.exchange(0, std::memory_order_relaxed);
			if (hrtfC > 0 || natC > 0)
			{
				VRLog::Debug("[VRAudio] 5s stats: hrtfChunks=%llu nativeChunks=%llu occlusionRays=%llu occludedHits=%llu",
					static_cast<unsigned long long>(hrtfC),
					static_cast<unsigned long long>(natC),
					static_cast<unsigned long long>(rays),
					static_cast<unsigned long long>(hits));
			}
		}
#endif
	}
}
