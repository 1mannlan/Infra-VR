#pragma once

#include "../core/seqlock.h"
#include "../engine/offsets.h"
#include "../sdk/sdk.h"
#include "phonon.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <type_traits>

class Game;

namespace VRCvar
{
	struct RawConVarView;
}

namespace VRAudioInternal
{
	// Verified engine.dll globals & channel_t layout (ImageBase 0x10000000)
	inline constexpr uintptr_t kRvaChannels      = Offsets::EngineRva::Channels;
	inline constexpr uintptr_t kRvaPaintedTime   = Offsets::EngineRva::PaintedTime;
	inline constexpr uintptr_t kRvaSoundOpSystem = Offsets::EngineRva::SoundOpSystem;
	inline constexpr uintptr_t kRvaPaintBuffers  = Offsets::EngineRva::PaintBuffers;
	inline constexpr uintptr_t kRvaAudioDevice   = Offsets::EngineRva::AudioDevice;
	inline constexpr uintptr_t kRvaDemoPlayer    = Offsets::EngineRva::DemoPlayer;
	inline constexpr uintptr_t kRvaUpdateMouth   = Offsets::EngineRva::UpdateMouth;
	inline constexpr uintptr_t kRvaSoundServices = Offsets::EngineRva::SoundServices;

	inline constexpr int       kMaxChannels      = 128;
	inline constexpr uintptr_t kChannelStride    = 0x14Cu;
	inline constexpr int       kMaxMixSamples    = 1020;
	inline constexpr int       kMaxMixTotalSamples = kMaxMixSamples; // Source PAINTBUFFER_SIZE = 1020

	// channel_t field offsets
	inline constexpr uintptr_t kChGuid           = 0x00u;
	inline constexpr uintptr_t kChSfx            = 0x08u;
	inline constexpr uintptr_t kChMixer          = 0x0Cu;
	inline constexpr uintptr_t kChOpStack        = 0x10u;
	inline constexpr uintptr_t kChPitch          = 0xB8u;
	inline constexpr uintptr_t kChOrigin         = 0xE4u;
	inline constexpr uintptr_t kChDistMult       = 0xFCu;
	inline constexpr uintptr_t kChSoundChar      = 0x136u;
	inline constexpr uintptr_t kChFlags0         = 0x148u;
	inline constexpr uintptr_t kChFlags1         = 0x149u;
	// Binary-verified in INFRA engine.dll MIX_MixChannelsToPaintbuffer (+0x02F161..+0x02F1D8):
	// channel_t::flags1 bit 0x40 (channel_t::fromserver) governs both default pauseable
	// (before snd_pause_all override) and S_UpdateMouth invocation.
	inline constexpr uint8_t   kChFlags0_SkipHrtfMask = 0x0Cu;
	inline constexpr uint8_t   kChFlags1_FromServer   = 0x40u;

	// Steam Audio settings
	inline constexpr int       kSampleRate                  = 44100;
	inline constexpr int       kFrameSize                   = 256;
	inline constexpr int       kOutRingSize                 = 2048;
	inline constexpr uint32_t  kOutRingMask                 = static_cast<uint32_t>(kOutRingSize - 1);
	inline constexpr float     kOccludedGain                = 0.58f;
	inline constexpr float     kOcclusionSmoothTauSec       = 0.065f;
	inline constexpr float     kMinOcclusionDist            = 140.0f;
	inline constexpr float     kMaxOcclusionDist            = 3000.0f;
	inline constexpr int       kMaxOcclusionTracesPerFrame  = 16;
	inline constexpr int       kHookCount                   = 7;

#pragma pack(push, 1)
	struct PortableSamplePair
	{
		int32_t left;
		int32_t right;
	};

	struct PaintBuffer
	{
		uint8_t factive;
		uint8_t fsurround;
		uint8_t fsurround_center;
		uint8_t pad03;
		int32_t iflags;
		PortableSamplePair* pbuf;
		uint8_t rest[0x138 - 0x0C];
	};
	static_assert(sizeof(PaintBuffer) == 0x138, "PaintBuffer size mismatch");

	struct CChannelList
	{
		int32_t count;
		int16_t list[128];
		uint8_t quashed[128];
	};
#pragma pack(pop)

	enum class AudioMode : int
	{
		SteamAudio = 0,
		Native     = 1
	};

