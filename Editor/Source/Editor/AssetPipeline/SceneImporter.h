// The scene importer, docs/design/04-AssetSystem.md section 4.2.2 and
// 04-AssetSystem.md section 4.4: a `.scene` file becomes one `SceneAsset` whose
// document is the file's own JSON.
//
// The importer holds the document and nothing else. `SceneSerializer` turns it
// into a `Scene` on load and runs the format migrations of
// 03-CoreSystems.md section 3.11 on the way in, so the editor's scene, the
// runtime's scene and the exporter's copy of the file cannot drift.
//
// Like the material importer this type has no settings and does not use the
// derived-data cache: parsing a small JSON file costs less than writing a cache
// entry for it.

#pragma once

#include "Importer.h"

#include <span>
#include <string_view>

namespace Basalt::Editor
{
	class SceneImporter final : public Importer
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::Scene; }
		[[nodiscard]] std::span<const std::string_view> GetExtensions() const override;
		[[nodiscard]] uint32_t GetVersion() const override { return 1; }
		[[nodiscard]] Json::Document GetDefaultSettings() const override;
		[[nodiscard]] Result<void> ValidateSettings(const Json::Document& settings) const override;
		[[nodiscard]] bool UsesDerivedDataCache() const override { return false; }

		[[nodiscard]] Result<ImportResult> Import(const ImportContext& context) override;
	};
} // namespace Basalt::Editor
