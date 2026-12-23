#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

// Source Engine VEngineCvar007 / ConVar access wrapper.
// Resolves ConVars dynamically by name instead of module RVAs, verifying
// the ICvar::FindVar vtable slot at startup against "sv_cheats".
namespace VRCvar
{
	inline std::atomic<bool> g_ShuttingDown{ false };

	struct RawConVarView
	{
		void* vtable = nullptr;              // +0x00
		void* next = nullptr;                // +0x04
		uint8_t registered = 0;              // +0x08
		uint8_t pad09[3]{};
		const char* pszName = nullptr;       // +0x0C
		const char* pszHelpString = nullptr; // +0x10
		int32_t flags = 0;                   // +0x14
		void* iconVarVtable = nullptr;       // +0x18
		RawConVarView* pParent = nullptr;    // +0x1C
		const char* pszDefault = nullptr;    // +0x20
		char* pszString = nullptr;           // +0x24
		int32_t stringLen = 0;               // +0x28
		float fValue = 0.0f;                 // +0x2C
		int32_t nValue = 0;                  // +0x30
	};
	static_assert(offsetof(RawConVarView, pszName) == 0x0C, "ConVar::m_pszName offset mismatch");
	static_assert(offsetof(RawConVarView, pParent) == 0x1C, "ConVar::m_pParent offset mismatch");
	static_assert(offsetof(RawConVarView, fValue) == 0x2C, "ConVar::m_fValue offset mismatch");
	static_assert(offsetof(RawConVarView, nValue) == 0x30, "ConVar::m_nValue offset mismatch");

	bool Init();
	void Shutdown();
	bool IsAvailable();

	RawConVarView* FindVar(const char* name);

	int GetInt(const char* name, int fallback = 0);

	// Writes fValue/nValue directly on the root ConVar (safe for FCVAR_CHEAT / render overrides).
	bool WriteRawFloat(RawConVarView* var, float value);
	bool WriteRawInt(RawConVarView* var, int value);
	bool WriteRawFloatAndInt(RawConVarView* var, float floatValue, int intValue);
	bool WriteRawFloatByName(const char* name, float value);
	bool WriteRawIntByName(const char* name, int value);

	// Reads directly from a cached pointer without mutex overhead (audio/render hot paths).
	inline float ReadFloatDirect(const RawConVarView* var, float fallback = 0.0f)
	{
		if (g_ShuttingDown.load(std::memory_order_acquire) || !var)
			return fallback;
		const RawConVarView* root = var->pParent ? var->pParent : var;
		return root->fValue;
	}

	inline int ReadIntDirect(const RawConVarView* var, int fallback = 0)
	{
		if (g_ShuttingDown.load(std::memory_order_acquire) || !var)
			return fallback;
		const RawConVarView* root = var->pParent ? var->pParent : var;
		return root->nValue;
	}
}
