#pragma once

#include "sigscanner.h"
#include "../core/log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <cstdint>
#include <string>

struct Offset
{
	std::string moduleName;
	int offset = 0;
	uintptr_t address = 0;
	std::string signature;
	int sigOffset = 0;

	Offset() = default;

	Offset(std::string modName, int currentOffset, std::string sig, int sigOff = 0, bool required = true)
		: moduleName(std::move(modName))
		, offset(currentOffset)
		, signature(std::move(sig))
		, sigOffset(sigOff)
	{
		const int newOffset = SigScanner::VerifyOffset(moduleName, currentOffset, signature, sigOffset);
		if (newOffset > 0)
			offset = newOffset;

		if (newOffset == -1)
		{
			if (required)
				VRLog::Error("Signature not found in %s (fallback RVA 0x%X): %s", moduleName.c_str(), currentOffset, signature.c_str());
			else
				VRLog::Warn("Optional signature not found in %s (expected RVA 0x%X): %s", moduleName.c_str(), currentOffset, signature.c_str());
			return;
		}

		HMODULE hMod = GetModuleHandleA(moduleName.c_str());
		if (hMod)
			address = reinterpret_cast<uintptr_t>(hMod) + static_cast<uintptr_t>(offset);
	}
};

class Offsets
{
public:
	// Verified module RVAs for direct helpers & state pointers (all checked against INFRA binaries)
	struct ClientRva
	{
		static constexpr uintptr_t GetOwningWeapon         = 0x015FE0u;
		static constexpr uintptr_t RemoveEffects           = 0x015F90u;
		static constexpr uintptr_t SetWeaponModel          = 0x016630u;
		static constexpr uintptr_t SendViewModelMatchingSeq = 0x0166C0u;
		static constexpr uintptr_t SetLocalOrigin          = 0x0331E0u;
		static constexpr uintptr_t SetLocalAngles          = 0x0332C0u;
		static constexpr uintptr_t CalcAbsolutePosition    = 0x037B30u;
		static constexpr uintptr_t UpdateVisibility        = 0x03BB30u;
		static constexpr uintptr_t GetViewModel            = 0x055260u;
		static constexpr uintptr_t CalcNearestPoint        = 0x0B7990u;
		static constexpr uintptr_t ViewFadeColorImmediate  = 0x186833u;
		static constexpr uintptr_t ViewFadeBlendImmediate  = 0x186878u;
		static constexpr uintptr_t DrawViewModelsCamRtSkip = 0x198872u;
		static constexpr uintptr_t IsUseCandidateValid     = 0x1C8AF0u;
		static constexpr uintptr_t PanelFindChildByName    = 0x3B2DB0u;
		static constexpr uintptr_t CameraWeaponVtable      = 0x4DAFB4u;
		static constexpr uintptr_t HandsWeaponVtable       = 0x4DDDF4u;
		static constexpr uintptr_t PhoneWeaponVtable       = 0x4DFB1Cu;
		static constexpr uintptr_t CameraRTManagerGlobal   = 0x5F846Cu;
		static constexpr uintptr_t GlobalVars              = 0x5E5704u;
		static constexpr uintptr_t ClientShadowMgrGlobal   = 0x5E5E4Cu;
		static constexpr uintptr_t BaseModPanelGlobal      = 0x6D987Cu;
		static constexpr uintptr_t MDLCacheGlobal          = 0x70DF6Cu;
	};

