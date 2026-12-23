#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <d3d9.h>

#include "vpk_wav_parser.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>

class VR;

namespace InfraRender
{
	class StartupSplashController
	{
	public:
		StartupSplashController() = default;
		~StartupSplashController() { Destroy(); }

		StartupSplashController(const StartupSplashController&) = delete;
		StartupSplashController& operator=(const StartupSplashController&) = delete;

		void Init();
		void Destroy();
		void ReleaseGpuResources() { Destroy(); }

		bool IsActive() const noexcept { return m_Active.load(std::memory_order_acquire); }

		void RenderDirect(
			IDirect3DDevice9*  dev,
			VR*                vr,
			IDirect3DSurface9* leftEyeSurf,
			IDirect3DSurface9* rightEyeSurf,
			uint32_t           renderWidth,
			uint32_t           renderHeight);

	private:
		struct DecodedImage
		{
			uint32_t             w = 0;
			uint32_t             h = 0;
			std::vector<uint8_t> bgra;
		};

		void ReleaseGpuResourcesLocked();

		static constexpr int kSlotLogoInfra   = 12;
		static constexpr int kSlotLogoVr      = 13;
		static constexpr int kSlotFlash       = 14;
		static constexpr int kSplashFileCount = 14;
		static constexpr int kSplashTexCount  = 15;

		std::atomic<bool> m_Active{ false };
		std::atomic<bool> m_LoadStop{ false };
		std::atomic<bool> m_LoadDone{ false };

		std::mutex   m_Mutex;
		std::thread  m_LoaderThread;
		DecodedImage m_DecodedImages[kSplashFileCount];

		VpkWavParser::SplashAudioPlayer m_AudioPlayer;
		std::vector<uint8_t>            m_AmbienceWav;
		std::vector<uint8_t>            m_FocusWav;
		std::vector<uint8_t>            m_SnapWav;
		std::vector<uint8_t>            m_GagWav;

		IDirect3DDevice9*     m_Device = nullptr;
		IDirect3DTexture9*    m_GpuTex[kSplashTexCount] = {};
		IDirect3DStateBlock9* m_StateBlock = nullptr;
		bool m_GpuReady = false;
		bool m_HasAllSixSky = false;
		bool m_HasStereoSky = false;

		using Clock = std::chrono::steady_clock;
		bool              m_ClockStarted = false;
		Clock::time_point m_StartTime{};
		bool              m_Anchored = false;
		float             m_AnchorYaw = 0.0f;
		bool              m_PlayedAmbience = false;
		bool              m_PlayedGag = false;
		bool              m_PlayedFocus = false;
		bool              m_PlayedSnap = false;
		bool              m_FadingOut = false;
		Clock::time_point m_FadeStartTime{};
	};
}
