// The texture importer, docs/design/04-AssetSystem.md section 4.4.2: read the
// settings, resolve `Usage = Auto` from the file name, and hand the bytes to the
// shared pixel pipeline of TextureAssets.h.
//
// The importer produces the `ETEX` blob of section 4.6.2; it never touches the
// registry or the GPU.

#pragma once

#include "Importer.h"
#include "TextureAssets.h"

#include <span>
#include <string_view>

namespace Basalt::Editor
{
	class TextureImporter final : public Importer
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::Texture2D; }
		[[nodiscard]] std::span<const std::string_view> GetExtensions() const override;
		[[nodiscard]] uint32_t GetVersion() const override { return 1; }
		[[nodiscard]] Json::Document GetDefaultSettings() const override;
		[[nodiscard]] Result<void> ValidateSettings(const Json::Document& settings) const override;

		[[nodiscard]] Result<ImportResult> Import(const ImportContext& context) override;
	};
} // namespace Basalt::Editor
