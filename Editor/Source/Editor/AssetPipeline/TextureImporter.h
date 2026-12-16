// The texture importer, docs/design/04-AssetSystem.md section 4.4.2: decode a
// 2D image with stb, resolve `Usage = Auto` from the file name, apply `MaxSize`
// and build the mip chain in the space the format implies.
//
// The importer produces the `ETEX` blob of section 4.6.2; it never touches the
// registry or the GPU.

#pragma once

#include "Importer.h"

namespace Basalt::Editor
{
	// How the texels are interpreted, section 4.4.2 step 2. Resolved from the
	// setting or from the file name.
	enum class TextureUsage : uint8_t
	{
		Auto = 0,
		Color = 1,
		Data = 2,
		NormalMap = 3,
	};

	// Section 4.4.2 step 2: the file stem, lowercased, decides `Auto`.
	[[nodiscard]] TextureUsage ResolveUsageFromName(std::string_view fileStem);

	class TextureImporter final : public Importer
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::Texture2D; }
		[[nodiscard]] std::span<const std::string_view> GetExtensions() const override;
		[[nodiscard]] uint32_t GetVersion() const override { return 1; }
		[[nodiscard]] Json::Document GetDefaultSettings() const override;
		[[nodiscard]] Result<void> ValidateSettings(const Json::Document& settings) const override;

		[[nodiscard]] Result<ImportResult> Import(const ImportContext& context) override;

		// The sRGB transfer function of section 4.4.2 step 6, both directions.
		[[nodiscard]] static float SrgbToLinear(float value);
		[[nodiscard]] static float LinearToSrgb(float linear);
	};
} // namespace Basalt::Editor
