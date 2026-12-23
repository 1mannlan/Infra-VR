#pragma once

#include <filesystem>
#include <string_view>

namespace VRFile
{
	// Writes content atomically to targetPath using a PID/sequence-unique temporary file,
	// FlushFileBuffers, and MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH.
	bool AtomicWriteFileW(const std::filesystem::path& targetPath, std::string_view content);
}
