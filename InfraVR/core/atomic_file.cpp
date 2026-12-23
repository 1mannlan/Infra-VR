#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "atomic_file.h"

#include <atomic>
#include <cstdint>
#include <cstdio>

namespace VRFile
{
	namespace
	{
		std::atomic<uint32_t> g_TempSeq{ 0u };

		bool IsTransientSharingError(DWORD err) noexcept
		{
			return err == ERROR_SHARING_VIOLATION ||
			       err == ERROR_ACCESS_DENIED ||
			       err == ERROR_LOCK_VIOLATION;
		}
	}

	bool AtomicWriteFileW(const std::filesystem::path& targetPath, std::string_view content)
	{
		if (targetPath.empty())
			return false;

		std::error_code ec;
		const std::filesystem::path parent = targetPath.parent_path();
		if (!parent.empty())
			std::filesystem::create_directories(parent, ec);

		const DWORD pid = GetCurrentProcessId();
		const uint32_t seq = g_TempSeq.fetch_add(1u, std::memory_order_relaxed);
		wchar_t suffix[48]{};
		_snwprintf_s(suffix, _TRUNCATE, L".tmp.%lu.%u", static_cast<unsigned long>(pid), static_cast<unsigned>(seq));

		std::filesystem::path tmpPath = targetPath;
		tmpPath += suffix;

		HANDLE hFile = CreateFileW(
			tmpPath.c_str(),
			GENERIC_WRITE,
			0,
			nullptr,
			CREATE_ALWAYS,
			FILE_ATTRIBUTE_NORMAL,
			nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return false;

		const char* ptr = content.data();
		size_t remaining = content.size();
		bool writeOk = true;
		while (remaining > 0)
		{
			const DWORD chunk = (remaining > 0x40000000u) ? 0x40000000u : static_cast<DWORD>(remaining);
			DWORD written = 0;
			if (!WriteFile(hFile, ptr, chunk, &written, nullptr) || written == 0)
			{
				writeOk = false;
				break;
			}
			ptr += written;
			remaining -= written;
		}

		if (writeOk && !FlushFileBuffers(hFile))
			writeOk = false;
		CloseHandle(hFile);

		if (!writeOk)
		{
			DeleteFileW(tmpPath.c_str());
			return false;
		}

		for (int attempt = 0; attempt < 5; ++attempt)
		{
			if (MoveFileExW(tmpPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
				return true;
			if (!IsTransientSharingError(GetLastError()))
				break;
			Sleep(10u * static_cast<DWORD>(attempt + 1));
		}

		DeleteFileW(tmpPath.c_str());
		return false;
	}
}