	struct ServerRva
	{
		static constexpr uintptr_t NetworkStateChanged            = 0x00FCE0u;
		static constexpr uintptr_t RemoveEffects                  = 0x0100E0u;
		static constexpr uintptr_t ResetSequenceInfo              = 0x09D540u;
		static constexpr uintptr_t GetActiveWeapon                = 0x0AA280u;
		static constexpr uintptr_t GetWeapon                      = 0x0AA2B0u;
		static constexpr uintptr_t RemoveAmmoByName               = 0x0AA350u;
		static constexpr uintptr_t GetAmmoCountByName             = 0x0AA480u;
		static constexpr uintptr_t SetWeaponVisible               = 0x0B0D20u;
		static constexpr uintptr_t CalcAbsolutePosition           = 0x0B99E0u;
		static constexpr uintptr_t PrecacheModel                  = 0x0C7ED0u;
		static constexpr uintptr_t AddEffects                     = 0x0CB6B0u;
		static constexpr uintptr_t SetContextThink                = 0x0CC250u;
		static constexpr uintptr_t GetViewModel                   = 0x1B36C0u;
		static constexpr uintptr_t StopInfraUseController         = 0x295380u;
		static constexpr uintptr_t GetInfraUseController          = 0x29EC80u;
		static constexpr uintptr_t SendFlashlightAnim             = 0x2A0830u;
		static constexpr uintptr_t OnFlashlightTurnedOff          = 0x2A1460u;
		static constexpr uintptr_t UpdateFlashlightSkin           = 0x2A14C0u;
		static constexpr uintptr_t ActivateFlashlightBoost        = 0x2A3070u;
		static constexpr uintptr_t CameraReload                   = 0x2B71A0u;
		static constexpr uintptr_t ReloadFlashlightGatePatch      = 0x2B71ACu;
		static constexpr uintptr_t CameraFinishReload             = 0x2B7B70u;
		static constexpr uintptr_t HasSuperFlashlight             = 0x2BE760u;
		static constexpr uintptr_t IsFlashlightBoosted            = 0x2BE770u;
		static constexpr uintptr_t GetFlashlightBattery           = 0x2BF350u;
		static constexpr uintptr_t GrabUpdateObjectMinDistPatch   = 0x3A9F80u;
		static constexpr uintptr_t GrabUpdateObjectPlayerRadPatch = 0x3AA00Du;
		static constexpr uintptr_t CameraWeaponVtable             = 0x5B67FCu;
		static constexpr uintptr_t HandsWeaponVtable              = 0x5BAA5Cu;
		static constexpr uintptr_t PhoneWeaponVtable              = 0x5BE25Cu;
		static constexpr uintptr_t GlobalEntityList               = 0x690770u;
		static constexpr uintptr_t PhysicsEnvironment             = 0x793C1Cu;
		static constexpr uintptr_t UseDotFallbackGlobal           = 0x7D4DACu;
		static constexpr uintptr_t UseRangeFallbackGlobal         = 0x7D4EB4u;
	};

	struct EngineRva
	{
		static constexpr uintptr_t UpdateMouth   = 0x02ECF0u;
		static constexpr uintptr_t SoundServices = 0x40A170u;
		static constexpr uintptr_t DemoPlayer    = 0x40CBF0u;
		static constexpr uintptr_t PaintedTime   = 0x428940u;
		static constexpr uintptr_t SoundOpSystem = 0x428D70u;
		static constexpr uintptr_t Channels      = 0x428F70u;
		static constexpr uintptr_t PaintBuffers  = 0x479730u;
		static constexpr uintptr_t AudioDevice   = 0x4B9B5Cu;
	};

	// Core Source Engine offsets
	Offset RenderView                 = { "client.dll", 0x198E90, "55 8B EC 83 EC 2C 53 56 8B F1 6A 00 8D 8E ? ? ? ? E8 ? ? ? ?" };
	Offset CalcViewModelView          = { "client.dll", 0x1EA9E0, "55 8B EC 83 EC 34 53 8B D9 80 BB" };
	Offset CreateMove                 = { "client.dll", 0xA4910,  "55 8B EC 6A FF E8 ? ? ? ? 83 C4 04 85 C0 75 06 B0 01 5D C2 08 00" };
	Offset ProcessUsercmds            = { "server.dll", 0x1453C0, "55 8B EC B8 ? ? ? ? E8 ? ? ? ? 0F 57 C0 53 56 57 B9 ? ? ? ? 8D 85 ? ? ? ? 33 DB" };
	Offset CBaseEntity_entindex       = { "server.dll", 0xD6B40,  "8B 41 1C 85 C0 75 01 C3 8B 0D ? ? ? ? 2B 41 58 C1 F8 04 C3 CC" };
	Offset EyePosition                = { "server.dll", 0x34D7E0, "55 8B EC 83 EC 18 56 8B F1 8B 86 4C 15 00 00 8B 16 F3 0F 7E 86 44 15 00 00" };

