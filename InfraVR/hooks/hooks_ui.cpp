#include "hooks_internal.h"

#include "../core/vr_config_bounds.h"
#include "../core/vr_math.h"
#include "../engine/cvar.h"
#include "../engine/game.h"
#include "../gameplay/vr_grab.h"
#include "../hands/vr_hands.h"
#include "../render/subtitles_overlay.h"
#include "../vr/vr_session.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace
{
	std::atomic<bool>               s_PhoneCacheResetPending{ false };
	struct PhoneScreenCacheEntry
	{
		void* screen = nullptr;
		void* panelPtr = nullptr;
		bool  isPhone = false;
	};
	PhoneScreenCacheEntry           s_PhoneScreenCache[2]{};
	size_t                          s_PhoneScreenCacheNext = 0u;
	uintptr_t                       s_CachedFindChildBase = 0u;
	void* (__thiscall*              s_CachedFindChildFn)(void* thisptr, const char* childName, bool recurseDown) = nullptr;

	void*    s_LastCamScreen = nullptr;
	int      s_LastFlashMode = -1;
	uint32_t s_CameraScreenVerifyCounter = 0u;

	using tFindChildByName = void* (__thiscall*)(void* thisptr, const char* childName, bool recurseDown);

	tFindChildByName ResolvePanelFindChildByName(uintptr_t baseClient)
	{
		if (!baseClient)
			return nullptr;
		if (s_CachedFindChildBase == baseClient && s_CachedFindChildFn)
			return s_CachedFindChildFn;

		const uint8_t* pFindChild = reinterpret_cast<const uint8_t*>(baseClient + Offsets::ClientRva::PanelFindChildByName);
		if (!SigScanner::IsWithinModuleRange(baseClient, Offsets::ClientRva::PanelFindChildByName, 8u) ||
		    !SigScanner::IsReadableMemoryRange(pFindChild, 8u) ||
		    !SigScanner::IsExecutableCodePtr(pFindChild, 8u) ||
		    pFindChild[0] != 0x55 || pFindChild[1] != 0x8B || pFindChild[2] != 0xEC ||
		    pFindChild[3] != 0x83 || pFindChild[4] != 0xEC || pFindChild[5] != 0x10 ||
		    pFindChild[6] != 0x53 || pFindChild[7] != 0x56)
		{
			return nullptr;
		}
		s_CachedFindChildBase = baseClient;
		s_CachedFindChildFn = reinterpret_cast<tFindChildByName>(const_cast<uint8_t*>(pFindChild));
		return s_CachedFindChildFn;
	}

	void FlushLocalPhoneCachesIfResetPending()
	{
		if (s_PhoneCacheResetPending.exchange(false, std::memory_order_acq_rel))
		{
			s_PhoneScreenCache[0] = {};
			s_PhoneScreenCache[1] = {};
			s_PhoneScreenCacheNext = 0u;
			s_CachedFindChildBase = 0u;
			s_CachedFindChildFn = nullptr;
		}
	}

	bool IsPhoneVGuiScreen(void* screen, uintptr_t baseClient)
	{
		if (!SigScanner::IsPlausibleUserPtr(screen, 0xB30u))
			return false;

		void* pPanel = *reinterpret_cast<void* const*>(reinterpret_cast<uintptr_t>(screen) + 0xB28u);
		for (const auto& entry : s_PhoneScreenCache)
		{
			if (entry.screen == screen && entry.panelPtr == pPanel)
				return entry.isPhone;
		}

		bool isPhone = false;
		if (pPanel && SigScanner::IsReadableMemoryRange(pPanel, 8u))
		{
			const uintptr_t vbptr = *reinterpret_cast<const uintptr_t*>(reinterpret_cast<uintptr_t>(pPanel) + 4u);
			if (vbptr && SigScanner::IsReadableMemoryRange(reinterpret_cast<const void*>(vbptr), 8u))
			{
				const int32_t vbDelta = *reinterpret_cast<const int32_t*>(vbptr + 4u);
				if (vbDelta >= -0x4000 && vbDelta <= 0x4000)
				{
					const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(pPanel) + 4u;
					const uintptr_t clientPanelAddr = baseAddr + static_cast<uintptr_t>(static_cast<ptrdiff_t>(vbDelta));
					using tPanelGetName = const char* (__thiscall*)(void* thisptr);
					static SigScanner::VtableSlotCache<> s_PanelGetNameCache;
					if (auto fnGetName = s_PanelGetNameCache.ResolveByOffset<tPanelGetName>(reinterpret_cast<const void*>(clientPanelAddr), 0x48u))
					{
						const char* panelName = fnGetName(reinterpret_cast<void*>(clientPanelAddr));
						if (panelName && _stricmp(panelName, "infra_phone") == 0)
							isPhone = true;
					}
				}
			}

			if (!isPhone)
			{
				if (tFindChildByName fnFindChild = ResolvePanelFindChildByName(baseClient))
				{
					if (fnFindChild(pPanel, "infra_phone", true) != nullptr)
						isPhone = true;
				}
			}
		}

		size_t writeIdx = s_PhoneScreenCacheNext & 1u;
		bool updatedExisting = false;
		for (size_t idx = 0; idx < 2u; ++idx)
		{
			if (s_PhoneScreenCache[idx].screen == screen || s_PhoneScreenCache[idx].screen == nullptr)
			{
				writeIdx = idx;
				updatedExisting = (s_PhoneScreenCache[idx].screen == screen);
				break;
			}
		}
		s_PhoneScreenCache[writeIdx] = { screen, pPanel, isPhone };
		if (!updatedExisting)
			s_PhoneScreenCacheNext = (writeIdx + 1u) & 1u;
		return isPhone;
	}

	struct VGuiScreenQuad
	{
		Vector upperLeft{};
		Vector rightAxis{}; // unit vector along +u (width)
		Vector downAxis{};  // unit vector along +v (height)
		Vector normal{};    // unit front normal
		float  width = 0.0f;
		float  height = 0.0f;
	};

	bool ExtractVGuiScreenWorldQuad(void* screen, VGuiScreenQuad& outQuad)
	{
		if (!SigScanner::IsPlausibleUserPtr(screen, 0xA90u))
			return false;
		const float flWidth  = *reinterpret_cast<const float*>(reinterpret_cast<uintptr_t>(screen) + 0xA88u);
		const float flHeight = *reinterpret_cast<const float*>(reinterpret_cast<uintptr_t>(screen) + 0xA8Cu);
		if (!std::isfinite(flWidth) || !std::isfinite(flHeight) ||
		    flWidth < 0.5f || flWidth > 500.0f || flHeight < 0.5f || flHeight > 500.0f)
		{
			return false;
		}
		using tGetAbsOrigin = const Vector& (__thiscall*)(void*);
		using tGetAbsAngles = const QAngle& (__thiscall*)(void*);
		static SigScanner::VtableSlotCache<> s_GetOriginCache;
		static SigScanner::VtableSlotCache<> s_GetAnglesCache;
		auto fnOrigin = s_GetOriginCache.ResolveByOffset<tGetAbsOrigin>(screen, 0x28u);
		auto fnAngles = s_GetAnglesCache.ResolveByOffset<tGetAbsAngles>(screen, 0x2Cu);
		if (!fnOrigin || !fnAngles)
			return false;
		const Vector origin = fnOrigin(screen);
		const QAngle angles = fnAngles(screen);
		if (!VRMath::IsFiniteVec(origin) ||
		    !std::isfinite(angles.x) || !std::isfinite(angles.y) || !std::isfinite(angles.z))
			return false;

		// Binary-verified against client.dll C_VGuiScreen::IntersectWithRay (0x8F880):
		//   AngleVectors(angles, &fwd, &right, nullptr)
		//   upperLeft = origin - right * flHeight;  +u = fwd * flWidth;  +v = right * flHeight.
		Vector fwd{}, right{}, up{};
		QAngle::AngleVectors(angles, &fwd, &right, &up);
		Vector normal{};
		CrossProduct(fwd, Vector(-right.x, -right.y, -right.z), normal);
		const float nLen = VectorLength(normal);
		if (nLen < 1e-4f)
			return false;
		normal = normal * (1.0f / nLen);

		outQuad.upperLeft = origin - right * flHeight;
		outQuad.rightAxis = fwd;
		outQuad.downAxis  = right;
		outQuad.normal    = normal;
		outQuad.width     = flWidth;
		outQuad.height    = flHeight;
		return VRMath::IsFiniteVec(outQuad.upperLeft);
	}

	bool IntersectHandRayWithVGuiScreen(
		VR* vr,
		bool physicalLeft,
		const VGuiScreenQuad& quad,
		Vector& outRayOrig,
		float& outU,
		float& outV)
	{
		if (!vr)
			return false;

		// Point strictly along the calibrated extended index finger (curl=0, splay=0 on raw wrist)
		// so the beam matches the visible index finger on every controller and pulling Trigger never shifts aim.
		Vector rayIntersectOrig{};
		Vector rayVisualStart{};
		Vector rayDir{};
		if (!VRHands::GetExtendedIndexFingerRay(vr, physicalLeft, vr->m_SetupOrigin, rayIntersectOrig, rayVisualStart, rayDir))
		{
			rayIntersectOrig = physicalLeft ? vr->GetLeftPointerAbsPos() : vr->GetRightPointerAbsPos();
			rayDir = physicalLeft ? vr->m_LeftPointerFwd : vr->m_RightPointerFwd;
			const float dirLen = VectorLength(rayDir);
			if (!VRMath::IsFiniteVec(rayIntersectOrig) || !VRMath::IsFiniteVec(rayDir) || dirLen < 1e-4f)
				return false;
			rayDir = rayDir * (1.0f / dirLen);
			rayVisualStart = rayIntersectOrig;
		}

		const float denom = DotProduct(rayDir, quad.normal);
		if (std::fabs(denom) < 0.05f)
			return false;
		const float t = DotProduct(quad.upperLeft - rayIntersectOrig, quad.normal) / denom;
		if (!std::isfinite(t) || t < 1.0f || t > 180.0f)
			return false;
		const Vector hitPt = rayIntersectOrig + rayDir * t;
		const Vector rel = hitPt - quad.upperLeft;
		const float u = DotProduct(rel, quad.rightAxis) / quad.width;
		const float v = DotProduct(rel, quad.downAxis) / quad.height;
		if (!std::isfinite(u) || !std::isfinite(v) || u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f)
			return false;

		outRayOrig = rayVisualStart;
		outU = u;
		outV = v;
		return true;
	}
}

