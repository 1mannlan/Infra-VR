#include "vr_camera_flash.h"

#include "../core/vr_math.h"
#include "../engine/cvar.h"
#include "../engine/game.h"
#include "../engine/offsets.h"
#include "../engine/sigscanner.h"
#include "../engine/source_materials.h"
#include "../render/screen_quad.h"
#include "../sdk/sdk.h"
#include "../sdk/trace.h"
#include "../vr/vr_session.h"
#include "vr_grab.h"
#include "../hands/vr_hands.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace
{
	constexpr float kDeg2Rad = VRMath::kDegToRad;

	// Xenon flash burst envelope timings (milliseconds)
	constexpr float kFlashPlateauMs = 45.0f;
	constexpr float kFlashTotalDurationMs = 160.0f;
	constexpr float kFlashDecaySteepness = 5.0f;

	// Retinal whiteout afterimage decay time constant (reaches 0 cleanly around ~1.1..1.2s)
	constexpr float kAfterimageTauSec = 0.42f;
	constexpr float kAfterimageTailDrainPerSec = 0.045f;

	// MASK_OPAQUE = CONTENTS_SOLID | CONTENTS_MOVEABLE | CONTENTS_OPAQUE (0x80):
	// opaque walls, static props, and closed doors block camera flash glare, while transparent glass allows it.
	constexpr unsigned int kMaskOpaqueFlash = CONTENTS_SOLID | CONTENTS_MOVEABLE | 0x80u;

	constexpr uintptr_t kGpGlobalsOffCurtime = 0x0Cu;

	constexpr const char* const kFlashConVarNames[] = {
		"infra_camera_flash_time",
		"infra_camera_flash",
		"infra_camera_flashlight_distance",
		"infra_camera_flashlight_fov",
		"infra_camera_flashlight_r",
		"infra_camera_flashlight_g",
		"infra_camera_flashlight_b",
		"infra_camera_flashlight_quadratic_attenuation",
		"infra_camera_flashlight_linear_attenuation",
		"infra_camera_flashlight_volumetric",
		"infra_camera_flashlight_volumetric_intensity",
	};
	constexpr int kNumFlashConVars = static_cast<int>(sizeof(kFlashConVarNames) / sizeof(kFlashConVarNames[0]));

	struct SavedConVarSlot
	{
		VRCvar::RawConVarView* var = nullptr;
		bool    captured = false;
		float   origFloat = 0.0f;
		int32_t origInt = 0;
	};

	// Verified Source Engine dlight_t layout (0x44 bytes in INFRA engine.dll CL_AllocDlight)
	struct ColorRGBExp32
	{
		uint8_t r;
		uint8_t g;
		uint8_t b;
		int8_t  exponent;
	};
	static_assert(sizeof(ColorRGBExp32) == 4);

	struct dlight_t
	{
		int flags;            // +0x00
		Vector origin;        // +0x04
		float radius;         // +0x10
		ColorRGBExp32 color;  // +0x14
		float die;            // +0x18
		float decay;          // +0x1C
		float minlight;       // +0x20
		int key;              // +0x24
		int style;            // +0x28
		Vector m_Direction;   // +0x2C
		float m_InnerAngle;   // +0x38
		float m_OuterAngle;   // +0x3C
		uint8_t pad_0040[4];  // +0x40 (engine.dll stride is 0x44)
	};
	static_assert(sizeof(dlight_t) == 0x44);

	struct FlashState
	{
		bool hasEvaluatedShouldFlash = false;
		bool lastEvaluatedShouldFlash = false;
		void* lastEvalCameraThis = nullptr;
		std::chrono::steady_clock::time_point lastEvalTime{};

		bool pendingAutoBurst = false;
		std::chrono::steady_clock::time_point pendingAutoTime{};

		bool flashActive = false;
		std::chrono::steady_clock::time_point flashStartTime{};
		float currentIntensity = 0.0f;
		bool frameActive = false;
		float frameIntensity = 0.0f;

		float retinalAfterimage = 0.0f;
		bool hasPrevFrameTime = false;
		std::chrono::steady_clock::time_point prevFrameTime{};

		bool hasCachedEmitterPose = false;
		Vector cachedFlashPos{ 0.0f, 0.0f, 0.0f };
		Vector cachedFlashNormal{ 1.0f, 0.0f, 0.0f };

		bool conVarsSaved = false;
		bool conVarsModified = false;
		SavedConVarSlot savedConVars[kNumFlashConVars]{};
	};

	std::mutex         g_FlashMutex;
	FlashState         g_State;
	PinnedMaterialSlot g_CameraGlowMatSlot;
	PinnedMaterialSlot g_FallbackGlowMatSlot;
	std::atomic<void*> g_CachedEffectsInterface{ nullptr };

	inline Vector NormalizeVec(const Vector& v, const Vector& fallback)
	{
		return VRMath::NormalizeSafe(v, fallback);
	}

	float EvaluateXenonEnvelopeMs(float elapsedMs)
	{
		if (elapsedMs < 0.0f || elapsedMs >= kFlashTotalDurationMs)
			return 0.0f;
		if (elapsedMs <= kFlashPlateauMs)
			return 1.0f;

		const float u = (elapsedMs - kFlashPlateauMs) / (kFlashTotalDurationMs - kFlashPlateauMs);
		const float expEnd = std::exp(-kFlashDecaySteepness);
		const float val = (std::exp(-kFlashDecaySteepness * u) - expEnd) / (1.0f - expEnd);
		return VRMath::ClampF(val, 0.0f, 1.0f);
	}

	bool ReadClientCurtime(uintptr_t baseClient, float& outCurtime)
	{
		if (!SigScanner::IsWithinModuleRange(baseClient, Offsets::ClientRva::GlobalVars, sizeof(uintptr_t)))
			return false;
		const uintptr_t pGlobals = *reinterpret_cast<const uintptr_t*>(baseClient + Offsets::ClientRva::GlobalVars);
		if (!SigScanner::IsReadableMemoryRange(reinterpret_cast<const void*>(pGlobals), kGpGlobalsOffCurtime + sizeof(float)))
			return false;
		const float t = *reinterpret_cast<const float*>(pGlobals + kGpGlobalsOffCurtime);
		if (!std::isfinite(t))
			return false;
		outCurtime = t;
		return true;
	}

	void SaveConVarSlotsLocked()
	{
		if (g_State.conVarsSaved)
			return;

		g_State.conVarsSaved = true;
		g_State.conVarsModified = false;
		for (int i = 0; i < kNumFlashConVars; ++i)
		{
			SavedConVarSlot& slot = g_State.savedConVars[i];
			slot = SavedConVarSlot{};
			slot.var = VRCvar::FindVar(kFlashConVarNames[i]);
			if (slot.var)
			{
				const VRCvar::RawConVarView* root = slot.var->pParent ? slot.var->pParent : slot.var;
				slot.origFloat = root->fValue;
				slot.origInt   = root->nValue;
				slot.captured  = true;
			}
		}
	}

	void ApplyFlashConVarsLocked(float intensity)
	{
		SaveConVarSlotsLocked();
		if (!g_State.conVarsSaved)
			return;

		const float clamped = VRMath::ClampF(intensity, 0.0f, 1.0f);
		auto setF = [&](int idx, float v) {
			if (g_State.savedConVars[idx].var)
				VRCvar::WriteRawFloat(g_State.savedConVars[idx].var, v);
		};
		auto setI = [&](int idx, int v) {
			if (g_State.savedConVars[idx].var)
				VRCvar::WriteRawInt(g_State.savedConVars[idx].var, v);
		};

		setF(0, 0.16f);             // infra_camera_flash_time
		setI(1, 1);                 // infra_camera_flash
		setF(2, 1400.0f);           // infra_camera_flashlight_distance
		setF(3, 135.0f);            // infra_camera_flashlight_fov
		setF(4, 5.0f * clamped);    // infra_camera_flashlight_r
		setF(5, 5.2f * clamped);    // infra_camera_flashlight_g
		setF(6, 5.8f * clamped);    // infra_camera_flashlight_b
		setF(7, 1200.0f);           // infra_camera_flashlight_quadratic_attenuation
		setF(8, 12.0f);             // infra_camera_flashlight_linear_attenuation
		setI(9, 1);                 // infra_camera_flashlight_volumetric
		setF(10, 0.90f * clamped);  // infra_camera_flashlight_volumetric_intensity

		g_State.conVarsModified = true;
	}

	void RestoreFlashConVarsLocked()
	{
		if (!g_State.conVarsSaved || !g_State.conVarsModified)
		{
			g_State.conVarsSaved = false;
			g_State.conVarsModified = false;
			return;
		}

		if (VRCvar::IsAvailable())
		{
			for (int i = 0; i < kNumFlashConVars; ++i)
			{
				const SavedConVarSlot& slot = g_State.savedConVars[i];
				if (slot.captured && slot.var)
					VRCvar::WriteRawFloatAndInt(slot.var, slot.origFloat, slot.origInt);
			}
		}

		g_State.conVarsModified = false;
		g_State.conVarsSaved = false;
	}

	void RefreshCachedEmitterPoseLocked(VR* vr)
	{
		const VRHands::ViewModelLensInfo lens = VRHands::GetViewModelLensSnapshot();
		if (vr && !vr->m_RightHandEmpty && !vr->m_PhoneEquipped &&
		    lens.cameraUpdated &&
		    VRMath::IsFiniteVec(lens.camFlashPos) &&
		    VRMath::IsFiniteVec(lens.camFlashNormal))
		{
			g_State.cachedFlashPos = lens.camFlashPos;
			g_State.cachedFlashNormal = NormalizeVec(
				lens.camFlashNormal,
				g_State.cachedFlashNormal);
			g_State.hasCachedEmitterPose = true;
		}
	}

	void ResolveFlashEmitterPose(VR* vr, Vector& outPos, Vector& outNormal)
	{
		{
			std::lock_guard<std::mutex> lock(g_FlashMutex);
			RefreshCachedEmitterPoseLocked(vr);
			const VRHands::ViewModelLensInfo lens = VRHands::GetViewModelLensSnapshot();
			if (vr && !vr->m_RightHandEmpty && !vr->m_PhoneEquipped &&
			    lens.cameraUpdated &&
			    VRMath::IsFiniteVec(lens.camFlashPos))
			{
				outPos = lens.camFlashPos;
				outNormal = NormalizeVec(lens.camFlashNormal, g_State.cachedFlashNormal);
				return;
			}
			if (g_State.hasCachedEmitterPose)
			{
				outPos = g_State.cachedFlashPos;
				outNormal = g_State.cachedFlashNormal;
				return;
			}
		}

		if (vr)
		{
			Vector handPos{}, fwd{}, right{}, up{};
			QAngle handAng{};
			VRGrab::GetGimbalFreeControllerBasis(vr, vr->m_LeftHanded, vr->m_SetupOrigin, handPos, fwd, right, up, handAng);
			outNormal = NormalizeVec(fwd, Vector(1.0f, 0.0f, 0.0f));
			outPos = handPos + outNormal * 2.0f + up * 1.0f;
			return;
		}

		outPos = Vector(0.0f, 0.0f, 0.0f);
		outNormal = Vector(1.0f, 0.0f, 0.0f);
	}

	void ApplyFlashDlightState(bool spawn, const Vector& flashPos, const Vector& flashNormal)
	{
		Game* game = Game::Get();
		if (!game || !game->m_BaseClient)
			return;

		float curtime = 0.0f;
		if (!ReadClientCurtime(game->m_BaseClient, curtime))
			return;

		void* effectsIf = g_CachedEffectsInterface.load(std::memory_order_acquire);
		if (!effectsIf && spawn)
		{
			effectsIf = game->GetInterface("engine.dll", "VEngineEffects001");
			if (effectsIf)
				g_CachedEffectsInterface.store(effectsIf, std::memory_order_release);
		}
		using tCL_AllocDlight = dlight_t* (__thiscall*)(void* thisptr, int key);
		auto fnAllocDlight = SigScanner::ResolveVtableFn<tCL_AllocDlight>(effectsIf, 4u, 4u);
		if (!fnAllocDlight)
			return;

		constexpr int kFlashDlightKey = -1001;
		dlight_t* dl = fnAllocDlight(effectsIf, kFlashDlightKey);
		if (!dl)
			return;

		dl->flags = 0;
		dl->key = kFlashDlightKey;
		if (spawn)
		{
			dl->origin = flashPos + flashNormal * 4.0f;
			dl->radius = 520.0f;
			dl->color.r = 255;
			dl->color.g = 248;
			dl->color.b = 240;
			dl->color.exponent = 10;
			dl->die = curtime + 0.160f;
			dl->decay = 3250.0f;
			dl->minlight = 0.0f;
			dl->style = 0;
			dl->m_Direction = Vector(0.0f, 0.0f, 0.0f);
			dl->m_InnerAngle = 0.0f;
			dl->m_OuterAngle = 0.0f;
		}
		else
		{
			dl->radius = 0.0f;
			dl->color.r = 0;
			dl->color.g = 0;
			dl->color.b = 0;
			dl->color.exponent = 0;
			dl->die = curtime - 0.1f;
			dl->decay = 0.0f;
			dl->minlight = 0.0f;
		}
	}

	void SpawnFlashDlight(const Vector& flashPos, const Vector& flashNormal)
	{
		ApplyFlashDlightState(true, flashPos, flashNormal);
	}

	void KillFlashDlight()
	{
		ApplyFlashDlightState(false, Vector(0.0f, 0.0f, 0.0f), Vector(1.0f, 0.0f, 0.0f));
	}

	void TriggerFlashBurstNow(VR* vr, const std::chrono::steady_clock::time_point& now)
	{
		Vector flashPos{}, flashNormal{};
		ResolveFlashEmitterPose(vr, flashPos, flashNormal);

		{
			std::lock_guard<std::mutex> lock(g_FlashMutex);
			g_State.pendingAutoBurst = false;
			g_State.flashActive = true;
			g_State.flashStartTime = now;
			g_State.currentIntensity = 1.0f;
			g_State.frameActive = true;
			g_State.frameIntensity = 1.0f;
			g_State.cachedFlashPos = flashPos;
			g_State.cachedFlashNormal = flashNormal;
			g_State.hasCachedEmitterPose = true;

			ApplyFlashConVarsLocked(1.0f);
		}

		SpawnFlashDlight(flashPos, flashNormal);
		if (vr)
			vr->TriggerHapticPulseOnHand(vr->m_LeftHanded, 900, 0.72f);
	}

	class CTraceFilterOpaqueFlash final : public CTraceFilter
	{
	public:
		explicit CTraceFilterOpaqueFlash(IHandleEntity* localPlayer)
			: CTraceFilter(localPlayer, 0)
			, m_LocalPlayer(localPlayer)
		{
		}

		bool ShouldHitEntity(IHandleEntity* pEntity, int /*contentsMask*/) override
		{
			if (!pEntity || (m_LocalPlayer && pEntity == m_LocalPlayer))
				return false;

			using tNoArgPtrFn = void* (__thiscall*)(void*);
			using tEntityFlagFn = bool(__thiscall*)(void*);

			auto fnGetBaseEntity = SigScanner::ResolveVtableFn<tNoArgPtrFn>(pEntity, 7u, 4u);
			if (!fnGetBaseEntity)
				return true;
			void* baseEnt = fnGetBaseEntity(pEntity);
			if (!baseEnt)
				return true; // Static props / world brushes block opaque flash glare.
			if (m_LocalPlayer && baseEnt == m_LocalPlayer)
				return false;

			auto fnIsPlayer = SigScanner::ResolveVtableFn<tEntityFlagFn>(baseEnt, 149u, 4u);
			auto fnIsNPC    = SigScanner::ResolveVtableFn<tEntityFlagFn>(baseEnt, 152u, 4u);
			if ((fnIsPlayer && fnIsPlayer(baseEnt)) || (fnIsNPC && fnIsNPC(baseEnt)))
				return false;

			auto fnGetClientNetworkable = SigScanner::ResolveVtableFn<tNoArgPtrFn>(pEntity, 4u, 4u);
			void* pNet = fnGetClientNetworkable ? fnGetClientNetworkable(pEntity) : nullptr;
			auto fnGetClientClass = SigScanner::ResolveVtableFn<tNoArgPtrFn>(pNet, 2u, 4u);
			void* pClientClass = fnGetClientClass ? fnGetClientClass(pNet) : nullptr;
			if (pClientClass && SigScanner::IsReadableMemoryRange(pClientClass, 0x10u))
			{
				const char* netName = *reinterpret_cast<const char* const*>(reinterpret_cast<const char*>(pClientClass) + 0x08);
				if (netName && SigScanner::IsReadableMemoryRange(netName, 1u) &&
				    (_stricmp(netName, "CBaseViewModel") == 0 ||
				     _stricmp(netName, "CPredictedViewModel") == 0 ||
				     _stricmp(netName, "CINFRACamera") == 0 ||
				     _stricmp(netName, "CINFRA_ViewModel") == 0 ||
				     _stricmp(netName, "CINFRAHands") == 0 ||
				     _stricmp(netName, "CINFRAPhone") == 0))
				{
					return false;
				}
			}
			return true;
		}

		TraceType GetTraceType() const override { return TraceType::TRACE_EVERYTHING; }

	private:
		IHandleEntity* m_LocalPlayer = nullptr;
	};

	bool HasFlashLineOfSight(const Vector& eyeOrigin, const Vector& flashPos)
	{
		Game* game = Game::Get();
		if (!game || !game->m_EngineTrace)
			return true;

		const Vector delta = flashPos - eyeOrigin;
		const float dist = VectorLength(delta);
		if (dist < 0.5f)
			return true;

		IHandleEntity* localPlayer = nullptr;
		if (game->m_EngineClient)
		{
			const int localIdx = game->m_EngineClient->GetLocalPlayer();
			if (localIdx > 0)
				localPlayer = reinterpret_cast<IHandleEntity*>(game->GetClientEntity(localIdx));
		}

		// Opaque trace hitting walls, closed doors, and static props; startsolid/allsolid returns false
		// (dist < 0.5f is already handled above, so startsolid at >= 0.5u means head or emitter is embedded in solid geometry).
		CTraceFilterOpaqueFlash filter(localPlayer);
		CGameTrace tr;
		Ray_t ray;
		ray.Init(eyeOrigin, flashPos);
		game->m_EngineTrace->TraceRay(ray, kMaskOpaqueFlash, &filter, &tr);

		if (tr.allsolid || tr.startsolid)
			return false;
		return (1.0f - tr.fraction) * dist <= 0.5f;
	}
}

