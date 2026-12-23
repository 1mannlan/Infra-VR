#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <psapi.h>

#include "../core/log.h"
#include "../core/seqlock.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

class SigScanner
{
public:
	static std::vector<int> ParsePattern(const char* signature)
	{
		std::vector<int> pattern;
		if (!signature)
			return pattern;
		std::stringstream ss(signature);
		std::string tok;
		while (ss >> tok)
		{
			if (tok == "?" || tok == "??")
			{
				pattern.push_back(-1);
				continue;
			}
			if (tok.size() > 2u ||
				!std::isxdigit(static_cast<unsigned char>(tok[0])) ||
				(tok.size() == 2u && !std::isxdigit(static_cast<unsigned char>(tok[1]))))
			{
				return {};
			}
			char* endPtr = nullptr;
			const unsigned long val = std::strtoul(tok.c_str(), &endPtr, 16);
			if (!endPtr || *endPtr != '\0' || val > 0xFFul)
				return {};
			pattern.push_back(static_cast<int>(val));
		}
		return pattern;
	}

	static int FindPatternInBuffer(
		const uint8_t* bytes,
		size_t size,
		const std::vector<int>& pattern,
		int sigOffset = 0,
		int* outMatchCount = nullptr)
	{
		if (outMatchCount)
			*outMatchCount = 0;
		if (!bytes || pattern.empty() || pattern.size() > size)
			return -1;

		const size_t plen = pattern.size();
		const size_t maxStart = size - plen;
		int firstResult = -1;
		int matchCount = 0;

		for (size_t i = 0; i <= maxStart; ++i)
		{
			bool found = true;
			for (size_t j = 0; j < plen; ++j)
			{
				if (pattern[j] != -1 && bytes[i + j] != static_cast<uint8_t>(pattern[j]))
				{
					found = false;
					break;
				}
			}
			if (found)
			{
				const int64_t shifted = static_cast<int64_t>(i) + static_cast<int64_t>(sigOffset);
				if (shifted >= 0 && static_cast<uint64_t>(shifted) < size)
				{
					if (matchCount == 0)
						firstResult = static_cast<int>(shifted);
					++matchCount;
				}
			}
		}

		if (outMatchCount)
			*outMatchCount = matchCount;
		return firstResult;
	}

	// Pure buffer search exported for offline unit tests.
	static int FindSignatureInBuffer(
		const uint8_t* bytes,
		size_t size,
		const char* signature,
		int sigOffset = 0,
		int* outMatchCount = nullptr)
	{
		return FindPatternInBuffer(bytes, size, ParsePattern(signature), sigOffset, outMatchCount);
	}