namespace HooksInternal
{
	void ResetPhoneScreenPanelCache()
	{
		s_PhoneCacheResetPending.store(true, std::memory_order_release);
	}
}

bool __fastcall Hooks::dCHudCrosshair_ShouldDraw(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled)
		return false;

	const tCHudCrosshair_ShouldDraw orig = hkCHudCrosshair_ShouldDraw.fOriginal.Load();
	return orig ? orig(ecx) : true;
}

void __fastcall Hooks::dGetCursorPosition(void* ecx, void* /*edx*/, int* pX, int* pY)
{
	HooksInternal::ScopedHookCall hookCall;
	if (const tGetCursorPosition orig = hkGetCursorPosition.fOriginal.Load())
		orig(ecx, pX, pY);
	if (!hookCall.IsActive() || !m_VR || !m_VR->m_IsVREnabled)
		return;

	const unsigned long long nowTick = GetTickCount64();
	const unsigned long long lastRv = m_VR->m_LastRenderViewTickMs.load(std::memory_order_relaxed);
	const unsigned long long lastMu = m_VR->m_LastMainUpdateTickMs.load(std::memory_order_relaxed);
	if (m_VR->IsQueuedRendering() &&
	    !m_VR->m_InRenderView.load(std::memory_order_acquire) &&
	    m_VR->m_MainThreadId.load(std::memory_order_acquire) == GetCurrentThreadId() &&
	    (lastRv == 0 || (nowTick - lastRv) > 50ULL) &&
	    (nowTick - lastMu) > 20ULL)
	{
		m_VR->MainThreadUpdate();
	}

	if (m_VR->m_ForceCenterCursor && m_Game && m_Game->m_VguiSurface)
	{
		int screenW = 1920, screenH = 1080;
		m_Game->m_VguiSurface->GetScreenSize(screenW, screenH);
		if (screenW <= 0) screenW = 1920;
		if (screenH <= 0) screenH = 1080;
		if (pX) *pX = screenW / 2;
		if (pY) *pY = screenH / 2;
		return;
	}

	if (m_VR->m_MenuCursorInitialized &&
	    (m_VR->m_In3DViewControlMenu || m_VR->Is2DSubMenuVisible() || m_VR->m_InGameComputerActive))
	{
		if (pX) *pX = m_VR->m_MenuCursorX;
		if (pY) *pY = m_VR->m_MenuCursorY;
	}
}