namespace VRCameraFlash
{
	bool EvaluateShouldFlash(void* cameraThis, bool origShouldFlash)
	{
		Game* game = Game::Get();
		VR* vr = game ? game->m_VR : nullptr;
		if (!vr || !vr->m_IsVREnabled)
			return origShouldFlash;

		bool shouldFlash = origShouldFlash;
		switch (vr->m_CameraFlashMode)
		{
		case VR::CameraFlashMode::Off:
			shouldFlash = false;
			break;
		case VR::CameraFlashMode::On:
			shouldFlash = true;
			break;
		case VR::CameraFlashMode::Auto:
		default:
			shouldFlash = origShouldFlash;
			break;
		}

		const auto now = std::chrono::steady_clock::now();
		bool triggerPendingBurst = false;
		{
			std::lock_guard<std::mutex> lock(g_FlashMutex);
			g_State.hasEvaluatedShouldFlash = true;
			g_State.lastEvaluatedShouldFlash = shouldFlash;
			g_State.lastEvalCameraThis = cameraThis;
			g_State.lastEvalTime = now;

			if (g_State.pendingAutoBurst)
			{
				const float pendingAgeMs = std::chrono::duration<float, std::milli>(now - g_State.pendingAutoTime).count();
				g_State.pendingAutoBurst = false;
				if (pendingAgeMs <= 250.0f && shouldFlash)
					triggerPendingBurst = true;
			}
		}

		if (triggerPendingBurst)
			TriggerFlashBurstNow(vr, now);

		return shouldFlash;
	}

