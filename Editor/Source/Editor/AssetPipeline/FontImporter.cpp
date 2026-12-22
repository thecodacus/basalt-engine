// The font importer, docs/design/04-AssetSystem.md section 4.4.7: a `.ttf` or
// `.otf` becomes a signed-distance atlas, the metrics of the charset and the
// kerning table the text renderer of 06-Renderer.md section 6.13 lays out with.
//
// Rasterising is stb_truetype (ThirdParty/stb), the packing is the shelf packer
// of step 4, and everything here runs on a worker thread: no GPU, no scene.

#include "FontImporter.h"

#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/Font.h"
#include "Basalt/Asset/FontBaker.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "SettingsReader.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// Section 4.4.1's Font row.
		struct FontSettings
		{
			int GlyphPixelSize = 48;
			int SdfSpread = 8;
			bool Latin1 = true; // false is Ascii
			uint32_t AtlasMaxSize = 2048;
		};

		// Section 4.4.1's Font row as the baker takes it.
		FontBakeSettings ToBakeSettings(const FontSettings& settings)
		{
			FontBakeSettings baked;
			baked.GlyphPixelSize = settings.GlyphPixelSize;
			baked.SdfSpread = settings.SdfSpread;
			baked.Charset = settings.Latin1 ? FontCharset::Latin1 : FontCharset::Ascii;
			baked.AtlasMaxSize = settings.AtlasMaxSize;
			return baked;
		}

		// Section 4.4.1's Font row after reading it: a missing key takes the
		// default, an out-of-range value is clamped with a Warn, a wrong JSON type
		// is an Error with the default (all three through SettingsReader).
		FontSettings ReadSettings(const Json::Document& settings, std::string_view assetPath, std::vector<std::string>& warnings)
		{
			static const std::vector<std::string_view> KnownKeys = { "GlyphPixelSize", "SdfSpread", "Charset", "AtlasMaxSize" };
			const SettingsReader reader(settings, assetPath, warnings);
			reader.ReportUnknownKeys(KnownKeys);

			FontSettings result;

			if (const std::optional<int> pixelSize = reader.Integer("GlyphPixelSize"); pixelSize.has_value())
			{
				const int value = *pixelSize;
				if (value < 16 || value > 128)
				{
					reader.Warn("GlyphPixelSize is outside 16-128; clamped");
					result.GlyphPixelSize = std::clamp(value, 16, 128);
				}
				else
				{
					result.GlyphPixelSize = value;
				}
			}

			if (const std::optional<int> spread = reader.Integer("SdfSpread"); spread.has_value())
			{
				const int value = *spread;
				if (value < 2 || value > 32)
				{
					reader.Warn("SdfSpread is outside 2-32; clamped");
					result.SdfSpread = std::clamp(value, 2, 32);
				}
				else
				{
					result.SdfSpread = value;
				}
			}

			const std::string charset = reader.Enum("Charset", "Latin1");
			if (charset != "Ascii" && charset != "Latin1")
			{
				reader.Warn("Charset is not one of Ascii, Latin1; the default is used");
			}
			result.Latin1 = charset != "Ascii";

			if (const std::optional<int> maxSize = reader.Integer("AtlasMaxSize"); maxSize.has_value())
			{
				// One of four sizes. Anything else takes the next larger one, so
				// a request that is too small for the font still gets a chance,
				// and one Warn says the request was not taken literally.
				constexpr int allowedSizes[] = { 512, 1024, 2048, 4096 };
				const int value = *maxSize;
				const int* exact = std::find(allowedSizes, allowedSizes + 4, value);
				if (exact != allowedSizes + 4)
				{
					reader.Warn("AtlasMaxSize is not one of 512, 1024, 2048, 4096; the next larger one is used");
					const int* atLeast =
						std::find_if(allowedSizes, allowedSizes + 4, [value](int candidate) { return candidate >= value; });
					result.AtlasMaxSize = static_cast<uint32_t>(atLeast != allowedSizes + 4 ? *atLeast : allowedSizes[3]);
				}
				else
				{
					result.AtlasMaxSize = static_cast<uint32_t>(value);
				}
			}
			return result;
		}

	} // namespace

	std::span<const std::string_view> FontImporter::GetExtensions() const
	{
		static const std::vector<std::string_view> Extensions = { ".ttf", ".otf" };
		return Extensions;
	}

	Json::Document FontImporter::GetDefaultSettings() const
	{
		// Section 4.4.1's Font row.
		Json::Document settings;
		settings["GlyphPixelSize"] = 48;
		settings["SdfSpread"] = 8;
		settings["Charset"] = "Latin1";
		settings["AtlasMaxSize"] = 2048;
		return settings;
	}

	Result<void> FontImporter::ValidateSettings(const Json::Document& settings) const
	{
		// Reading the settings reports everything section 4.4 asks for, and
		// nothing here fails an import, so validation always succeeds.
		std::vector<std::string> warnings;
		(void)ReadSettings(settings, {}, warnings);
		for (const std::string& warning : warnings)
		{
			BS_CORE_WARN_TAG("Asset", "{}", warning);
		}
		return {};
	}

	Result<ImportResult> FontImporter::Import(const ImportContext& context)
	{
		const Result<std::vector<uint8_t>> source = FileSystem::ReadBytes(context.SourcePath);
		if (source.IsError()) return MakeError(source.GetError().Code, "{}", source.GetError().Message);

		std::vector<std::string> warnings;
		const FontSettings settings = ReadSettings(context.Settings, context.AssetsRelativePath, warnings);

		// Steps 1 to 5 are the engine's baker: the built-in default font of
		// section 4.9 is baked by the same code, so an imported font and the
		// engine's own are the same kind of object.
		const Result<Ref<Font>> baked = BakeFont(source.GetValue(), ToBakeSettings(settings), context.AssetsRelativePath);
		if (baked.IsError()) return MakeError(baked.GetError().Code, "{}", baked.GetError().Message);

		const Result<std::vector<uint8_t>> blob = AssetSerializer::Serialize(*baked.GetValue());
		if (blob.IsError()) return MakeError(blob.GetError().Code, "{}", blob.GetError().Message);

		ImportResult result;
		result.Blob = blob.GetValue();
		result.Warnings = std::move(warnings);
		// Section 4.4.9: a font has no dependencies.
		return result;
	}

} // namespace Basalt::Editor