void* __cdecl Hooks::dFindVGuiScreenUnderCursor(const Vector& vecOrigin, const QAngle& vecAngles, float flFOV)
{
	HooksInternal::ScopedHookCall hookCall;
	const tFindVGuiScreenUnderCursor orig = hkFindVGuiScreenUnderCursor.fOriginal.Load();
	if (!hookCall.IsActive() || !m_VR || !m_VR->m_IsVREnabled)
		return orig ? orig(vecOrigin, vecAngles, flFOV) : nullptr;

	if (m_VR->IsCalibrationUiActive() || (m_VR->m_In3DViewControlMenu && m_VR->Is2DSubMenuVisible()))
	{
		m_VR->m_ActiveVGuiScreen = nullptr;
		return nullptr;
	}

	void* pScreen = nullptr;
	if (m_VR->m_InGameComputerActive && m_VR->m_InGameViewEntity && orig)
	{
		// Lock onto the active 3D computer monitor using the computer camera's own center & FOV
		// so looking around or moving the VR laser/stick cursor never loses m_ActiveVGuiScreen.
		ScopeRestore<bool> guardCenter(m_VR->m_ForceCenterCursor, true);
		ScopeRestore<bool> guardFov(HooksInternal::t_UseComputerFovForVGui, true);
		pScreen = orig(m_VR->m_ComputerViewOrigin, m_VR->m_ComputerViewAngles, m_VR->m_ComputerViewFov);
	}
	else if (orig)
	{
		pScreen = orig(vecOrigin, vecAngles, flFOV);
		if (!pScreen && m_VR->m_In3DViewControlMenu)
		{
			ScopeRestore<bool> guardCenter(m_VR->m_ForceCenterCursor, true);
			pScreen = orig(m_VR->m_MenuViewOrigin, m_VR->m_MenuViewAngles, m_VR->m_MenuViewFov);
		}
	}

	m_VR->m_ActiveVGuiScreen = pScreen;
	if (pScreen && (m_VR->m_In3DViewControlMenu || m_VR->m_InGameComputerActive) &&
	    SigScanner::IsPlausibleUserPtr(pScreen, 0xAC1u))
	{
		*reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(pScreen) + 0xAC0) = 0;
	}
	return pScreen;
}