	void OnPhotoTaken(void* cameraThis)
	{
		Game* game = Game::Get();
		VR* vr = game ? game->m_VR : nullptr;
		if (!vr || !vr->m_IsVREnabled)
			return;

		if (vr->m_CameraFlashMode == VR::CameraFlashMode::Off)
		{
			std::lock_guard<std::mutex> lock(g_FlashMutex);
			g_State.pendingAutoBurst = false;
			return;
		}

		const auto now = std::chrono::steady_clock::now();
		if (vr->m_CameraFlashMode == VR::CameraFlashMode::On)
		{
			TriggerFlashBurstNow(vr, now);
			return;
		}

		bool fireNow = false;
		{
			std::lock_guard<std::mutex> lock(g_FlashMutex);
			if (g_State.hasEvaluatedShouldFlash && g_State.lastEvalCameraThis == cameraThis)
			{
				const float evalAgeMs = std::chrono::duration<float, std::milli>(now - g_State.lastEvalTime).count();
				if (evalAgeMs <= 60.0f)
				{
					g_State.pendingAutoBurst = false;
					if (!g_State.lastEvaluatedShouldFlash)
						return;
					fireNow = true;
				}
			}
			if (!fireNow)
			{
				g_State.pendingAutoBurst = true;
				g_State.pendingAutoTime = now;
			}
		}

		if (fireNow)
			TriggerFlashBurstNow(vr, now);
	}

