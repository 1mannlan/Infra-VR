#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "sigscanner.h"
#include "../core/hook_util.h"
#include "../core/log.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace InfraVRMemPatch
{
	constexpr size_t    kRenderDataInitRva       = 0x00028129u;
	constexpr uint32_t  kOrigRenderDataReserve   = 0x00898000u; // 8,800 KiB (~8.59 MiB) in materialsystem.dll
	constexpr uint32_t  kStereoRenderDataReserve = 0x02000000u; // 32 MiB VirtualAlloc(MEM_RESERVE)

	constexpr size_t    kCallQueueInitRva        = 0x0000DDB9u;
	constexpr uint32_t  kOrigCallQueueReserve    = 0x00800000u; // 8 MiB in CMatCallQueue::m_Allocator
	constexpr uint32_t  kStereoCallQueueReserve  = 0x01800000u; // 24 MiB VirtualAlloc(MEM_RESERVE) for mat_queue_mode 2

	namespace detail
	{
		inline bool PatchMaterialSystemStackBudgetsInImageImpl(
			uintptr_t moduleBase,
			size_t imageSize,
			bool isLiveCode,
			bool allowLog,
			bool& outRenderOk,
			bool& outQueueOk)
		{
			outRenderOk = false;
			outQueueOk = false;

			const IMAGE_NT_HEADERS32* nt = nullptr;
			if (!SigScanner::TryGetNtHeaders32(moduleBase, nt, isLiveCode, isLiveCode ? 0u : imageSize))
				return false;

			const size_t peImageSize = static_cast<size_t>(nt->OptionalHeader.SizeOfImage);
			if (peImageSize < 0x110000u)
				return false;

			const size_t effectiveSize = (imageSize > 0 && imageSize < peImageSize) ? imageSize : peImageSize;
			if (effectiveSize <= (kRenderDataInitRva + 11u) || effectiveSize <= (kCallQueueInitRva + 16u))
				return false;

			auto patchImm32 = [isLiveCode, allowLog](uint8_t* dst, uint32_t expected, uint32_t val, const char* label) -> bool {
				if (isLiveCode)
				{
					const uint8_t* newBytes = reinterpret_cast<const uint8_t*>(&val);
					const uint8_t* expBytes = reinterpret_cast<const uint8_t*>(&expected);
					return SafePatchSite::ApplyPermanent(dst, newBytes, sizeof(uint32_t), expBytes, label, allowLog);
				}
				std::memcpy(dst, &val, sizeof(uint32_t));
				return true;
			};

			auto checkRange = [&](size_t rva, size_t len) -> bool {
				if (rva + len > effectiveSize)
					return false;
				if (!isLiveCode)
					return true;
				return SigScanner::IsWithinModuleImage(moduleBase, rva, len, true) &&
				       SigScanner::IsReadableMemoryRange(reinterpret_cast<const void*>(moduleBase + rva), len);
			};

			// 1. CMatRenderContextBase::InitializeRenderData (materialsystem.dll+0x28129)
			auto tryRenderSite = [&](size_t rva) -> bool {
				if (!checkRange(rva, 11u))
					return false;
				uint8_t* pRender = reinterpret_cast<uint8_t*>(moduleBase + rva);
				if (pRender[0] == 0x85u && pRender[1] == 0xC0u &&
				    pRender[2] == 0x75u && pRender[3] == 0x05u &&
				    pRender[4] == 0xBEu && pRender[9] == 0x6Au && pRender[10] == 0x20u)
				{
					uint32_t curBudget = 0;
					std::memcpy(&curBudget, pRender + 5, sizeof(uint32_t));
					if (curBudget == kStereoRenderDataReserve)
						return true;
					if (curBudget == kOrigRenderDataReserve)
						return patchImm32(pRender + 5, kOrigRenderDataReserve, kStereoRenderDataReserve, "MemStack_RenderData");
				}
				return false;
			};

			bool renderOk = tryRenderSite(kRenderDataInitRva);
			if (!renderOk && isLiveCode)
			{
				const int found = SigScanner::VerifyOffsetInModule(
					moduleBase,
					effectiveSize,
					static_cast<int>(kRenderDataInitRva),
					"85 C0 75 05 BE ? ? ? ? 6A 20",
					0,
					"materialsystem.dll",
					allowLog);
				if (found > 0)
					renderOk = tryRenderSite(static_cast<size_t>(found));
			}

			// 2. CMatCallQueue::m_Allocator (materialsystem.dll+0xDDB9)
			static constexpr uint8_t kCallQueuePrefix[11] = {
				0x68u, 0x00u, 0x00u, 0x04u, 0x00u,
				0x68u, 0x00u, 0x00u, 0x01u, 0x00u,
				0x68u
			};
			auto tryQueueSite = [&](size_t rva) -> bool {
				if (!checkRange(rva, 16u))
					return false;
				uint8_t* pQueue = reinterpret_cast<uint8_t*>(moduleBase + rva);
				if (std::memcmp(pQueue, kCallQueuePrefix, sizeof(kCallQueuePrefix)) == 0 && pQueue[15] == 0x8Du)
				{
					uint32_t curBudget = 0;
					std::memcpy(&curBudget, pQueue + 11, sizeof(uint32_t));
					if (curBudget == kStereoCallQueueReserve)
						return true;
					if (curBudget == kOrigCallQueueReserve)
						return patchImm32(pQueue + 11, kOrigCallQueueReserve, kStereoCallQueueReserve, "MemStack_CallQueue");
				}
				return false;
			};

			bool queueOk = tryQueueSite(kCallQueueInitRva);
			if (!queueOk && isLiveCode)
			{
				const int found = SigScanner::VerifyOffsetInModule(
					moduleBase,
					effectiveSize,
					static_cast<int>(kCallQueueInitRva),
					"68 00 00 04 00 68 00 00 01 00 68 ? ? ? ? 8D",
					0,
					"materialsystem.dll",
					allowLog);
				if (found > 0)
					queueOk = tryQueueSite(static_cast<size_t>(found));
			}

			outRenderOk = renderOk;
			outQueueOk = queueOk;
			return renderOk && queueOk;
		}
	}

	inline bool PatchMaterialSystemStackBudgetsInImage(
		uintptr_t moduleBase,
		size_t imageSize = 0,
		bool isLiveCode = true,
		bool allowLog = true)
	{
		bool renderOk = false;
		bool queueOk = false;
		const bool ok = detail::PatchMaterialSystemStackBudgetsInImageImpl(
			moduleBase, imageSize, isLiveCode, allowLog, renderOk, queueOk);
		if (allowLog && isLiveCode && !ok)
		{
			VRLog::Warn("MemStackPatch: incomplete patch (renderOk=%d, queueOk=%d) — materialsystem.dll bytes may differ.",
				renderOk ? 1 : 0, queueOk ? 1 : 0);
		}
		return ok;
	}

	inline std::atomic<bool>& MaterialSystemPatchedFlag()
	{
		static std::atomic<bool> s_Patched{ false };
		return s_Patched;
	}

	// Synchronized entry point; strictly performs all VRLog calls outside s_PatchMutex.
	inline bool EnsureVRMaterialSystemStackBudgets(bool allowLog = true)
	{
		if (MaterialSystemPatchedFlag().load(std::memory_order_acquire))
			return true;

		bool patched = false;
		bool hasMatSys = false;
		bool renderOk = false;
		bool queueOk = false;
		{
			static std::mutex s_PatchMutex;
			std::lock_guard<std::mutex> lock(s_PatchMutex);
			if (MaterialSystemPatchedFlag().load(std::memory_order_acquire))
				return true;

			HMODULE hMatSys = GetModuleHandleA("materialsystem.dll");
			if (hMatSys)
			{
				hasMatSys = true;
				// Suppress VRLog inside s_PatchMutex; summary warning is emitted after releasing lock.
				if (detail::PatchMaterialSystemStackBudgetsInImageImpl(
					reinterpret_cast<uintptr_t>(hMatSys), 0u, true, false, renderOk, queueOk))
				{
					MaterialSystemPatchedFlag().store(true, std::memory_order_release);
					patched = true;
				}
			}
		}

		if (allowLog && hasMatSys && !patched)
		{
			VRLog::Warn("MemStackPatch: incomplete patch (renderOk=%d, queueOk=%d) — materialsystem.dll bytes may differ.",
				renderOk ? 1 : 0, queueOk ? 1 : 0);
		}
		return patched;
	}
}
