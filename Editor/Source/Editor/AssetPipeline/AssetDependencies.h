// Dependency extraction (docs/design/04-AssetSystem.md section 4.4.9).
//
// The dependency graph of a project answers "what breaks if this asset
// changes?" without loading anything: the importer reports an asset's
// dependencies when it imports one, and section 4.3.1 step 4 also scans the
// JSON asset types at every Refresh, so `asset.info` and the exporter see the
// graph for a file that has never been imported.
#pragma once

#include "Basalt/Asset/AssetTypes.h"

#include <filesystem>
#include <vector>

namespace Basalt
{
	struct MaterialParameters;
}

namespace Basalt::Editor
{
	// Section 4.4.9: for a Material the dependencies are its five map fields.
	std::vector<AssetHandle> MaterialMapDependencies(const MaterialParameters& parameters);

	// The dependencies a JSON asset declares, read from the file without loading
	// it: the map fields for a Material, and every non-zero reflected
	// AssetHandle field of every component for a Scene or a Prefab.
	//
	// An empty vector means "no dependencies", which is also the answer for a
	// type with none (a Script, a Texture2D, an AudioClip) and for a file that
	// cannot be parsed -- the import reports a parse error with the message of
	// section 4.4.5, so a scan that guessed here would only disagree with it.
	std::vector<AssetHandle> ScanJsonDependencies(AssetType type, const std::filesystem::path& sourcePath);
} // namespace Basalt::Editor
