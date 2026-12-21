// The prefab importer, docs/design/04-AssetSystem.md section 4.4 and
// 05-ECS-Scene.md section 5.6: a `.prefab` file becomes one `Prefab` asset whose
// document is the file's own JSON plus the prefab-local ID of its root.
//
// Like the scene importer this type holds the document and nothing else --
// `Scene::InstantiatePrefab` is what turns it into entities -- and it uses no
// derived-data cache, because parsing a small JSON file costs less than writing
// a cache entry for it.

#pragma once

#include "Importer.h"

#include <span>
#include <string_view>

namespace Basalt::Editor
{
	class PrefabImporter final : public Importer
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::Prefab; }
		[[nodiscard]] std::span<const std::string_view> GetExtensions() const override;
		[[nodiscard]] uint32_t GetVersion() const override { return 1; }
		[[nodiscard]] Json::Document GetDefaultSettings() const override;
		[[nodiscard]] Result<void> ValidateSettings(const Json::Document& settings) const override;
		[[nodiscard]] bool UsesDerivedDataCache() const override { return false; }

		[[nodiscard]] Result<ImportResult> Import(const ImportContext& context) override;
	};
} // namespace Basalt::Editor