	// Crosshair
	Offset CHudCrosshair_ShouldDraw   = { "client.dll", 0xF6500,  "57 8B F9 80 BF ? ? ? ? ? 74 04 32 C0 5F C3" };

	// Grabbables & Weapon View/Carry
	Offset Weapon_ShootPosition       = { "server.dll", 0x34BBC0, "55 8B EC 8B 01 8B 90 ? ? ? ? 56 8B 75 08 56 FF D2 8B C6 5E 5D C2 04 00" };
	Offset UpdateObject               = { "server.dll", 0x3A9820, "53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04 89 6C 24 04 8B EC 81 EC ? ? ? ? 56 57 8B F9 8B 87 ? ? ? ? 89 BD" };
	Offset UpdateObjectVM             = { "server.dll", 0x3AB320, "53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04 89 6C 24 04 8B EC 81 EC ? ? ? ? 56 57 8B F9 8B 87 ? ? ? ? 83 F8" };
	Offset EyeAngles                  = { "server.dll", 0xD78F0,  "55 8B EC 8B 81 ? ? ? ? 83 EC 60 56 57 8B 3D ? ? ? ? 83 F8 FF 74 1D" };

	// FOV
	Offset GetFOV                     = { "client.dll", 0x1E4800, "55 8B EC 51 56 8B F1 E8 ? ? ? ? D9 5D FC 8B 06 8B 90 ? ? ? ? 8B CE FF D2" };
	Offset GetDefaultFOV              = { "client.dll", 0x1B2880, "D9 05 ? ? ? ? C3 CC CC CC CC CC CC CC CC CC 8A 81 84 1E 00 00 C3" };
	Offset GetViewModelFOV            = { "client.dll", 0x1E6400, "55 8B EC 83 EC 0C 56 8B F1 8B 06 8B 90 80 02 00 00 FF D2" };

	// Entity utils
	Offset GetOwner                   = { "server.dll", 0xAD450,  "8B 81 ? ? ? ? 83 F8 FF 74 23 8B 15 ? ? ? ?" };