	bool GetProjectedLightOverride(Vector& outPos, Vector& outForward, float& outIntensity)
	{
		Game* game = Game::Get();
		VR* vr = game ? game->m_VR : nullptr;
		if (!vr || !vr->m_IsVREnabled || vr->m_RightHandEmpty || vr->m_PhoneEquipped)
			return false;

		const auto now = std::chrono::steady_clock::now();
		float intensity = 0.0f;
		{
			std::lock_guard<std::mutex> lock(g_FlashMutex);
			if (g_State.flashActive)
			{
				const float elapsedMs = std::chrono::duration<float, std::milli>(now - g_State.flashStartTime).count();
				intensity = EvaluateXenonEnvelopeMs(elapsedMs);
			}
		}

		if (intensity <= 0.001f)
			return false;

		Vector flashPos{}, flashNormal{};
		ResolveFlashEmitterPose(vr, flashPos, flashNormal);
		outForward = NormalizeVec(flashNormal, Vector(1.0f, 0.0f, 0.0f));
		outPos = flashPos + outForward * 1.5f;
		outIntensity = intensity;
		return true;
	}

	void UpdateFrame(const Vector& eyeOrigin, const QAngle& eyeAngles)
	{
		Game* game = Game::Get();
		VR* vr = game ? game->m_VR : nullptr;
		const bool inActiveGameplay = vr && vr->m_IsVREnabled && game && game->m_EngineClient &&
			game->m_EngineClient->IsInGame() &&
			!game->m_EngineClient->IsLevelMainMenuBackground() &&
			!vr->m_In3DViewControlMenu;

		if (!inActiveGameplay)
		{
			Reset();
			return;
		}

		const auto now = std::chrono::steady_clock::now();
		const bool cameraHolstered = vr->m_RightHandEmpty || vr->m_PhoneEquipped;

		bool triggerFallbackBurst = false;
		bool stopDlightOnHolster = false;
		{
			std::lock_guard<std::mutex> lock(g_FlashMutex);
			if (cameraHolstered)
			{
				// Immediately stop active emitter/dlight/ConVars when holstering camera while letting retinalAfterimage decay.
				stopDlightOnHolster = g_State.flashActive;
				g_State.pendingAutoBurst = false;
				g_State.flashActive = false;
				g_State.currentIntensity = 0.0f;
				g_State.frameActive = false;
				g_State.frameIntensity = 0.0f;
				RestoreFlashConVarsLocked();
			}
			else
			{
				RefreshCachedEmitterPoseLocked(vr);
				if (g_State.pendingAutoBurst)
				{
					if (vr->m_CameraFlashMode == VR::CameraFlashMode::Off)
					{
						g_State.pendingAutoBurst = false;
					}
					else
					{
						const float pendingAgeMs = std::chrono::duration<float, std::milli>(now - g_State.pendingAutoTime).count();
						if (pendingAgeMs >= 90.0f)
						{
							g_State.pendingAutoBurst = false;
							const bool evalForThisShot = g_State.hasEvaluatedShouldFlash &&
								(g_State.lastEvalTime + std::chrono::milliseconds(60) >= g_State.pendingAutoTime);
							const float evalAgeMs = g_State.hasEvaluatedShouldFlash
								? std::chrono::duration<float, std::milli>(now - g_State.lastEvalTime).count()
								: 1e9f;
							if (evalForThisShot && evalAgeMs <= 250.0f && g_State.lastEvaluatedShouldFlash)
								triggerFallbackBurst = true;
						}
					}
				}
			}
		}
		if (stopDlightOnHolster)
			KillFlashDlight();
		if (triggerFallbackBurst)
			TriggerFlashBurstNow(vr, now);

		float dtSec = 1.0f / 90.0f;
		bool activeNow = false;
		bool stopDlightOnExpire = false;
		float intensityNow = 0.0f;
		{
			std::lock_guard<std::mutex> lock(g_FlashMutex);
			if (g_State.hasPrevFrameTime)
			{
				const float rawDt = std::chrono::duration<float>(now - g_State.prevFrameTime).count();
				dtSec = VRMath::ClampF(rawDt, 0.0005f, 0.05f);
			}
			g_State.prevFrameTime = now;
			g_State.hasPrevFrameTime = true;

			if (g_State.flashActive)
			{
				const float elapsedMs = std::chrono::duration<float, std::milli>(now - g_State.flashStartTime).count();
				intensityNow = EvaluateXenonEnvelopeMs(elapsedMs);
				g_State.currentIntensity = intensityNow;
				if (intensityNow > 0.001f)
				{
					activeNow = true;
					g_State.frameActive = true;
					g_State.frameIntensity = intensityNow;
					ApplyFlashConVarsLocked(intensityNow);
				}
				else
				{
					g_State.flashActive = false;
					g_State.currentIntensity = 0.0f;
					g_State.frameActive = false;
					g_State.frameIntensity = 0.0f;
					RestoreFlashConVarsLocked();
					stopDlightOnExpire = true;
				}
			}
			else
			{
				g_State.frameActive = false;
				g_State.frameIntensity = 0.0f;
				if (g_State.conVarsModified)
					RestoreFlashConVarsLocked();
			}

			if (vr->m_CameraFlashBlindingStrength <= 0.001f)
			{
				g_State.retinalAfterimage = 0.0f;
			}
			else if (g_State.retinalAfterimage > 0.0f)
			{
				const float decayed = g_State.retinalAfterimage * std::exp(-dtSec / kAfterimageTauSec) - kAfterimageTailDrainPerSec * dtSec;
				g_State.retinalAfterimage = (decayed > 0.001f) ? decayed : 0.0f;
			}
		}
		if (stopDlightOnExpire)
			KillFlashDlight();

		if (activeNow && vr->m_CameraFlashBlindingStrength > 0.001f)
		{
			Vector flashPos{}, flashNormal{};
			ResolveFlashEmitterPose(vr, flashPos, flashNormal);

			Vector eyeFwd{}, eyeRight{}, eyeUp{};
			QAngle::AngleVectors(eyeAngles, &eyeFwd, &eyeRight, &eyeUp);
			eyeFwd = NormalizeVec(eyeFwd, Vector(1.0f, 0.0f, 0.0f));

			const Vector leftEye  = vr->GetViewOriginLeft(vr->m_SetupOrigin);
			const Vector rightEye = vr->GetViewOriginRight(vr->m_SetupOrigin);
			const float strength  = vr->m_CameraFlashBlindingStrength;

			auto evalEye = [&](const Vector& org) -> float {
				const Vector toFlash = flashPos - org;
				const float dist = VectorLength(toFlash);
				if (!std::isfinite(dist) || dist < 0.0f || dist > kMaxBlindDistUnits)
					return 0.0f;
				const Vector dirToFlash = (dist > 0.001f) ? (toFlash * (1.0f / dist)) : eyeFwd;
				const float facingEye = VRMath::Dot3(flashNormal, -dirToFlash);
				const float lookingAt = VRMath::Dot3(eyeFwd, dirToFlash);
				const bool los = (facingEye > 0.10f && lookingAt > -0.15f) ? HasFlashLineOfSight(org, flashPos) : false;
				return EvaluateSafetyExposure(intensityNow, dist, facingEye, lookingAt, strength, los, true);
			};

			float maxExposure = evalEye(eyeOrigin);
			maxExposure = std::max(maxExposure, evalEye(leftEye));
			maxExposure = std::max(maxExposure, evalEye(rightEye));

			if (maxExposure > 0.001f)
			{
				std::lock_guard<std::mutex> lock(g_FlashMutex);
				g_State.retinalAfterimage = std::max(g_State.retinalAfterimage, maxExposure);
			}
		}
	}

