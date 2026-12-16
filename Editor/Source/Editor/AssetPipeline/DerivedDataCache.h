// The derived-data cache, docs/design/04-AssetSystem.md section 4.5: the blob
// an importer produced, cached on disk so a re-import of an unchanged asset
// does not run the importer again. Everything here is regenerable and
// git-ignored; deleting the folder is always safe.
//
// Two halves of the section: the key, which is an xxHash3-64 over everything
// that affects the output, and the entry file, which holds the importer's
// blobs with a hash of each so a truncated or edited file is detected.

#pragma once

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	// Section 4.5: bump to invalidate every entry on disk.
	inline constexpr uint32_t DerivedDataVersion = 1;

	// The magic of an entry file, section 4.5's layout.
	inline constexpr const char* DerivedDataMagic = "EDDC";

	// Everything the key is computed from (section 4.5's table).
	struct DerivedDataKeyInputs
	{
		// 4.2.1's value.
		AssetType Type = AssetType::None;
		// The importer's GetVersion().
		uint32_t ImporterVersion = 0;
		// XXH3-64 of the source file's bytes (FileSystem::HashFile).
		uint64_t SourceHash = 0;
		// `Settings.dump()` of the `.meta`, compact. A view, so the string has
		// to outlive the call.
		std::string_view SettingsJson = {};
		// The `SubAssets` map as compact JSON with sorted keys; empty for
		// everything but a Model.
		std::string_view SubAssetMapJson = {};
	};

	// XXH3-64, seed 0, over the field sequence of section 4.5 in little-endian
	// order with no padding.
	[[nodiscard]] uint64_t ComputeDerivedDataKey(const DerivedDataKeyInputs& inputs);

	// One importer output. `Key` is the sub-asset key, empty for the main asset.
	struct DerivedDataBlob
	{
		AssetHandle Handle;
		AssetType Type = AssetType::None;
		std::string Key;
		std::vector<uint8_t> Data;
	};

	// `<directory>/<first two hex chars of the key>/<key as 16 hex chars>.bin`.
	[[nodiscard]] std::filesystem::path DerivedDataPathFor(const std::filesystem::path& directory, uint64_t key);

	// What a read found. `Corrupt` means the entry failed a check of section
	// 4.5 and has already been deleted.
	enum class DerivedDataReadResult
	{
		// The entry existed and every check passed; `blobs` holds its contents.
		Hit,
		// No entry, or the folder does not exist yet.
		Miss,
		// The entry existed but failed a check; it was deleted and the reason
		// was logged as one Warn.
		Corrupt,
	};

	// Reads and writes entry files. Section 4.5: one writer per key, because
	// there is one import job per handle, so the class keeps no lock of its
	// own. A write failure is a Warn and the import still succeeds.
	class DerivedDataCache
	{
	public:
		// `directory` is `<Project>/Cache/DerivedData`, or `<EditorBinaryDir>/
		// EngineCache` for engine resources (section 4.6.4). It does not have
		// to exist yet.
		explicit DerivedDataCache(std::filesystem::path directory) : m_Directory(std::move(directory)) {}

		const std::filesystem::path& GetDirectory() const { return m_Directory; }

		// Appends every blob whose entry passed the checks of section 4.5 to
		// `blobs` and returns Hit. A corrupt entry is deleted first and returns
		// Corrupt; a missing one returns Miss.
		[[nodiscard]] DerivedDataReadResult Read(uint64_t key, std::vector<DerivedDataBlob>& blobs);

		// Writes the entry through a temporary file and renames it over the
		// target, so a crash never leaves a half entry behind. Returns an error
		// when the write failed; the caller imports anyway.
		[[nodiscard]] Result<void> Write(uint64_t key, std::span<const DerivedDataBlob> blobs);

		// Deletes every entry. Returns how many files were removed. This is
		// what `project.clearCache` calls (section 4.5).
		[[nodiscard]] Result<uint32_t> Clear();

	private:
		std::filesystem::path m_Directory;
	};
} // namespace Basalt::Editor