bool __fastcall Hooks::dSurfaceIsCursorLocked(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	if (hookCall.IsActive() && HooksInternal::t_ForceVGuiCursorUnlocked)
		return false;
	const tSurfaceIsCursorLocked orig = hkSurfaceIsCursorLocked.fOriginal.Load();
	return orig ? orig(ecx) : false;
}

bool __fastcall Hooks::dPanelIsMouseInputEnabled(void* ecx, void* /*edx*/, unsigned int vguiPanel)
{
	HooksInternal::ScopedHookCall hookCall;
	if (hookCall.IsActive() && HooksInternal::t_ForceVGuiCursorUnlocked)
		return true;
	const tPanelIsMouseInputEnabled orig = hkPanelIsMouseInputEnabled.fOriginal.Load();
	return orig ? orig(ecx, vguiPanel) : false;
}

void __fastcall Hooks::dPanelPaintTraverse(void* ecx, void* /*edx*/, unsigned int vguiPanel, bool forceRepaint, bool allowForce)
{
	HooksInternal::ScopedHookCall hookCall;
	if (hookCall.IsActive() && m_Game && m_Game->m_VguiPanel && m_VR && m_VR->m_IsVREnabled)
	{
		// Suppress in-world HUD caption paint while the dedicated stereo subtitles overlay is active.
		// Note: 3D C_VGuiScreen panels (such as infra_phone) are painted via CMatSystemSurface::DrawPanelIn3DSpace
		// -> VPanel::Client()->PaintTraverse directly and never enter IPanel::PaintTraverse.
		bool suppressWorldDraw = false;
		InfraRender::SubtitlesOverlay::OnPanelPaintTraverse(m_Game, m_VR, vguiPanel, suppressWorldDraw);
		if (suppressWorldDraw)
			return;
	}

	if (const tPanelPaintTraverse orig = hkPanelPaintTraverse.fOriginal.Load())
		orig(ecx, vguiPanel, forceRepaint, allowForce);
}

