// AssetMetadata, one registry entry per asset, docs/design/04-AssetSystem.md
// section 4.2.3.
//
// The manager owns one of these per known handle, whether or not the asset is
// loaded: a .meta file, a pak entry or a built-in all end up as a metadata
// record, and the record is what the queries (FindAssetByPath, GetAssetType,
// the inspector) read without loading anything.

#pragma once

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstdint>
#include <string>

namespace Basalt
{
	enum class AssetState : uint8_t
	{
		NotLoaded = 0, // known, not imported or loaded yet
		Importing = 1, // an import job is running (editor only)
		Loaded = 2,    // the object is in the cache
		Failed = 3,    // the last import or load failed
		Missing = 4    // the .meta or TOC entry exists, the source file is gone
	};

	struct AssetMetadata
	{
		AssetHandle Handle = AssetHandle(0);
		AssetType Type = AssetType::None;

		// Assets-relative with "/" separators, "<parent>#<key>" for a
		// sub-asset and "engine://..." for a built-in (section 4.2.3).
		std::string Path;

		// The owning asset for a sub-asset, 0 otherwise.
		AssetHandle Parent = AssetHandle(0);
		std::string SubAssetKey;

		uint32_t ImporterVersion = 0;

		// Import settings with the defaults filled in. Editor only: empty at
		// runtime, where there are no importers.
		Json::Document Settings = Json::Document::object();

		// XXH3-64 of the source file at the last import (editor only).
		uint64_t SourceHash = 0;

		AssetState State = AssetState::NotLoaded;
		std::string LastError;
	};
}