	// INFRA-specific VR Mechanics
	Offset UpdateFlashlight           = { "client.dll", 0x1B3BE0, "55 8B EC 81 EC 8C 00 00 00 53 56 57 8B F1 E8 ? ? ? ? 8B 0D" };
	Offset ClientEyeAngles            = { "client.dll", 0x1E46C0, "55 8B EC 83 EC 2C B8 01 00 00 00 56 8B F1 84 05 ? ? ? ? 75 06" };
	Offset ClientEyePosition          = { "client.dll", 0x2154F0, "55 8B EC 83 EC 18 56 8B F1 8B 86 44 1E 00 00 8B 16" };
	Offset ClientCameraThink          = { "client.dll", 0x1AE7B0, "55 8B EC 83 EC 44 53 56 57 8B F9 8B 0D ? ? ? ? 8B 01 8B 90 04 02 00 00" };
	Offset ShouldUsePhonePause        = { "client.dll", 0x1BDB30, "80 3D ? ? ? ? 00 74 03 32 C0 C3 56 6A FF E8", 0, false };
	Offset ViewModelShouldDraw        = { "client.dll", 0x059180, "55 8B EC 83 EC 20 56 8B F1 8B 0D ? ? ? ? 8B 01 8B 90 04 02 00 00 57 6A 00 FF D2 50 8B 06 8B 90 94 03 00 00" };
	Offset ClientFindUseEntity        = { "client.dll", 0x1C9430, "53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04 89 6C 24 04 8B EC B8 A8 14 00 00" };
	Offset FindUseEntity              = { "server.dll", 0x2BF390, "53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04 89 6C 24 04 8B EC B8 A8 14 00 00 E8 ? ? ? ? 56 57 8B F9" };
	Offset HandsItemPostFrame         = { "server.dll", 0x2964B0, "56 57 8B F1 E8 ? ? ? ? 8B F8 85 FF 74 53 8B 06 8B 90 30 04 00 00" };
	Offset GrabControllerSetTargetPos = { "server.dll", 0x3A7610, "55 8B EC 80 7D 10 00 8B 45 0C 56 8B F1 57 8B 7D 08 D9 07 D9 5E 04" };
	Offset GetCarryVerticalOffset     = { "server.dll", 0x3A82B0, "55 8B EC 8B 81 94 20 00 00 83 F8 FF 0F 84 0D 01 00 00 8B 15 ? ? ? ?" };
	Offset GetCarryDistance           = { "server.dll", 0x3A8420, "55 8B EC 51 56 8B F1 8B 86 94 20 00 00 83 F8 FF 0F 84 D4 00 00 00" };
	Offset CameraPrimaryAttack        = { "server.dll", 0x28DAF0, "55 8B EC 51 53 57 8B D9 E8 ? ? ? ? 8B F8 85 FF 0F 84" };
	Offset CameraSecondaryAttack      = { "server.dll", 0x28DE20, "55 8B EC 83 EC 08 56 8B F1 E8 ? ? ? ? 8B 06 8B 90 34 04 00 00" };
	Offset CameraItemPostFrame        = { "server.dll", 0x28E0F0, "56 8B F1 E8 ? ? ? ? 80 BE 0D 05 00 00 00 75 4D 57 8B CE" };
	Offset CameraShouldFlash          = { "client.dll", 0x1ADFF0, "55 8B EC A1 ? ? ? ? 8B 50 34 83 EC 08 56 8B F1 B9 ? ? ? ? FF D2" };
	Offset CameraOnPhotoTaken         = { "client.dll", 0x1ADDA0, "A1 ? ? ? ? D9 40 0C D9 99 C8 0E 00 00 8B 15 ? ? ? ? 8B 42 04 89" };
	Offset CameraFlashlightUpdateLight = { "client.dll", 0x1AEAD0, "55 8B EC 81 EC 24 01 00 00 56 8B F1 80 3E 00 0F 84" };
	Offset FlashlightUpdateLight      = { "client.dll", 0x1AFB60, "55 8B EC 81 EC 60 01 00 00 80 39 00 89 4D D8 0F 84 ? ? ? ? 56 6A FF", 0, false };
	Offset FormatViewModelAttachment  = { "client.dll", 0x059270, "55 8B EC 8B 45 08 83 EC 28 53 56 57 33 FF 85 C0 74 20 50 E8 ? ? ? ? 83 C4 04 83 F8 FF 75 10", 0, false };
	Offset FlashlightHideThink        = { "server.dll", 0x29E9E0, "56 57 8B 3D ? ? ? ? 8B 07 8B 50 78 8B F1" };
	Offset ReloadFlashlight           = { "server.dll", 0x2A1B90, "53 8B 1D ? ? ? ? 8B 03 8B 50 78 57 8B F9 8B CB FF D2 8B CF E8" };
	Offset VGuiScreenGetCursorPos     = { "client.dll", 0x8FDD0,  "53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04 89 6C 24 04 8B EC 81 EC 98 00 00 00 89 4D FC" };
	Offset FindVGuiScreenUnderCursor  = { "client.dll", 0x90BA0,  "53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04 89 6C 24 04 8B EC 81 EC D8 00 00 00 56 57 6A FF" };
	Offset DrawViewModels             = { "client.dll", 0x198820, "55 8B EC 81 EC 74 05 00 00 53 56 8B 75 08 57 89 4D F8 8B 0D", 0, false };
	Offset CameraScreenOnTick         = { "client.dll", 0x1DAA60, "55 8B EC 51 53 56 8B F1 57 8D 8E 28 FF FF FF E8 ? ? ? ?", 0, false };
	Offset CloseCaptionProcess        = { "client.dll", 0x0F1680, "55 8B EC B8 C8 53 00 00 E8 ? ? ? ? 80 7D 18 00 53 8B D9 89 5D FC 75 24 A1", 0, false };
	Offset RenderGlowEffects          = { "client.dll", 0x0E14E0, "55 8B EC A1 ? ? ? ? 8B 50 34 83 EC 20 57 8B F9 B9 ? ? ? ? FF D2 85 C0 0F 84 5D 01 00 00 A1 ? ? ? ? 8B 50 34 B9 ? ? ? ? FF D2 85 C0 0F 84 46 01 00 00", 0, false };
	Offset ComputeShadowDepthTextures = { "client.dll", 0x0AF120, "53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04 89 6C 24 04 8B EC 81 EC 78 09 00 00 A1 ? ? ? ? 8B 50 34 56 8B F1 57 B9 ? ? ? ? 89 75 F8 FF D2 85 C0 75 6E", 0, false };
	Offset DetermineWaterRenderInfo   = { "client.dll", 0x18CC90, "55 8B EC 83 EC 0C 56 8B 75 0C 80 66 01 FE C6 06 41 A1 ? ? ? ? 8B 50", 0, false };
	Offset WaterReflectionViewDrawInternal = { "client.dll", 0x197FE0, "55 8B EC 83 EC 28 56 8B F1 8B 0D ? ? ? ? 57 E8 ? ? ? ? 8B 0D", 0, false };
	Offset WaterRefractionViewDrawInternal = { "client.dll", 0x1981B0, "55 8B EC 83 EC 18 53 56 8B F1 8B 0D ? ? ? ? 57 E8 ? ? ? ? 8B 0D", 0, false };
	Offset BaseAnimatingGetAttachmentAngles = { "client.dll", 0x022780, "55 8B EC 56 57 8B 7D 08 8B F1 83 FF 01 7C 71 3B BE 70 0D 00 00", 0, false };
	Offset BaseAnimatingGetAttachmentMatrix = { "client.dll", 0x022850, "55 8B EC 56 8B 75 08 57 8B F9 83 FE 01 7C 70 3B B7 70 0D 00 00", 0, false };