	bool IsFlashActive()
	{
		Game* game = Game::Get();
		VR* vr = game ? game->m_VR : nullptr;
		if (!vr || !vr->m_IsVREnabled)
			return false;

		const auto now = std::chrono::steady_clock::now();
		std::lock_guard<std::mutex> lock(g_FlashMutex);
		if (!g_State.flashActive)
			return false;
		const float elapsedMs = std::chrono::duration<float, std::milli>(now - g_State.flashStartTime).count();
		return EvaluateXenonEnvelopeMs(elapsedMs) > 0.001f;
	}

	float GetScreenWhiteoutOverride()
	{
		Game* game = Game::Get();
		VR* vr = game ? game->m_VR : nullptr;
		if (!vr || !vr->m_IsVREnabled || vr->m_CameraFlashBlindingStrength <= 0.001f)
			return 0.0f;

		std::lock_guard<std::mutex> lock(g_FlashMutex);
		return VRMath::ClampF(g_State.retinalAfterimage, 0.0f, 1.0f);
	}

	void DrawCameraFlashGlare(const CViewSetup& eyeView, ITexture* eyeTexture)
	{
		Game* game = Game::Get();
		VR* vr = game ? game->m_VR : nullptr;
		if (!vr || !vr->m_IsVREnabled || !game || !game->m_MaterialSystem || !eyeTexture)
			return;

		// Respect CameraFlashBlindingStrength=0.0 completely (zero glare/white passes drawn).
		const float blindingStrength = VRMath::ClampF(vr->m_CameraFlashBlindingStrength, 0.0f, 2.0f);
		if (blindingStrength <= 0.001f)
			return;

		// Read frame-latched intensity once per VR frame so both eyes render identically.
		float intensity = 0.0f;
		{
			std::lock_guard<std::mutex> lock(g_FlashMutex);
			if (!g_State.frameActive)
				return;
			intensity = g_State.frameIntensity;
		}
		if (!std::isfinite(intensity) || intensity <= 0.001f)
			return;

		Vector flashPos{}, flashNormal{};
		ResolveFlashEmitterPose(vr, flashPos, flashNormal);

		const Vector toFlash = flashPos - eyeView.origin;
		const float dist = VectorLength(toFlash);
		if (!std::isfinite(dist) || dist < 0.5f || dist > kMaxBlindDistUnits)
			return;

		const Vector dirToFlash = toFlash * (1.0f / dist);
		const float facingEye = VRMath::Dot3(flashNormal, -dirToFlash);
		if (facingEye <= 0.10f)
			return;

		const QAngle eyeQAngle(eyeView.angles.x, eyeView.angles.y, eyeView.angles.z);
		Vector vf{}, vr_{}, vu{};
		QAngle::AngleVectors(eyeQAngle, &vf, &vr_, &vu);
		vf = NormalizeVec(vf, Vector(1.0f, 0.0f, 0.0f));
		const float lookingAt = VRMath::Dot3(vf, dirToFlash);
		if (lookingAt <= -0.15f)
			return;

		if (!HasFlashLineOfSight(eyeView.origin, flashPos))
			return;

		const float W = static_cast<float>(vr->m_RenderWidth);
		const float H = static_cast<float>(vr->m_RenderHeight);
		const float vmAspect = VRMath::ResolveOverlayProjectionAspect(
			vr->m_ViewModelAspect, eyeView.m_flAspectRatio, W, H);
		float sx = 0.0f, sy = 0.0f, z = 0.0f;
		if (!VRMath::ProjectWorldToEyeScreen(eyeView.origin, eyeQAngle, eyeView.fov, W, H, flashPos, sx, sy, &z, vmAspect))
			return;

		const float safeFov = VRMath::ClampFinite(eyeView.fov, 10.0f, 170.0f, 90.0f);
		const float tanX = std::tan(safeFov * 0.5f * kDeg2Rad);
		if (!std::isfinite(tanX) || tanX <= 1e-4f)
			return;

		IMaterial* glowMat = g_CameraGlowMatSlot.Get(game->m_MaterialSystem, "vr/camera_flash_glow", "Other textures");
		if (!glowMat)
			glowMat = g_FallbackGlowMatSlot.Get(game->m_MaterialSystem, "vr/flashlight_glow", "Other textures");
		if (!glowMat)
			return;

		const int texW = std::max(glowMat->GetMappingWidth(), 1);
		const int texH = std::max(glowMat->GetMappingHeight(), 1);
		const float glareScale = VRMath::ClampF(blindingStrength, 0.0f, 1.0f);

		auto drawGlowPass = [&](float pixRadius, int passes) {
			if (pixRadius < 2.0f || passes <= 0)
				return;
			const int size = static_cast<int>(pixRadius * 2.0f);
			const int x = static_cast<int>(sx - pixRadius);
			const int y = static_cast<int>(sy - pixRadius);
			if (x + size < 0 || y + size < 0 || x > static_cast<int>(W) || y > static_cast<int>(H))
				return;
			for (int p = 0; p < passes; ++p)
			{
				InfraRender::DrawScreenSpaceQuad(
					game->m_MaterialSystem, eyeTexture, glowMat,
					x, y, size, size, texW, texH,
					static_cast<int>(W), static_cast<int>(H), true);
			}
		};

		const float cmToUnits = 0.01f * vr->GetSafeVRScale();
		const float worldToPix = (W * 0.5f) / (z * tanX);
		const float intensitySqrt = std::sqrt(intensity);

		if (facingEye <= 0.35f)
		{
			const float sideFactor = VRMath::SmoothStep01((facingEye - 0.10f) / (0.35f - 0.10f));
			const float sparkWorldRad = (1.6f + 3.2f * sideFactor) * cmToUnits * (0.25f + 0.75f * intensitySqrt);
			const float sparkPixRad = VRMath::ClampF(sparkWorldRad * worldToPix * glareScale, 0.0f, W * 0.12f * glareScale);
			drawGlowPass(sparkPixRad, 1);
			if (sideFactor > 0.65f && intensity > 0.60f && glareScale > 0.35f)
				drawGlowPass(sparkPixRad * 0.45f, 1);
		}
		else
		{
			const GlareCurveFactors cf = EvaluateGlareCurveFactors(dist, facingEye, lookingAt);

			const float coreWorldRad = (4.0f + 5.5f * cf.faceFactor) * cmToUnits * (0.20f + 0.80f * intensitySqrt);
			const float corePixRad = VRMath::ClampF(coreWorldRad * worldToPix * glareScale, 0.0f, W * 0.25f * glareScale);
			drawGlowPass(corePixRad, (intensity > 0.50f && glareScale > 0.4f) ? 2 : 1);

			const float coronaWorldRad = (10.0f + 28.0f * cf.faceFactor * cf.faceFactor) * cmToUnits * intensity;
			const float coronaPixRad = VRMath::ClampF(coronaWorldRad * worldToPix * glareScale, 0.0f, W * 0.50f * glareScale);
			if (coronaPixRad >= 4.0f)
				drawGlowPass(coronaPixRad, 1);

			const float flareScale = cf.steepFace * cf.distFactor * cf.lookFactor * intensity * std::min(blindingStrength, 1.5f);
			if (flareScale > 0.02f)
			{
				const float flareRamp = VRMath::SmoothStepRange(0.02f, 0.25f, flareScale);
				const float dazzlePixRad = (0.18f + 0.68f * flareScale) * flareRamp * W;
				const int dazzlePasses = std::clamp(1 + static_cast<int>(flareScale * 4.0f), 1, 6);
				if (dazzlePixRad >= 4.0f)
					drawGlowPass(dazzlePixRad, dazzlePasses);
			}
		}
	}

