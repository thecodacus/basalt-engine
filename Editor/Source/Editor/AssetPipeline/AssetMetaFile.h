#pragma once

// The `.meta` sidecar (docs/design/04-AssetSystem.md section 4.1.1): a small
// JSON document next to every source asset that carries the asset's handle,
// type, importer version, import settings and sub-asset handles. It is the
// only place an asset's handle is recorded, which is what makes renaming a
// file together with its `.meta` keep every reference intact.

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	// docs/design/04-AssetSystem.md section 4.1.1. Key order in the file:
	// Format, Version, Handle, Type, ImporterVersion, Settings, SubAssets;
	// `SubAssets` keys are sorted. Pretty printed, two-space indent, trailing
	// newline (Json::WriteFile).
	inline constexpr const char* AssetMetaFormat = "AssetMeta";
	inline constexpr uint32_t AssetMetaVersion = 1;

	// The `.meta` for `path` is `path.meta`: `Assets/Models/Helmet.glb` is
	// described by `Assets/Models/Helmet.glb.meta`.
	[[nodiscard]] std::filesystem::path MetaPathFor(const std::filesystem::path& sourcePath);

	// The source path a `.meta` describes (its own name without the trailing
	// `.meta`).
	[[nodiscard]] std::filesystem::path SourcePathForMeta(std::filesystem::path metaPath);

	struct AssetMetaFile
	{
		AssetHandle Handle = AssetHandle(0);
		AssetType Type = AssetType::None;
		uint32_t ImporterVersion = 1;
		Json::Document Settings = Json::Document::object();
		// Sub-asset key ("<Type>:<Name>", section 4.4.4) to handle. Kept
		// sorted by key on write.
		std::map<std::string, AssetHandle> SubAssets;

		[[nodiscard]] Json::Document ToJson() const;

		// Reads and validates the file. Fails with:
		//   FileNotFound   the file does not exist
		//   CorruptAsset   it is not JSON, is not `Format: "AssetMeta"`, or is
		//                  missing `Handle` or `Type`
		//   VersionTooNew  `Version` is newer than AssetMetaVersion
		// The handle comes back as the value the file recorded, so a handle the
		// caller knows nothing about still round-trips.
		[[nodiscard]] static Result<AssetMetaFile> ReadFile(const std::filesystem::path& path);

		// Pretty prints `ToJson()` to `path`, creating parent directories.
		[[nodiscard]] Result<void> WriteFile(const std::filesystem::path& path) const;

		// The type a source file's extension implies (section 4.1's table,
		// case-insensitive). AssetType::Unknown for anything else.
		[[nodiscard]] static AssetType TypeForExtension(const std::filesystem::path& sourcePath);
	};

	// Every extension the editor imports, in the order the design lists them.
	// Files with any other extension are ignored: no `.meta` is created.
	[[nodiscard]] const std::vector<std::string>& ImportableExtensions();
} // namespace Basalt::Editor