	// Steam Audio Engine Hooks
	Offset S_SpatializeChannel                 = { "engine.dll", 0x014E30, "53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04 89 6C 24 04 8B EC 81 EC 98 02 00 00 56 8B 73 08" };
	Offset AudioDevice_SpatializeChannelOpStack = { "engine.dll", 0x005950, "55 8B EC 83 EC 38 0F 57 C0 56 8B 75 0C 57 8D 45 D4" };
	Offset AudioDevice_SpatializeChannelLegacy = { "engine.dll", 0x004690, "55 8B EC 83 EC 38 0F 57 C0 53 56 8B 75 0C 57 33" };
	Offset MIX_MixChannelsToPaintbuffer        = { "engine.dll", 0x02F050, "55 8B EC 83 EC 14 B8 44 AC 00 00 99 F7 7D 1C 8B" };
	Offset AudioDevice_Mix8Mono                = { "engine.dll", 0x0042F0, "5F 5E 5B 5D C2 08 00 CC CC CC CC CC CC 55 8B EC 83 EC 30 56 E8 ? ? ? ? 8B 4D 08 8B F0 6A 01", 13 };
	Offset AudioDevice_Mix16Mono               = { "engine.dll", 0x004490, "5F 5B 5E 8B E5 5D C2 1C 00 55 8B EC 83 EC 30 56 E8 ? ? ? ? 8B 4D 08 8B F0 6A 01", 9 };
	Offset MIX_ScaleChannelVolume              = { "engine.dll", 0x02D600, "55 8B EC 83 EC 08 8B 45 08 8B 48 04 53 8B 5D 0C" };
	Offset S_FreeChannel                       = { "engine.dll", 0x02EEF0, "55 8B EC 81 EC 04 01 00 00 56 8B 75 08 8A 86 49" };
	Offset CSosOpStack_Execute                 = { "engine.dll", 0x04F0E0, "55 8B EC 8B 45 08 48 56 8B F1 74 1E 83 E8 03 75" };
};
