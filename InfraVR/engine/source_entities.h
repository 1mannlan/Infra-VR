#pragma once

#include <cstdint>

namespace SourceEntities
{
	// Unified 16-bit EHANDLE helpers (avoids 12-bit 0x0FFF aliasing on large maps).
	inline constexpr uint32_t kInvalidEHandle        = 0xFFFFFFFFu;
	inline constexpr int      kMaxReasonableEntities = 8192;

	// Verified INFRA client.dll / server.dll entity field offsets (live PE verified).
	inline constexpr uintptr_t kClientEntityMoveTypeOffset            = 0x0354u; // C_BaseEntity::m_MoveType (uint8_t)
	inline constexpr uintptr_t kClientPlayerViewOffset                = 0x00FCu; // C_BaseEntity::m_vecViewOffset
	inline constexpr uintptr_t kServerEntityHealthOffset              = 0x0210u; // CBaseEntity::m_iHealth (int32_t, verified in server.dll DataMap & DT_BasePlayer)
	inline constexpr uintptr_t kServerEntityLifeStateOffset           = 0x0229u; // CBaseEntity::m_lifeState (uint8_t, 0=LIFE_ALIVE, verified in server.dll DataMap & DT_BasePlayer)
	inline constexpr uintptr_t kServerPlayerGroundEntityOffset        = 0x0158u; // CBasePlayer::m_hGroundEntity
	inline constexpr uintptr_t kServerPlayerForceDropVtblOffset       = 0x06E8u; // CBasePlayer::ForceDropOfCarriedPhysObjects vtable byte offset
	inline constexpr uintptr_t kServerPlayerHoldingFlagOffset         = 0x1668u; // CINFRA_Player::m_bIsHoldingObject (uint8_t)
	inline constexpr uintptr_t kServerPlayerPendingSwitchWeaponOffset = 0x182Cu; // CBaseCombatCharacter/INFRA pending weapon switch handle
	inline constexpr uintptr_t kServerPlayerSwitchWeaponTimeOffset    = 0x1830u; // CBaseCombatCharacter/INFRA pending weapon switch timer
	inline constexpr uintptr_t kServerPlayerUseControllerOffset       = 0x1840u; // CINFRA_Player::m_hUseController (EHANDLE)
	inline constexpr uintptr_t kServerPlayerHeldObjectOffset          = 0x189Cu; // CINFRA_Player::m_hHeldObject (EHANDLE)
	inline constexpr uintptr_t kStudioHdrNumBonesOffset               = 0x009Cu; // studiohdr_t::numbones (int)

	// Verified vtable byte/slot offsets for INFRA Source Engine interfaces.
	inline constexpr int       kIClientUnknownGetBaseEntitySlot       = 7;       // IClientUnknown::GetBaseEntity()
	inline constexpr int       kIClientEntityGetAbsOriginSlot         = 10;      // IClientEntity::GetAbsOrigin()
	inline constexpr int       kIClientEntityGetAbsAnglesSlot         = 11;      // IClientEntity::GetAbsAngles()
	inline constexpr int       kCBaseEntityIsPlayerSlot               = 149;     // C_BaseEntity::IsPlayer()
	inline constexpr int       kCMaterialVarSetFloatSlot              = 4;       // IMaterialVar::SetFloatValue(float)
	inline constexpr int       kCMaterialVarSetVecSlot                = 11;      // IMaterialVar::SetVecValue(float, float, float)
	inline constexpr uintptr_t kCMaterialVarSetFloatVtblOff           = 0x10u;   // CMaterialVar::SetFloatValue(float)
	inline constexpr uintptr_t kCMaterialVarSetIntVtblOff             = 0x14u;   // CMaterialVar::SetIntValue(int)
	inline constexpr uintptr_t kCMaterialVarSetVecPtrVtblOff          = 0x34u;   // CMaterialVar::SetVecValue(const float*, int)
	inline constexpr uintptr_t kCMaterialVarSetUndefinedVtblOff       = 0x4Cu;   // CMaterialVar::SetUndefined()
	inline constexpr uintptr_t kCMaterialVarMinVtblSize               = 0x50u;   // Minimum readable CMaterialVar vtable bytes
	inline constexpr uintptr_t kIPhysicsObjectIsStaticVtblOff         = 0x04u;   // IPhysicsObject::IsStatic (verified in INFRA vphysics.dll)
	inline constexpr uintptr_t kIPhysicsObjectIsMoveableVtblOff       = 0x28u;   // IPhysicsObject::IsMoveable
	inline constexpr uintptr_t kIPhysicsObjectGetGameDataVtblOff      = 0x44u;   // IPhysicsObject::GetGameData
	inline constexpr uintptr_t kIPhysicsObjectWakeVtblOff             = 0x60u;   // IPhysicsObject::Wake
	inline constexpr uintptr_t kIPhysicsObjectGetMassVtblOff          = 0x74u;   // IPhysicsObject::GetMass
	inline constexpr uintptr_t kIPhysicsObjectSetVelInstVtblOff       = 0xC8u;   // IPhysicsObject::SetVelocityInstantaneous
	inline constexpr uintptr_t kIPhysicsObjectGetVelVtblOff           = 0xD0u;   // IPhysicsObject::GetVelocity
	inline constexpr uintptr_t kIPhysicsObjectApplyForceOffVtblOff    = 0xF4u;   // IPhysicsObject::ApplyForceOffset

	inline int DecodeEHandleIndex(uint32_t ehandle, int maxEntities = kMaxReasonableEntities) noexcept
	{
		if (ehandle == kInvalidEHandle)
			return -1;
		const uint32_t idx = ehandle & 0xFFFFu;
		const int limit = (maxEntities > 0 && maxEntities <= 65536) ? maxEntities : kMaxReasonableEntities;
		if (idx == 0u || idx >= static_cast<uint32_t>(limit))
			return -1;
		return static_cast<int>(idx);
	}

	inline uint32_t DecodeEHandleSerial(uint32_t ehandle) noexcept
	{
		return (ehandle >> 16) & 0xFFFFu;
	}

	// Verified INFRA in-game 3D cell phone C_VGuiScreen pixel dimensions (scripts/vgui_screens.txt "infra_phone").
	inline constexpr int kPhoneVGuiScreenWidth  = 450;
	inline constexpr int kPhoneVGuiScreenHeight = 750;

	// Matches the handheld 3D phone C_VGuiScreen without relying on vgui::IPanel::PaintTraverse
	// (CMatSystemSurface::DrawPanelIn3DSpace at vguimatsurface.dll+0xC830 calls VPanel::Client()->PaintTraverse
	// directly and bypasses IPanel::PaintTraverse).
	inline bool IsInGamePhoneVGuiScreenMatch(
		bool phoneEquipped, bool isPhonePanel, int pixelW, int pixelH) noexcept
	{
		if (pixelW <= 0 || pixelH <= 0)
			return false;
		if (isPhonePanel)
			return true;
		return phoneEquipped && pixelW == kPhoneVGuiScreenWidth && pixelH == kPhoneVGuiScreenHeight;
	}
}