bool __fastcall Hooks::dVGuiScreenGetCursorPos(void* ecx, void* /*edx*/, int* pX, int* pY)
{
	HooksInternal::ScopedHookCall hookCall;
	const tVGuiScreenGetCursorPos orig = hkVGuiScreenGetCursorPos.fOriginal.Load();
	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled && ecx && m_Game && m_Game->m_EngineClient &&
	    SigScanner::IsPlausibleUserPtr(ecx, 0xAC4u))
	{
		FlushLocalPhoneCachesIfResetPending();

		const int pixelW = *reinterpret_cast<const int*>(reinterpret_cast<uintptr_t>(ecx) + 0xA80);
		const int pixelH = *reinterpret_cast<const int*>(reinterpret_cast<uintptr_t>(ecx) + 0xA84);

		const bool blockInGamePhoneInput =
			m_VR->Is2DSubMenuVisible() ||
			m_VR->IsCalibrationUiActive() ||
			m_VR->m_HoldingCalChordLeft ||
			m_VR->m_HoldingCalChordRight;
		if (blockInGamePhoneInput)
		{
			m_VR->m_PendingVGuiMousePress = false;
			m_VR->m_PendingVGuiMouseRelease = false;
			if (m_VR->m_In3DViewControlMenu || m_VR->m_InGameComputerActive ||
			    (pixelW > 0 && pixelH > 0 &&
			     SourceEntities::IsInGamePhoneVGuiScreenMatch(
			         m_VR->m_PhoneEquipped, IsPhoneVGuiScreen(ecx, m_Game->m_BaseClient), pixelW, pixelH)))
			{
				return false;
			}
		}

		// 1. In-Game 3D Cell Phone (infra_phone.res, 450x750):
		// Identify directly by CVGuiScreenPanel name ("infra_phone") with equipped 450x750 fallback
		// (CMatSystemSurface::DrawPanelIn3DSpace bypasses IPanel::PaintTraverse).
		if (pixelW > 0 && pixelH > 0 &&
		    m_Game->m_EngineClient->IsInGame() && !m_VR->m_In3DViewControlMenu && !blockInGamePhoneInput &&
		    (m_VR->m_PhoneEquipped || m_VR->m_PauseOpenRequested || m_Game->m_EngineClient->IsPaused()) &&
		    SourceEntities::IsInGamePhoneVGuiScreenMatch(
		        m_VR->m_PhoneEquipped, IsPhoneVGuiScreen(ecx, m_Game->m_BaseClient), pixelW, pixelH))
		{
			int screenW = 1920, screenH = 1080;
			if (m_Game->m_VguiSurface)
				m_Game->m_VguiSurface->GetScreenSize(screenW, screenH);
			if (screenW <= 0) screenW = 1920;
			if (screenH <= 0) screenH = 1080;
			if (pX) *pX = std::clamp(static_cast<int>(static_cast<float>(m_VR->m_MenuCursorX) * static_cast<float>(pixelW) / static_cast<float>(screenW)), 0, pixelW - 1);
			if (pY) *pY = std::clamp(static_cast<int>(static_cast<float>(m_VR->m_MenuCursorY) * static_cast<float>(pixelH) / static_cast<float>(screenH)), 0, pixelH - 1);
			HooksInternal::InjectVGuiScreenMouseButtons(
				ecx, m_VR->m_PendingVGuiMousePress, m_VR->m_PendingVGuiMouseRelease);
			return true;
		}

		// 2a. In-Game 3D Computer Monitors (direct VR fingertip laser + thumbstick cursor with visible 3D dot):
		if (m_VR->m_InGameComputerActive && !m_VR->m_In3DViewControlMenu &&
		    !blockInGamePhoneInput &&
		    pixelW > 0 && pixelH > 0 && ecx == m_VR->m_ActiveVGuiScreen &&
		    !IsPhoneVGuiScreen(ecx, m_Game->m_BaseClient))
		{
			VGuiScreenQuad quad{};
			if (ExtractVGuiScreenWorldQuad(ecx, quad))
			{
				const bool stickActive = (GetTickCount64() < m_VR->m_ComputerStickUntilMs);
				Vector rayOrigR{}, rayOrigL{};
				float hitUR = 0.5f, hitVR = 0.5f;
				float hitUL = 0.5f, hitVL = 0.5f;
				const bool okR = !stickActive && IntersectHandRayWithVGuiScreen(m_VR, false, quad, rayOrigR, hitUR, hitVR);
				const bool okL = !stickActive && IntersectHandRayWithVGuiScreen(m_VR, true,  quad, rayOrigL, hitUL, hitVL);

				if (okR && !okL) m_VR->m_ComputerLaserLeftHand = false;
				else if (okL && !okR) m_VR->m_ComputerLaserLeftHand = true;

				if (m_VR->m_ComputerLaserLeftHand ? okL : okR)
				{
					m_VR->m_ComputerCursorU = m_VR->m_ComputerLaserLeftHand ? hitUL : hitUR;
					m_VR->m_ComputerCursorV = m_VR->m_ComputerLaserLeftHand ? hitVL : hitVR;
					m_VR->m_ComputerLaserStart = m_VR->m_ComputerLaserLeftHand ? rayOrigL : rayOrigR;
					m_VR->m_ComputerLaserActive = true;
				}
				else
				{
					m_VR->m_ComputerLaserActive = false;
				}

				const float u = std::clamp(m_VR->m_ComputerCursorU, 0.0f, 1.0f);
				const float v = std::clamp(m_VR->m_ComputerCursorV, 0.0f, 1.0f);
				m_VR->m_ComputerCursorWorldPos =
					quad.upperLeft + quad.rightAxis * (u * quad.width) + quad.downAxis * (v * quad.height) + quad.normal * 0.15f;
				m_VR->m_ComputerHasQuad = true;

				if (pX) *pX = std::clamp(static_cast<int>(u * static_cast<float>(pixelW) + 0.5f), 0, pixelW - 1);
				if (pY) *pY = std::clamp(static_cast<int>(v * static_cast<float>(pixelH) + 0.5f), 0, pixelH - 1);
				HooksInternal::InjectVGuiScreenMouseButtons(
					ecx, m_VR->m_PendingVGuiMousePress, m_VR->m_PendingVGuiMouseRelease);
				return true;
			}
		}

		// 2b. 3D Main Menu VGuiScreen & fallback 3D Computer Monitors (scoped ISurface/IPanel cursor unlock):
		if ((m_VR->m_In3DViewControlMenu || m_VR->m_InGameComputerActive) && !m_VR->Is2DSubMenuVisible() && !m_VR->IsCalibrationUiActive() && orig)
		{
			bool onScreen = false;
			{
				ScopeRestore<bool> guardCursor(HooksInternal::t_ForceVGuiCursorUnlocked, true);
				ScopeRestore<bool> guardFov(HooksInternal::t_UseComputerFovForVGui, m_VR->m_InGameComputerActive && m_VR->m_InGameViewEntity);
				onScreen = orig(ecx, pX, pY);
			}

			if (onScreen)
			{
				HooksInternal::InjectVGuiScreenMouseButtons(
					ecx, m_VR->m_PendingVGuiMousePress, m_VR->m_PendingVGuiMouseRelease);
			}
			else if (m_VR->m_ActiveVGuiScreen == ecx)
			{
				m_VR->m_PendingVGuiMousePress = false;
				m_VR->m_PendingVGuiMouseRelease = false;
			}
			return onScreen;
		}
	}
	return orig ? orig(ecx, pX, pY) : false;
}