	void Reset()
	{
		bool wasFlashActive = false;
		{
			std::lock_guard<std::mutex> lock(g_FlashMutex);
			wasFlashActive = g_State.flashActive;
			RestoreFlashConVarsLocked();

			g_State.hasEvaluatedShouldFlash = false;
			g_State.lastEvaluatedShouldFlash = false;
			g_State.lastEvalCameraThis = nullptr;
			g_State.lastEvalTime = std::chrono::steady_clock::time_point{};

			g_State.pendingAutoBurst = false;
			g_State.pendingAutoTime = std::chrono::steady_clock::time_point{};

			g_State.flashActive = false;
			g_State.flashStartTime = std::chrono::steady_clock::time_point{};
			g_State.currentIntensity = 0.0f;
			g_State.frameActive = false;
			g_State.frameIntensity = 0.0f;

			g_State.retinalAfterimage = 0.0f;
			g_State.hasPrevFrameTime = false;
			g_State.prevFrameTime = std::chrono::steady_clock::time_point{};

			g_State.hasCachedEmitterPose = false;
			g_State.cachedFlashPos = Vector(0.0f, 0.0f, 0.0f);
			g_State.cachedFlashNormal = Vector(1.0f, 0.0f, 0.0f);
		}
		if (wasFlashActive)
			KillFlashDlight();
	}
}
