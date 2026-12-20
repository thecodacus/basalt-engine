// The material importer, docs/design/04-AssetSystem.md section 4.4.5: a `.mat`
// file becomes one `Material` whose parameters are the file's own document,
// validated and migrated on the way in.
//
// The file and the runtime blob are the same document (AssetSerializer's
// MaterialDocument), so what the editor shows and what the renderer draws cannot
// drift. The importer has no settings (section 4.4.1) and does not use the
// derived-data cache: reading and parsing a small JSON file is cheaper than
// writing a cache entry for it.

#pragma once

#include "Importer.h"

#include <span>
#include <string_view>

namespace Basalt::Editor
{
	class MaterialImporter final : public Importer
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::Material; }
		[[nodiscard]] std::span<const std::string_view> GetExtensions() const override;
		[[nodiscard]] uint32_t GetVersion() const override { return 1; }
		[[nodiscard]] Json::Document GetDefaultSettings() const override;
		[[nodiscard]] Result<void> ValidateSettings(const Json::Document& settings) const override;
		[[nodiscard]] bool UsesDerivedDataCache() const override { return false; }

		[[nodiscard]] Result<ImportResult> Import(const ImportContext& context) override;
	};
} // namespace Basalt::Editor
