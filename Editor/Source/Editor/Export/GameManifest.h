// The game manifest of Docs/design/12-Export.md section 12.4: the one file an
// exported game reads for its configuration, written from the project file.
#pragma once

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <functional>
#include <string>

namespace Basalt::Editor
{
	struct ProjectFile;
}

namespace Basalt
{
	// Builds the manifest of 12-Export.md section 12.4.
	//
	// `scenePath` turns an asset handle into the assets-relative path the pak
	// carries, and `engineVersion` is the exporting editor's version.
	//
	// The six settings sections are copied over the defaults below: the project
	// wins where it has a value, and a section the project never touched keeps
	// the documented default, so the manifest is readable on its own. The
	// editor's own `Test` and `Export` sections are not copied (section 12.4).
	[[nodiscard]] Result<Json::Document> BuildGameManifest(
		const Editor::ProjectFile& file, const std::function<std::string(AssetHandle)>& scenePath, std::string_view engineVersion);

	// `com.<company>.<name>` with both lowercased and stripped to [a-z0-9]
	// (12-Export.md section 12.4, the `Identifier` row).
	[[nodiscard]] std::string DefaultBundleIdentifier(std::string_view company, std::string_view name);
} // namespace Basalt
