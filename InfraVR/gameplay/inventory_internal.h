#pragma once

#include "vr_inventory.h"
#include "../sdk/vector.h"

#include <atomic>
#include <cstdint>
#include <mutex>

class Game;

namespace VRInventoryInternal
{
	// Verified VPK model paths (models/items/batterypack_001.mdl = AA, _002.mdl = D)
	inline constexpr const char* kModelFlashlight      = "models/weapons/w_light.mdl";
	inline constexpr const char* kModelSuperFlashlight = "models/weapons/w_superlight.mdl";
	inline constexpr const char* kModelCamera          = "models/weapons/w_camera.mdl";
	inline constexpr const char* kModelPhone           = "models/props_office/mobile_phone_001.mdl";
	inline constexpr const char* kModelDBattery        = "models/items/batterypack_002.mdl";
	inline constexpr const char* kModelAABattery       = "models/items/batterypack_001.mdl";
	inline constexpr const char* kModelDBatterySingle  = "models/vr/battery_d_single.mdl";
	inline constexpr const char* kModelAABatterySingle = "models/vr/battery_aa_single.mdl";

	// Atlas layout (1024x1024 vr/vr_ui_atlas; logical 512-space cell coordinates scaled by 2)
	inline constexpr int kAtlasSize = 1024;
	enum AtlasColor : int
	{
		Color_Green   = 0,
		Color_Yellow  = 1,
		Color_Red     = 2,
		Color_Cyan    = 3,
		Color_DimGray = 5,
		Color_Track   = 6,
		Color_AltSlot = 7,

		Icon_Flashlight = 4,
		Icon_Camera     = 5
	};

	enum class ModelKind : uint8_t
	{
		None = 0,
		Flashlight,
		SuperFlashlight,
		Camera,
		Phone,
		DBattery,
		AABattery,
		DBatterySingle,
		AABatterySingle,
		Count
	};

	struct RenderItem
	{
		ModelKind model = ModelKind::None;
		Vector worldCenter{ 0.0f, 0.0f, 0.0f };
		QAngle worldAngles{ 0.0f, 0.0f, 0.0f };
		matrix3x4_t boneToWorld{};
		matrix3x4_t lightingM2W{};
	};

	struct BadgeItem
	{
		bool active = false;
		Vector worldPos{ 0.0f, 0.0f, 0.0f };
		int count = 0;
		int iconCellIdx = Icon_Flashlight;
	};

	struct HolsterMarker
	{
		bool active = false;
		Vector worldPos{ 0.0f, 0.0f, 0.0f };
		bool hovered = false;
	};

	inline constexpr int kMaxRenderItems = 14;
	inline constexpr int kMaxBadges      = 4;
	inline constexpr int kMaxMarkers     = 8;

	struct SharedRenderState
	{
		std::mutex frameMutex;
		RenderItem renderItems[kMaxRenderItems]{};
		int renderItemCount = 0;
		std::atomic<int> publishedRenderItemCount{ 0 };

		BadgeItem badges[kMaxBadges]{};
		int badgeCount = 0;

		HolsterMarker markers[kMaxMarkers]{};
		int markerCount = 0;

		bool ledPulseBright = false;
		std::atomic<int> activeEye{ 0 };
		std::atomic<bool> renderedThisEye{ false };
		std::atomic<bool> sawDrawViewModelsThisEye{ false };
		std::atomic<bool> sawViewModelThisEye{ false };
		std::atomic<bool> sawViewModelCurrentFrame{ false };
		std::atomic<bool> sawViewModelLastCompletedFrame{ false };
		std::atomic<bool> inInventoryDME{ false };
	};

	SharedRenderState& GetSharedRenderState();
	void ClearSharedRenderState();
	void ClearModelCache();
	bool EnsureModelMetadataCachedAndWarm(Game* game, ModelKind kind);
	bool IsModelUsingFallback(ModelKind kind);
}
