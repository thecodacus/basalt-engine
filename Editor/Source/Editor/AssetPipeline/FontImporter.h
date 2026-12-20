// The font importer, docs/design/04-AssetSystem.md section 4.4.7: a `.ttf` or
// `.otf` becomes a signed-distance atlas, the metrics of the charset and the
// kerning table the text renderer of 06-Renderer.md section 6.13 lays out with.
//
// Rasterising is stb_truetype (ThirdParty/stb), the packing is the shelf packer
// of step 4, and everything here runs on a worker thread: no GPU, no scene.

#pragma once

#include "Importer.h"

#include <span>
#include <string_view>

namespace Basalt::Editor
{
	class FontImporter final : public Importer
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::Font; }
		[[nodiscard]] std::span<const std::string_view> GetExtensions() const override;
		[[nodiscard]] uint32_t GetVersion() const override { return 1; }
		[[nodiscard]] Json::Document GetDefaultSettings() const override;
		[[nodiscard]] Result<void> ValidateSettings(const Json::Document& settings) const override;

		[[nodiscard]] Result<ImportResult> Import(const ImportContext& context) override;
	};
} // namespace Basalt::Editor
