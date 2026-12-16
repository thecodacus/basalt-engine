// The model manifest, docs/design/04-AssetSystem.md section 4.6.2's `EMDL`.
//
// A model asset has no runtime class: it is a container whose sub-assets are
// the real assets (section 4.2). The manifest is what its derived-data cache
// entry holds, so a re-import can be checked against what the last one produced
// without unpacking every sub-asset blob. It is editor-only and never packed
// (section 4.6.1 item 6).

#pragma once

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Result.h"

#include <span>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	struct ModelManifestEntry
	{
		AssetHandle Handle = AssetHandle(0);
		AssetType Type = AssetType::None;
		// The sub-asset key, "<Type>:<Name>" (section 4.4.4).
		std::string Key;
	};

	[[nodiscard]] Result<std::vector<uint8_t>> WriteModelManifest(std::span<const ModelManifestEntry> entries);

	[[nodiscard]] Result<std::vector<ModelManifestEntry>> ReadModelManifest(std::span<const uint8_t> blob);
} // namespace Basalt::Editor