	// Dynamic phonon.dll C API function pointers
	typedef IPLerror            (IPLCALL* tIplContextCreate)(IPLContextSettings*, IPLContext*);
	typedef void                (IPLCALL* tIplContextRelease)(IPLContext*);
	typedef IPLerror            (IPLCALL* tIplHRTFCreate)(IPLContext, IPLAudioSettings*, IPLHRTFSettings*, IPLHRTF*);
	typedef void                (IPLCALL* tIplHRTFRelease)(IPLHRTF*);
	typedef IPLerror            (IPLCALL* tIplBinauralEffectCreate)(IPLContext, IPLAudioSettings*, IPLBinauralEffectSettings*, IPLBinauralEffect*);
	typedef void                (IPLCALL* tIplBinauralEffectRelease)(IPLBinauralEffect*);
	typedef void                (IPLCALL* tIplBinauralEffectReset)(IPLBinauralEffect);
	typedef IPLAudioEffectState (IPLCALL* tIplBinauralEffectApply)(IPLBinauralEffect, IPLBinauralEffectParams*, IPLAudioBuffer*, IPLAudioBuffer*);

	struct PhononAPI
	{
		HMODULE                   dll             = nullptr;
		tIplContextCreate         contextCreate   = nullptr;
		tIplContextRelease        contextRelease  = nullptr;
		tIplHRTFCreate            hrtfCreate      = nullptr;
		tIplHRTFRelease           hrtfRelease     = nullptr;
		tIplBinauralEffectCreate  binauralCreate  = nullptr;
		tIplBinauralEffectRelease binauralRelease = nullptr;
		tIplBinauralEffectReset   binauralReset   = nullptr;
		tIplBinauralEffectApply   binauralApply   = nullptr;

		bool IsLoaded() const noexcept
		{
			return dll && contextCreate && contextRelease && hrtfCreate && hrtfRelease &&
			       binauralCreate && binauralRelease && binauralReset && binauralApply;
		}
	};

	// Engine function pointer types
	typedef void (__cdecl*    tS_SpatializeChannel)(void* pChannel);
	typedef void (__thiscall* tSpatializeChannelOpStack)(void* thisptr, int nSlot, float* pVolumes, const Vector* pDir, float flMinDistFactor, float flMaxGain);
	typedef void (__thiscall* tSpatializeChannelLegacy)(void* thisptr, int nSlot, int* pVolumes, int masterVol, const Vector* pDir, float gain, float flMinDistFactor, int soundChar);
	typedef void (__cdecl*    tMIX_MixChannelsToPaintbuffer)(CChannelList* pList, int64_t end, int flags, int rate, int rateMax);
	typedef void (__thiscall* tMixMono)(void* thisptr, void* pChannel, const void* pData, int outputOffset, int inputOffset, int rateScaleFix, int outCount, int timecompress);
	typedef bool (__cdecl*    tMIX_ScaleChannelVolume)(PaintBuffer* pb, void* pChannel, int32_t* pVolume, int iChans);
	typedef void (__cdecl*    tS_FreeChannel)(void* pChannel);
	typedef void (__thiscall* tCSosOpStack_Execute)(void* thisptr, int mode, void* pChannel, void* pSoundOpSystem);
	typedef void (__cdecl*    tS_UpdateMouth)(void* pChannel, void* pSource, int count);

	struct ChannelAudioState
	{
		// Audio-thread only state
		int32_t lastGuid = 0;
		uint32_t lastEpoch = 0u;
		bool wasAudible = false;
		float lpfState = 0.0f;
		float cachedLpfOccFrac = -1.0f;
		float cachedLpfAlpha = 0.0f;
		float inFifo[kFrameSize]{};
		int inCount = 0;
		float outL[kOutRingSize]{};
		float outR[kOutRingSize]{};
		uint32_t outRead = 0u;
		uint32_t outWrite = 0u;

		// Pre-allocated in Init(), destroyed in Shutdown().
		IPLBinauralEffect effect = nullptr;

		// Lock-free shared atomics between audio & main threads
		std::atomic<bool> isSpatialized{ false };
		std::atomic<int32_t> spatialGuid{ 0 };
		std::atomic<float> occlusionGain{ 1.0f };

		// Main-thread only occlusion cache
		float cachedOcclusionTarget = 1.0f;
		int32_t cachedTargetGuid = 0;
	};

	struct ListenerPosePod
	{
		uint8_t valid = 0u;
		uint8_t pad[3]{};
		float origin[3]{ 0.0f, 0.0f, 0.0f };
		float forward[3]{ 1.0f, 0.0f, 0.0f };
		float right[3]{ 0.0f, -1.0f, 0.0f };
		float up[3]{ 0.0f, 0.0f, 1.0f };
	};
	static_assert(std::is_trivially_copyable_v<ListenerPosePod>, "ListenerPosePod must be POD");

	struct ChannelOriginPod
	{
		int32_t guid = 0;
		float x = 0.0f;
		float y = 0.0f;
		float z = 0.0f;
	};
	static_assert(std::is_trivially_copyable_v<ChannelOriginPod>, "ChannelOriginPod must be POD");

