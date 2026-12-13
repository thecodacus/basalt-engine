// Pak writer, docs/design/04-AssetSystem.md section 4.6.3. The writer lives
// in Basalt so the tests can use it; the exporter uses it later.
//
// The output is byte-identical for identical inputs: no timestamps, a fixed
// compression level and sorted entries.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace Basalt
{
	// One entry to write (04 section 4.6.3). Handle and Type are raw values
	// because Basalt/FileSystem sits below Basalt/Asset. A raw-file entry
	// (Type == 0, Store true) uses the handle XXH3-64(Path) |
	// 0x8000000000000000, which the caller computes; it can't collide with an
	// asset handle because the UUID generator never sets the top bit.
	struct PakInput
	{
		uint64_t Handle = 0;
		uint32_t Type = 0; // AssetType value; 0 (None) for raw-file entries
		std::string Path;  // assets-relative, UTF-8, forward slashes
		std::span<const uint8_t> Blob;
		bool Store = false; // true: stored uncompressed (audio, streaming)
	};

	class PakWriter
	{
	public:
		// Writes the pak atomically: a sibling temp file, then a rename over
		// the target. Duplicate handles are a programming error.
		static Result<void> Write(const std::filesystem::path& outPath, std::span<const PakInput> inputs);
	};
}
