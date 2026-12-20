// The script importer, docs/design/04-AssetSystem.md section 4.4.8: a `.lua`
// file is syntax-checked in a scratch Lua state and its `Properties` table
// becomes the schema the inspector, the RPC surface and (later) the VM read.
//
// A script with errors still imports: the blob carries the source and the error
// list, so the editor can show them and the runtime creates no instance from the
// asset (section 4.4.8 step 6).

#pragma once

#include "Importer.h"

#include <span>
#include <string_view>

namespace Basalt::Editor
{
	class ScriptImporter final : public Importer
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::Script; }
		[[nodiscard]] std::span<const std::string_view> GetExtensions() const override;
		[[nodiscard]] uint32_t GetVersion() const override { return 1; }
		[[nodiscard]] Json::Document GetDefaultSettings() const override;
		[[nodiscard]] Result<void> ValidateSettings(const Json::Document& settings) const override;
		// A text source like a material document: parsing and running it costs
		// less than hashing it and reading a cache entry back.
		[[nodiscard]] bool UsesDerivedDataCache() const override { return false; }

		[[nodiscard]] Result<ImportResult> Import(const ImportContext& context) override;
	};
} // namespace Basalt::Editor
