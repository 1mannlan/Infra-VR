#pragma once

#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <type_traits>

#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#include <intrin.h>
#endif

// Lock-free single-writer / multi-reader Seqlock slot for trivially copyable POD payloads.
// All payload word transfers use relaxed std::atomic<uint32_t> operations paired with acquire/release fences
// to avoid non-atomic concurrent access UB under C++17.
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 4324)
#endif
template <typename T>
class SeqlockSlot
{
	static_assert(std::is_trivially_copyable_v<T>, "SeqlockSlot<T> requires a trivially copyable POD payload");

	static constexpr size_t kWordCount = (sizeof(T) + sizeof(uint32_t) - 1u) / sizeof(uint32_t);

public:
	void Write(const T& value) noexcept
	{
#ifdef _DEBUG
		const bool alreadyWriting = m_WritingDebug.exchange(true, std::memory_order_acq_rel);
		assert(!alreadyWriting && "Concurrent Write() on SPSC SeqlockSlot<T> — serialize writers or use MutexSlot<T>");
#endif
		uint32_t localWords[kWordCount]{};
		std::memcpy(localWords, &value, sizeof(T));

		const uint32_t seq0 = m_Seq.load(std::memory_order_relaxed);
		// Odd sequence marks a write in progress; skip 0 on wrap so 0 stays sentinel for empty.
		m_Seq.store(seq0 + 1u, std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_release);

		for (size_t i = 0; i < kWordCount; ++i)
			m_Words[i].store(localWords[i], std::memory_order_relaxed);

		uint32_t nextSeq = seq0 + 2u;
		if (nextSeq == 0u)
			nextSeq = 2u;
		m_Seq.store(nextSeq, std::memory_order_release);
#ifdef _DEBUG
		m_WritingDebug.store(false, std::memory_order_release);
#endif
	}

	bool TryRead(T& out) const noexcept
	{
		uint32_t seq = 0u;
		return TryReadOnce(out, seq);
	}

	bool ReadLatest(T& out, uint32_t maxSpins = 64u) const noexcept
	{
		for (uint32_t spin = 0; spin < maxSpins; ++spin)
		{
			uint32_t seq = 0u;
			if (TryReadOnce(out, seq))
				return true;
			if (seq == 0u)
				return false;
			PauseCpu();
		}
		return false;
	}

private:
	bool TryReadOnce(T& out, uint32_t& outSeq) const noexcept
	{
		const uint32_t s1 = m_Seq.load(std::memory_order_acquire);
		outSeq = s1;
		if ((s1 & 1u) != 0u || s1 == 0u)
			return false;

		uint32_t localWords[kWordCount]{};
		for (size_t i = 0; i < kWordCount; ++i)
			localWords[i] = m_Words[i].load(std::memory_order_relaxed);

		std::atomic_thread_fence(std::memory_order_acquire);
		const uint32_t s2 = m_Seq.load(std::memory_order_relaxed);
		if (s1 != s2)
			return false;

		std::memcpy(&out, localWords, sizeof(T));
		return true;
	}

	static void PauseCpu() noexcept
	{
#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
		_mm_pause();
#endif
	}

	alignas(64) std::atomic<uint32_t> m_Seq{ 0u };
	alignas(alignof(T) > alignof(uint32_t) ? alignof(T) : alignof(uint32_t)) std::array<std::atomic<uint32_t>, kWordCount> m_Words{};
#ifdef _DEBUG
	std::atomic<bool> m_WritingDebug{ false };
#endif
};

// Simple mutex-guarded snapshot slot for non-realtime threads (supports any copyable type).
template <typename T>
class MutexSlot
{
public:
	void Write(const T& value)
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Value = value;
		m_HasValue = true;
	}

	void Clear()
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Value = T{};
		m_HasValue = false;
	}

	bool Read(T& out) const
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		if (!m_HasValue)
			return false;
		out = m_Value;
		return true;
	}

	template <typename Fn>
	void Update(Fn&& fn)
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		fn(m_Value);
		m_HasValue = true;
	}

private:
	mutable std::mutex m_Mutex;
	T                  m_Value{};
	bool               m_HasValue = false;
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