	struct ChannelMetaPod
	{
		int32_t guid = 0;
		float dirX = 1.0f;
		float dirY = 0.0f;
		float dirZ = 0.0f;
		float minDistFactor = 0.0f;
		uint8_t valid = 0u;
		uint8_t pad[3]{};
	};
	static_assert(std::is_trivially_copyable_v<ChannelMetaPod>, "ChannelMetaPod must be POD");

	// Shared state defined in vr_audio.cpp
	extern std::mutex g_StateMutex;
	extern std::atomic<bool> g_Initialized;
	extern std::atomic<bool> g_HooksInstalled;
	extern std::atomic<bool> g_AnyAudioHookCreated;
	extern std::atomic<bool> g_ShuttingDown;
	extern std::atomic<int>  g_AudioHooksInFlight;
	extern std::atomic<uint32_t> g_AudioModeEpoch;
	extern Game* g_GamePtr;
	extern uintptr_t g_EngineBase;

	extern std::atomic<VRCvar::RawConVarView*> g_CvarHostTimescale;
	extern std::atomic<VRCvar::RawConVarView*> g_CvarSndPauseAll;
	extern std::atomic<VRCvar::RawConVarView*> g_CvarDspEnhanceStereo;

	extern std::atomic<AudioMode> g_ConfiguredMode;
	extern std::atomic<bool>      g_OcclusionEnabled;
	extern std::atomic<float>     g_RoomSendScale;
	extern std::atomic<float>     g_PublishedTimescale;
	extern std::atomic<int>       g_PublishedSndPauseAll;
	extern std::atomic<bool>      g_PublishedGamePaused;
	extern std::atomic<bool>      g_PhononReady;

	extern PhononAPI        g_Phonon;
	extern IPLContext       g_IplContext;
	extern IPLHRTF          g_IplHrtf;
	extern IPLAudioSettings g_IplAudioSettings;

	extern std::array<ChannelAudioState, kMaxChannels>              g_ChannelsState;
	extern std::array<SeqlockSlot<ChannelOriginPod>, kMaxChannels>  g_ChannelOriginSlots;
	extern std::array<SeqlockSlot<ChannelMetaPod>, kMaxChannels>    g_ChannelMetaSlots;
	extern SeqlockSlot<ListenerPosePod>                             g_ListenerPoseSlot;

	extern tMIX_ScaleChannelVolume     g_FnScaleChannelVolume;
	extern tS_FreeChannel              g_FnFreeChannel;
	extern tCSosOpStack_Execute        g_FnSosOpStackExecute;
	extern std::atomic<tS_UpdateMouth> g_FnUpdateMouth;

#ifdef _DEBUG
	extern std::atomic<uint64_t> g_StatHrtfChunks;
	extern std::atomic<uint64_t> g_StatNativeChunks;
	extern std::atomic<uint64_t> g_StatOcclusionRays;
	extern std::atomic<uint64_t> g_StatOccludedHits;
#endif

	// Channel & engine helpers
	inline uint8_t* GetChannelPtr(int slot) noexcept
	{
		return reinterpret_cast<uint8_t*>(g_EngineBase + kRvaChannels + static_cast<uintptr_t>(slot) * kChannelStride);
	}

	inline int ChannelPtrToSlot(const void* pChannel) noexcept
	{
		if (!g_EngineBase || !pChannel)
			return -1;
		const uintptr_t base = g_EngineBase + kRvaChannels;
		const uintptr_t addr = reinterpret_cast<uintptr_t>(pChannel);
		if (addr < base)
			return -1;
		const uintptr_t diff = addr - base;
		if (diff % kChannelStride != 0u)
			return -1;
		const int slot = static_cast<int>(diff / kChannelStride);
		return (slot >= 0 && slot < kMaxChannels) ? slot : -1;
	}

	bool  IsChannelStereo(const void* pChannel);
	float GetHostTimescale();
	int   GetSndPauseAll() noexcept;
	bool  IsSoundEnginePaused(Game* game);

	// Steam Audio phonon management (audio_phonon.cpp)
	void ResetChannelFifo(ChannelAudioState& st, int32_t newGuid, uint32_t epoch);
	void ReleasePhononResourcesUnlocked();
	bool LoadPhononLibrary();
	bool ProcessChannelBinaural(
		ChannelAudioState& st,
		int32_t            guid,
		const float*       monoIn,
		int                sampleCount,
		const IPLVector3&  dirLocal,
		float              spatialBlend,
		float*             outLeft,
		float*             outRight);

	// Engine audio hook batch management (audio_hooks.cpp)
	bool CreateAndEnableAudioHooksUnlocked(Game* game);
	bool DisableAudioHooksUnlocked();
	bool DrainAudioHooksInFlight(int maxWaitMs);
	bool RemoveAudioHooksUnlocked();
}