	template <typename Pred>
	static bool CheckMemoryRange(const void* ptr, size_t len, Pred&& pred) noexcept
	{
		if (!ptr || len == 0)
			return false;
		const uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
		const uintptr_t end = start + len;
		if (end < start)
			return false;

		uintptr_t cur = start;
		while (cur < end)
		{
			MEMORY_BASIC_INFORMATION mbi{};
			if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == 0)
				return false;
			if (mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD) != 0)
				return false;
			const DWORD prot = mbi.Protect & 0xFFu;
			if (!pred(prot))
				return false;
			const uintptr_t regEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
			if (regEnd <= cur)
				return false;
			cur = regEnd;
		}
		return true;
	}

	static constexpr bool IsReadableProtection(DWORD baseProt) noexcept
	{
		return baseProt == PAGE_READONLY ||
		       baseProt == PAGE_READWRITE ||
		       baseProt == PAGE_WRITECOPY ||
		       baseProt == PAGE_EXECUTE_READ ||
		       baseProt == PAGE_EXECUTE_READWRITE ||
		       baseProt == PAGE_EXECUTE_WRITECOPY;
	}

	static constexpr bool IsWritableProtection(DWORD baseProt) noexcept
	{
		return baseProt == PAGE_READWRITE ||
		       baseProt == PAGE_WRITECOPY ||
		       baseProt == PAGE_EXECUTE_READWRITE ||
		       baseProt == PAGE_EXECUTE_WRITECOPY;
	}

	static constexpr bool IsExecutableProtection(DWORD baseProt) noexcept
	{
		return baseProt == PAGE_EXECUTE ||
		       baseProt == PAGE_EXECUTE_READ ||
		       baseProt == PAGE_EXECUTE_READWRITE ||
		       baseProt == PAGE_EXECUTE_WRITECOPY;
	}

	// Fast zero-syscall sanity check for live engine heap/object pointers on hot per-frame paths.
	// Rejects null, low guard pages, wraparound, and common MSVC/Windows freed-heap sentinels.
	static bool IsPlausibleUserPtr(const void* ptr, size_t len = 1u) noexcept
	{
		const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
		if (addr < 0x10000u || len == 0u)
			return false;
		const uintptr_t end = addr + len;
		if (end < addr)
			return false;
#if INTPTR_MAX == INT32_MAX
		if (end > 0xFFFEFFFFu)
			return false;
		if (addr == 0xCCCCCCCCu || addr == 0xDDDDDDDDu || addr == 0xFEEEFEEEu || addr == 0xBAADF00Du)
			return false;
#endif
		return true;
	}

	static bool IsReadableMemoryRange(const void* ptr, size_t len) noexcept
	{
		return CheckMemoryRange(ptr, len, [](DWORD prot) noexcept { return IsReadableProtection(prot); });
	}

	static bool IsWritableMemoryRange(const void* ptr, size_t len) noexcept
	{
		return CheckMemoryRange(ptr, len, [](DWORD prot) noexcept { return IsWritableProtection(prot); });
	}

	static bool IsExecutableCodePtr(const void* ptr, size_t len = 1u) noexcept
	{
		return CheckMemoryRange(ptr, len, [](DWORD prot) noexcept { return IsExecutableProtection(prot); });
	}

	static bool TryGetNtHeaders32(
		uintptr_t moduleBase,
		const IMAGE_NT_HEADERS32*& outNt,
		bool isLiveProcess = true,
		size_t bufferBytes = 0) noexcept
	{
		outNt = nullptr;
		if (!moduleBase)
			return false;
		if (!isLiveProcess && bufferBytes > 0 && bufferBytes < sizeof(IMAGE_DOS_HEADER))
			return false;
		if (isLiveProcess && !IsReadableMemoryRange(reinterpret_cast<const void*>(moduleBase), sizeof(IMAGE_DOS_HEADER)))
			return false;

		const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(moduleBase);
		if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x2000)
			return false;

		const size_t ntOffset = static_cast<size_t>(dos->e_lfanew);
		if (!isLiveProcess && bufferBytes > 0 && (ntOffset > bufferBytes || (bufferBytes - ntOffset) < sizeof(IMAGE_NT_HEADERS32)))
			return false;

		const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(moduleBase + ntOffset);
		if (isLiveProcess && !IsReadableMemoryRange(nt, sizeof(IMAGE_NT_HEADERS32)))
			return false;
		if (nt->Signature != IMAGE_NT_SIGNATURE ||
			nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC)
		{
			return false;
		}

		outNt = nt;
		return true;
	}

	static bool IsWithinModuleImage(uintptr_t moduleBase, uintptr_t rva, size_t bytes, bool isLiveProcess = true) noexcept
	{
		const IMAGE_NT_HEADERS32* nt = nullptr;
		if (!TryGetNtHeaders32(moduleBase, nt, isLiveProcess))
			return false;
		const size_t imgSize = static_cast<size_t>(nt->OptionalHeader.SizeOfImage);
		return (rva < imgSize) && (bytes <= (imgSize - rva));
	}

	static bool IsWithinModuleRange(uintptr_t moduleBase, uintptr_t rva, size_t bytes) noexcept
	{
		return IsWithinModuleImage(moduleBase, rva, bytes, true);
	}

	// Hardened scanner operating directly on an in-memory PE module base.
	// Scans committed readable+executable sub-ranges (via VirtualQuery) inside IMAGE_SCN_MEM_EXECUTE sections
	// and requires uniqueness (totalMatches == 1) on fallback scans.
	static int VerifyOffsetInModule(
		uintptr_t moduleBase,
		size_t moduleSize,
		int currentOffset,
		const std::string& signature,
		int sigOffset = 0,
		const char* moduleLabel = nullptr,
		bool allowLog = true)
	{
		if (!moduleBase || moduleSize < sizeof(IMAGE_DOS_HEADER))
			return -1;

		const auto* bytes = reinterpret_cast<const uint8_t*>(moduleBase);
		const std::vector<int> pattern = ParsePattern(signature.c_str());
		if (pattern.empty() || static_cast<uint64_t>(pattern.size()) > moduleSize)
			return -1;
		const size_t patternLen = pattern.size();

		const IMAGE_NT_HEADERS32* nt = nullptr;
		if (!TryGetNtHeaders32(moduleBase, nt, true))
			return -1;

		const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(bytes);
		if (static_cast<uint64_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS32) > moduleSize)
			return -1;

		const IMAGE_SECTION_HEADER* sections = IMAGE_FIRST_SECTION(nt);
		const WORD numSections = nt->FileHeader.NumberOfSections;
		const uint64_t secTableEnd = static_cast<uint64_t>(reinterpret_cast<const uint8_t*>(sections) - bytes) +
			static_cast<uint64_t>(numSections) * sizeof(IMAGE_SECTION_HEADER);
		if (secTableEnd > moduleSize ||
			!IsReadableMemoryRange(sections, static_cast<size_t>(numSections) * sizeof(IMAGE_SECTION_HEADER)))
		{
			return -1;
		}

		auto getSectionExecSize = [](const IMAGE_SECTION_HEADER& sec) noexcept -> uint64_t {
			return (sec.Misc.VirtualSize != 0u)
				? static_cast<uint64_t>(sec.Misc.VirtualSize)
				: static_cast<uint64_t>(sec.SizeOfRawData);
		};

		auto isOffsetInExecSection = [&](size_t rva, size_t len) -> bool {
			for (WORD s = 0; s < numSections; ++s)
			{
				if ((sections[s].Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0)
					continue;
				const uint64_t secVa = sections[s].VirtualAddress;
				const uint64_t secSize = getSectionExecSize(sections[s]);
				if (rva >= secVa && static_cast<uint64_t>(rva) + len <= secVa + secSize)
					return true;
			}
			return false;
		};

		// Fast path: check expected offset first if both pattern and shifted target lie in an executable section.
		const int64_t checkBase = static_cast<int64_t>(currentOffset) - static_cast<int64_t>(sigOffset);
		if (currentOffset >= 0 &&
			static_cast<uint64_t>(currentOffset) < moduleSize &&
			checkBase >= 0 &&
			static_cast<uint64_t>(checkBase) + patternLen <= moduleSize &&
			isOffsetInExecSection(static_cast<size_t>(checkBase), patternLen) &&
			isOffsetInExecSection(static_cast<size_t>(currentOffset), 1u) &&
			IsReadableMemoryRange(bytes + checkBase, patternLen))
		{
			bool match = true;
			for (size_t i = 0; i < patternLen; ++i)
			{
				if (pattern[i] != -1 && bytes[checkBase + i] != static_cast<uint8_t>(pattern[i]))
				{
					match = false;
					break;
				}
			}
			if (match)
				return 0;
		}

		int firstFound = -1;
		int totalMatches = 0;

		for (WORD s = 0; s < numSections; ++s)
		{
			if ((sections[s].Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0)
				continue;

			const uint64_t secVa64 = sections[s].VirtualAddress;
			const uint64_t secSize64 = getSectionExecSize(sections[s]);
			if (secVa64 >= moduleSize || secSize64 < patternLen)
				continue;

			const uint64_t clampedEnd = std::min<uint64_t>(moduleSize, secVa64 + secSize64);
			if (clampedEnd <= secVa64 || (clampedEnd - secVa64) < patternLen)
				continue;

			// Walk committed readable sub-ranges inside the section so a single guard/unmapped page
			// cannot cause the entire .text section to be skipped.
			uintptr_t curAddr = moduleBase + static_cast<uintptr_t>(secVa64);
			const uintptr_t secEndAddr = moduleBase + static_cast<uintptr_t>(clampedEnd);
			while (curAddr < secEndAddr)
			{
				MEMORY_BASIC_INFORMATION mbi{};
				if (VirtualQuery(reinterpret_cast<LPCVOID>(curAddr), &mbi, sizeof(mbi)) == 0)
					break;
				const uintptr_t regEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
				if (regEnd <= curAddr)
					break;
				const uintptr_t chunkEnd = std::min(regEnd, secEndAddr);
				const DWORD baseProt = mbi.Protect & 0xFFu;
				if (mbi.State == MEM_COMMIT &&
					(mbi.Protect & PAGE_GUARD) == 0u &&
					IsReadableProtection(baseProt))
				{
					const size_t chunkLen = static_cast<size_t>(chunkEnd - curAddr);
					if (chunkLen >= patternLen)
					{
						int chunkMatches = 0;
						const int localOffset = FindPatternInBuffer(
							reinterpret_cast<const uint8_t*>(curAddr), chunkLen, pattern, sigOffset, &chunkMatches);
						if (chunkMatches > 0)
						{
							if (totalMatches == 0 && localOffset >= 0 && static_cast<size_t>(localOffset) < chunkLen)
								firstFound = static_cast<int>(curAddr - moduleBase) + localOffset;
							totalMatches += chunkMatches;
						}
					}
				}
				curAddr = chunkEnd;
			}
		}

		if (totalMatches > 1)
		{
			if (allowLog)
			{
				VRLog::Warn("SigScanner: signature in %s is ambiguous (%d executable matches): %s",
					moduleLabel ? moduleLabel : "<module>", totalMatches, signature.c_str());
			}
			return -1;
		}

		return (totalMatches == 1) ? firstFound : -1;
	}

	static int VerifyOffset(const std::string& moduleName, int currentOffset, const std::string& signature, int sigOffset = 0)
	{
		HMODULE hModule = GetModuleHandleA(moduleName.c_str());
		if (!hModule)
			return -1;

		MODULEINFO moduleInfo{};
		if (!GetModuleInformation(GetCurrentProcess(), hModule, &moduleInfo, sizeof(moduleInfo)) ||
			!moduleInfo.lpBaseOfDll || moduleInfo.SizeOfImage < sizeof(IMAGE_DOS_HEADER))
		{
			return -1;
		}

		return VerifyOffsetInModule(
			reinterpret_cast<uintptr_t>(moduleInfo.lpBaseOfDll),
			static_cast<size_t>(moduleInfo.SizeOfImage),
			currentOffset,
			signature,
			sigOffset,
			moduleName.c_str(),
			true);
	}

	// Safely resolves a virtual function pointer at vtable[slotIndex] with readability/executability checks.
	template <typename Fn>
	static Fn ResolveVtableFn(const void* obj, size_t slotIndex, size_t minExecBytes = 1u) noexcept
	{
		if (!obj || !IsReadableMemoryRange(obj, sizeof(void*)))
			return nullptr;
		void* const* vt = *reinterpret_cast<void* const* const*>(obj);
		if (!vt || !IsReadableMemoryRange(vt + slotIndex, sizeof(void*)))
			return nullptr;
		void* fn = vt[slotIndex];
		if (!fn || !IsExecutableCodePtr(fn, minExecBytes))
			return nullptr;
		return reinterpret_cast<Fn>(fn);
	}

	template <typename Fn>
	static Fn ResolveVtableFnByOffset(const void* obj, size_t byteOffset, size_t minExecBytes = 1u) noexcept
	{
		return ResolveVtableFn<Fn>(obj, byteOffset / sizeof(void*), minExecBytes);
	}

	// Lock-free write-once cache of validated (vtable -> fn) pairs for a fixed slot index.
	// Validates each distinct vtable once via VirtualQuery, then resolves in ~2 ns with zero syscalls.
	template <size_t Capacity = 8u>
	class VtableSlotCache
	{
	public:
		template <typename Fn>
		Fn Resolve(const void* obj, size_t slotIndex, size_t minExecBytes = 1u) noexcept
		{
			if (!IsPlausibleUserPtr(obj, sizeof(void*)))
				return nullptr;
			void* const* vt = *reinterpret_cast<void* const* const*>(obj);
			if (!IsPlausibleUserPtr(vt, (slotIndex + 1u) * sizeof(void*)))
				return nullptr;
			const uintptr_t vtAddr = reinterpret_cast<uintptr_t>(vt);
			for (size_t i = 0; i < Capacity; ++i)
			{
				const uintptr_t cachedVt = m_Vtables[i].load(std::memory_order_acquire);
				if (cachedVt == vtAddr && m_Slots[i].load(std::memory_order_relaxed) == slotIndex)
					return reinterpret_cast<Fn>(m_Fns[i].load(std::memory_order_relaxed));
			}
			if (!IsReadableMemoryRange(vt + slotIndex, sizeof(void*)))
				return nullptr;
			void* fn = vt[slotIndex];
			if (!fn || !IsExecutableCodePtr(fn, minExecBytes))
				return nullptr;
			size_t slot = m_NextSlot.load(std::memory_order_relaxed);
			while (slot < Capacity)
			{
				if (m_NextSlot.compare_exchange_weak(slot, slot + 1u, std::memory_order_relaxed))
				{
					m_Slots[slot].store(slotIndex, std::memory_order_relaxed);
					m_Fns[slot].store(reinterpret_cast<uintptr_t>(fn), std::memory_order_relaxed);
					m_Vtables[slot].store(vtAddr, std::memory_order_release);
					break;
				}
			}
			return reinterpret_cast<Fn>(fn);
		}

		template <typename Fn>
		Fn ResolveByOffset(const void* obj, size_t byteOffset, size_t minExecBytes = 1u) noexcept
		{
			if ((byteOffset % sizeof(void*)) != 0u)
				return nullptr;
			return Resolve<Fn>(obj, byteOffset / sizeof(void*), minExecBytes);
		}

	private:
		std::atomic<uintptr_t> m_Vtables[Capacity]{};
		std::atomic<size_t>    m_Slots[Capacity]{};
		std::atomic<uintptr_t> m_Fns[Capacity]{};
		std::atomic<size_t>    m_NextSlot{ 0u };
	};

	// Shared cached PE readable/executable section table for hot-path pointer validation without per-frame VirtualQuery calls.
	class CachedModuleRanges
	{
	public:
		struct Range { uintptr_t start = 0u; uintptr_t end = 0u; };
		struct Snapshot
		{
			uintptr_t base = 0u;
			uintptr_t imageEnd = 0u;
			Range     exec[8]{};
			int       execCount = 0;
			bool      execTruncated = false;
			Range     read[16]{};
			int       readCount = 0;
			bool      readTruncated = false;

			bool IsReadable(const void* ptr, size_t len, bool fallbackVirtualQuery = true) const noexcept
			{
				return CheckPtr(ptr, len, false, fallbackVirtualQuery);
			}

			bool IsCode(const void* ptr, size_t len = 1u, bool fallbackVirtualQuery = true) const noexcept
			{
				return CheckPtr(ptr, len, true, fallbackVirtualQuery);
			}

			template <typename Fn>
			Fn ResolveVtableFn(const void* obj, size_t slotIndex, size_t minExecBytes = 1u, bool fallbackVirtualQuery = true) const noexcept
			{
				if (!IsPlausibleUserPtr(obj, sizeof(void*)))
					return nullptr;
				void* const* vt = *reinterpret_cast<void* const* const*>(obj);
				if (!vt || !IsReadable(vt + slotIndex, sizeof(void*), fallbackVirtualQuery))
					return nullptr;
				void* fn = vt[slotIndex];
				if (!fn || !IsCode(fn, minExecBytes, fallbackVirtualQuery))
					return nullptr;
				return reinterpret_cast<Fn>(fn);
			}

			template <typename Fn>
			Fn ResolveVtableFnByOffset(const void* obj, size_t byteOffset, size_t minExecBytes = 1u, bool fallbackVirtualQuery = true) const noexcept
			{
				return ResolveVtableFn<Fn>(obj, byteOffset / sizeof(void*), minExecBytes, fallbackVirtualQuery);
			}

		private:
			bool CheckPtr(const void* ptr, size_t len, bool execOnly, bool fallbackVirtualQuery) const noexcept
			{
				if (!IsPlausibleUserPtr(ptr, len))
					return false;
				const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
				if (base != 0u && IsRangeWithin(addr, len, base, imageEnd))
					return CheckPodRange(*this, addr, len, execOnly);
				if (!fallbackVirtualQuery)
					return false;
				return execOnly ? IsExecutableCodePtr(ptr, len) : IsReadableMemoryRange(ptr, len);
			}
		};

		Snapshot ReadSnapshot() const noexcept
		{
			Snapshot snap{};
			m_Slot.ReadLatest(snap, 4u);
			return snap;
		}

		void Update(uintptr_t moduleBase)
		{
			if (m_LastAttempted.load(std::memory_order_acquire) == moduleBase)
				return;

			std::lock_guard<std::mutex> lock(m_Mutex);
			if (m_LastAttempted.load(std::memory_order_relaxed) == moduleBase)
				return;

			Snapshot pod{};
			if (moduleBase != 0u)
			{
				MODULEINFO mi{};
				const IMAGE_NT_HEADERS32* nt = nullptr;
				if (GetModuleInformation(GetCurrentProcess(), reinterpret_cast<HMODULE>(moduleBase), &mi, sizeof(mi)) &&
				    mi.lpBaseOfDll == reinterpret_cast<void*>(moduleBase) &&
				    mi.SizeOfImage >= sizeof(IMAGE_DOS_HEADER) &&
				    TryGetNtHeaders32(moduleBase, nt, true))
				{
					const size_t imgSize = std::min<size_t>(
						static_cast<size_t>(mi.SizeOfImage),
						static_cast<size_t>(nt->OptionalHeader.SizeOfImage));
					const uintptr_t imgEnd = moduleBase + imgSize;
					const IMAGE_SECTION_HEADER* sections = IMAGE_FIRST_SECTION(nt);
					const WORD numSections = nt->FileHeader.NumberOfSections;
					const size_t secBytes = static_cast<size_t>(numSections) * sizeof(IMAGE_SECTION_HEADER);
					const uintptr_t secAddr = reinterpret_cast<uintptr_t>(sections);
					if (imgEnd > moduleBase && numSections > 0u &&
					    secAddr >= moduleBase && secAddr + secBytes >= secAddr && secAddr + secBytes <= imgEnd &&
					    IsReadableMemoryRange(sections, secBytes))
					{
						for (WORD s = 0; s < numSections; ++s)
						{
							const DWORD chars = sections[s].Characteristics;
							if ((chars & IMAGE_SCN_MEM_DISCARDABLE) != 0u)
								continue;
							const uint64_t secVa = sections[s].VirtualAddress;
							const uint64_t secSz = std::max<uint64_t>(sections[s].Misc.VirtualSize, sections[s].SizeOfRawData);
							if (secVa >= imgSize || secSz == 0u)
								continue;
							const uintptr_t sStart = moduleBase + static_cast<uintptr_t>(secVa);
							const uintptr_t sEnd = moduleBase + static_cast<uintptr_t>(std::min<uint64_t>(imgSize, secVa + secSz));
							if (sEnd <= sStart)
								continue;

							if ((chars & (IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ)) == (IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ))
							{
								if (pod.execCount < 8) { pod.exec[pod.execCount++] = { sStart, sEnd }; }
								else pod.execTruncated = true;
							}
							if ((chars & IMAGE_SCN_MEM_READ) != 0u)
							{
								if (pod.readCount < 16) { pod.read[pod.readCount++] = { sStart, sEnd }; }
								else pod.readTruncated = true;
							}
						}
						if (pod.execCount > 0 && pod.readCount > 0)
						{
							pod.base = moduleBase;
							pod.imageEnd = imgEnd;
						}
					}
				}
			}

			m_Slot.Write(pod);
			m_LastAttempted.store(moduleBase, std::memory_order_release);
		}

		bool IsReadable(const void* ptr, size_t len, bool fallbackVirtualQuery) const noexcept
		{
			return ReadSnapshot().IsReadable(ptr, len, fallbackVirtualQuery);
		}

		bool IsCode(const void* ptr, size_t len, bool fallbackVirtualQuery) const noexcept
		{
			return ReadSnapshot().IsCode(ptr, len, fallbackVirtualQuery);
		}

		template <typename Fn>
		Fn ResolveVtableFn(const void* obj, size_t slotIndex, size_t minExecBytes = 1u, bool fallbackVirtualQuery = true) const noexcept
		{
			return ReadSnapshot().ResolveVtableFn<Fn>(obj, slotIndex, minExecBytes, fallbackVirtualQuery);
		}

		template <typename Fn>
		Fn ResolveVtableFnByOffset(const void* obj, size_t byteOffset, size_t minExecBytes = 1u, bool fallbackVirtualQuery = true) const noexcept
		{
			return ReadSnapshot().ResolveVtableFnByOffset<Fn>(obj, byteOffset, minExecBytes, fallbackVirtualQuery);
		}

		bool IsRvaInImage(uintptr_t moduleBase, uintptr_t rva, size_t len) const noexcept
		{
			Snapshot pod{};
			if (moduleBase != 0u && len > 0u && m_Slot.ReadLatest(pod, 4u) && pod.base == moduleBase && pod.imageEnd > pod.base)
			{
				const size_t imgSize = static_cast<size_t>(pod.imageEnd - pod.base);
				return (rva < imgSize) && (len <= (imgSize - rva));
			}
			return IsWithinModuleRange(moduleBase, rva, len);
		}

		bool IsRvaInCode(uintptr_t moduleBase, uintptr_t rva, size_t len) const noexcept
		{
			if (moduleBase == 0u || len == 0u)
				return false;
			const uintptr_t addr = moduleBase + rva;
			if (addr < moduleBase || addr + len < addr)
				return false;
			Snapshot pod{};
			if (m_Slot.ReadLatest(pod, 4u) && pod.base == moduleBase)
				return CheckPodRange(pod, addr, len, true);
			return IsWithinModuleRange(moduleBase, rva, len) &&
			       IsExecutableCodePtr(reinterpret_cast<const void*>(addr), len);
		}

	private:
		static bool IsRangeWithin(uintptr_t addr, size_t len, uintptr_t rangeStart, uintptr_t rangeEnd) noexcept
		{
			if (len == 0u || addr < rangeStart || rangeEnd <= rangeStart)
				return false;
			const uintptr_t end = addr + len;
			return (end >= addr) && (end <= rangeEnd);
		}

		static bool CheckPodRange(const Snapshot& pod, uintptr_t addr, size_t len, bool execOnly) noexcept
		{
			if (!IsRangeWithin(addr, len, pod.base, pod.imageEnd))
				return false;
			const Range* ranges = execOnly ? pod.exec : pod.read;
			const int count = execOnly ? pod.execCount : pod.readCount;
			for (int i = 0; i < count; ++i)
			{
				if (IsRangeWithin(addr, len, ranges[i].start, ranges[i].end))
					return true;
			}
			const bool truncated = execOnly ? pod.execTruncated : pod.readTruncated;
			if (!truncated)
				return false;
			const void* ptr = reinterpret_cast<const void*>(addr);
			return execOnly ? (IsExecutableCodePtr(ptr, len) && IsReadableMemoryRange(ptr, 1u)) : IsReadableMemoryRange(ptr, len);
		}

		std::atomic<uintptr_t> m_LastAttempted{ 0u };
		std::mutex             m_Mutex;
		SeqlockSlot<Snapshot>  m_Slot;
	};

	static CachedModuleRanges& ClientRanges() noexcept
	{
		static CachedModuleRanges s_Client;
		return s_Client;
	}

	static CachedModuleRanges& ServerRanges() noexcept
	{
		static CachedModuleRanges s_Server;
		return s_Server;
	}
};