void __fastcall Hooks::dCameraScreenOnTick(void* ecx, void* /*edx*/)
{
	HooksInternal::ScopedHookCall hookCall;
	if (const tCameraScreenOnTick orig = hkCameraScreenOnTick.fOriginal.Load())
		orig(ecx);

	if (!hookCall.IsActive() || !ecx || !m_Game || !m_Game->m_BaseClient || !m_VR || !m_VR->m_IsVREnabled)
		return;

	if (HooksInternal::s_CameraScreenResetPending.exchange(false, std::memory_order_acq_rel))
	{
		s_LastCamScreen = nullptr;
		s_LastFlashMode = -1;
		s_CameraScreenVerifyCounter = 0u;
	}

	void* screenPanel = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(ecx) - 0x234);
	if (!SigScanner::IsPlausibleUserPtr(screenPanel, sizeof(void*)))
		return;

	const int mode = static_cast<int>(m_VR->m_CameraFlashMode);
	const bool needsSync = (screenPanel != s_LastCamScreen) || (mode != s_LastFlashMode);
	const bool periodicVerify = (++s_CameraScreenVerifyCounter >= 15u);
	if (!needsSync && !periodicVerify)
		return;

	s_CameraScreenVerifyCounter = 0u;

	tFindChildByName fnFindChildByName = ResolvePanelFindChildByName(m_Game->m_BaseClient);
	if (!fnFindChildByName)
		return;

	void* topRightLabel = fnFindChildByName(screenPanel, "top_right_indicators", true);
	if (!SigScanner::IsPlausibleUserPtr(topRightLabel, sizeof(void*)))
	{
		s_LastFlashMode = -1;
		return;
	}

	using tSetText = void(__thiscall*)(void* thisptr, const char* text);
	using tGetText = void(__thiscall*)(void* thisptr, char* textOut, int bufLen);
	static SigScanner::VtableSlotCache<> s_SetTextCache;
	static SigScanner::VtableSlotCache<> s_GetTextCache;
	auto fnSetText = s_SetTextCache.ResolveByOffset<tSetText>(topRightLabel, 0x2E0u);
	auto fnGetText = s_GetTextCache.ResolveByOffset<tGetText>(topRightLabel, 0x2E8u);
	if (!fnSetText)
		return;

	const char* glyphStr = "g h m";
	if (mode == static_cast<int>(VR::CameraFlashMode::Off))
		glyphStr = "g h n";
	else if (mode == static_cast<int>(VR::CameraFlashMode::On))
		glyphStr = "g h f";

	bool textMismatch = needsSync;
	if (!textMismatch && fnGetText)
	{
		char curText[32] = {};
		fnGetText(topRightLabel, curText, static_cast<int>(sizeof(curText)));
		textMismatch = (std::strcmp(curText, glyphStr) != 0);
	}
	if (textMismatch)
	{
		fnSetText(topRightLabel, glyphStr);
	}

	s_LastCamScreen = screenPanel;
	s_LastFlashMode = mode;
}

void __fastcall Hooks::dCloseCaptionProcess(
	void* ecx, void* /*edx*/, const wchar_t* stream, int itemHash, float duration, bool fromPlayer, bool direct)
{
	HooksInternal::ScopedHookCall hookCall;
	if (hookCall.IsActive() && m_VR && m_VR->m_IsVREnabled)
	{
		const float minDur = std::clamp(
			m_VR->m_SubtitlesMinDuration,
			VRConfigBounds::kSubtitlesMinDurationMin,
			VRConfigBounds::kSubtitlesMinDurationMax);
		if (minDur > 0.0f)
		{
			const float linger = VRCvar::ReadFloatDirect(VRCvar::FindVar("cc_linger_time"), 0.0f);
			duration = InfraRender::ComputeEffectiveSubtitleDuration(duration, linger, minDur);
		}
	}

	if (const tCloseCaptionProcess orig = hkCloseCaptionProcess.fOriginal.Load())
		orig(ecx, stream, itemHash, duration, fromPlayer, direct);
}
