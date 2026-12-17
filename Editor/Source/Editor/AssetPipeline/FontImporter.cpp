// The font importer, docs/design/04-AssetSystem.md section 4.4.7: a `.ttf` or
// `.otf` becomes a signed-distance atlas, the metrics of the charset and the
// kerning table the text renderer of 06-Renderer.md section 6.13 lays out with.
//
// Rasterising is stb_truetype (ThirdParty/stb), the packing is the shelf packer
// of step 4, and everything here runs on a worker thread: no GPU, no scene.

#include "FontImporter.h"

#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/Font.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "SettingsReader.h"

#include <stb_truetype.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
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

		// Section 4.4.1's Font row defines the charset: Ascii is U+0020 to U+007E
		// and Latin-1 adds U+00A0 to U+00FF. The C1 controls in between are not
		// text, so neither charset includes them.
		constexpr uint32_t AsciiFirst = 0x20;
		constexpr uint32_t AsciiLast = 0x7E;
		constexpr uint32_t Latin1First = 0xA0;
		constexpr uint32_t Latin1Last = 0xFF;

		// The SDF parameters of section 4.4.7 step 3.
		constexpr uint8_t SdfOnEdge = 128;

		// Step 4: the atlas starts small and doubles.
		constexpr uint32_t AtlasStartSize = 256;
		constexpr uint32_t AtlasGap = 1;

		// The codepoints of the chosen charset. U+003F is in both, which is what
		// makes step 3's "the font has to have a '?'" a check on the font and not
		// on the charset.
		std::vector<uint32_t> CharsetCodepoints(bool latin1)
		{
			std::vector<uint32_t> codepoints;
			for (uint32_t codepoint = AsciiFirst; codepoint <= AsciiLast; ++codepoint)
				codepoints.push_back(codepoint);
			if (latin1)
			{
				for (uint32_t codepoint = Latin1First; codepoint <= Latin1Last; ++codepoint)
					codepoints.push_back(codepoint);
			}
			return codepoints;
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

		// One rasterised codepoint before it is packed: its SDF bytes and where
		// they sit relative to the pen.
		struct RasterisedGlyph
		{
			uint32_t Codepoint = 0;
			Glyph Metric{};
			std::vector<uint8_t> Pixels;
		};

		// Step 3. A codepoint the font has no mapping for is skipped; a codepoint
		// it maps to an empty glyph (a space) keeps its metrics and no pixels.
		std::vector<RasterisedGlyph> Rasterise(const stbtt_fontinfo& info, float scale, const FontSettings& settings)
		{
			std::vector<RasterisedGlyph> glyphs;
			const float pixelDistScale = 128.0f / static_cast<float>(settings.SdfSpread);
			for (const uint32_t codepoint : CharsetCodepoints(settings.Latin1))
			{
				if (stbtt_FindGlyphIndex(&info, static_cast<int>(codepoint)) == 0) continue;

				RasterisedGlyph rasterised;
				rasterised.Codepoint = codepoint;

				int advanceWidth = 0;
				int leftSideBearing = 0;
				stbtt_GetCodepointHMetrics(&info, static_cast<int>(codepoint), &advanceWidth, &leftSideBearing);
				rasterised.Metric.Codepoint = codepoint;
				rasterised.Metric.Advance = static_cast<float>(advanceWidth) * scale;
				rasterised.Metric.Bearing = { static_cast<float>(leftSideBearing) * scale, 0.0f };

				int width = 0;
				int height = 0;
				int xOffset = 0;
				int yOffset = 0;
				unsigned char* pixels = stbtt_GetCodepointSDF(&info, scale, static_cast<int>(codepoint), settings.SdfSpread, SdfOnEdge,
					pixelDistScale, &width, &height, &xOffset, &yOffset);
				if (pixels == nullptr)
				{
					// An empty glyph: no bitmap, but the advance still counts.
					glyphs.push_back(std::move(rasterised));
					continue;
				}

				rasterised.Pixels.assign(pixels, pixels + static_cast<size_t>(width) * static_cast<size_t>(height));
				stbtt_FreeSDF(pixels, nullptr);
				rasterised.Metric.Size = { static_cast<float>(width), static_cast<float>(height) };
				// stb reports the origin of the padded bitmap from the pen, +Y
				// down, which is exactly what Glyph::Bearing asks for.
				rasterised.Metric.Bearing = { static_cast<float>(xOffset), static_cast<float>(yOffset) };
				glyphs.push_back(std::move(rasterised));
			}
			return glyphs;
		}

		// The atlas one packing pass writes into.
		struct PackedAtlas
		{
			uint32_t Width = 0;
			uint32_t Height = 0;
			std::vector<uint8_t> Pixels;
		};

		// Step 4's candidate atlas sizes: 256x256 to start, then the smaller
		// side doubles, up to AtlasMaxSize. Each is tried in turn, because a
		// glyph already placed keeps the UV of the atlas it was placed in.
		std::vector<std::pair<uint32_t, uint32_t>> AtlasSizes(uint32_t maxSize)
		{
			std::vector<std::pair<uint32_t, uint32_t>> sizes;
			uint32_t width = AtlasStartSize;
			uint32_t height = AtlasStartSize;
			while (true)
			{
				sizes.emplace_back(width, height);
				if (width >= maxSize && height >= maxSize) return sizes;
				if (height <= width)
					height = std::min(maxSize, height * 2);
				else
					width = std::min(maxSize, width * 2);
			}
		}

		// One shelf-packing pass: tallest first, left to right, a 1-pixel gap,
		// and a new row whenever the current one is full. Empty when the glyphs
		// do not fit, which is what makes the caller try the next size.
		std::optional<PackedAtlas> PackInto(std::vector<RasterisedGlyph>& glyphs, uint32_t width, uint32_t height)
		{
			// A stable sort: the same font gives the same atlas every time.
			std::stable_sort(glyphs.begin(), glyphs.end(),
				[](const RasterisedGlyph& left, const RasterisedGlyph& right) { return left.Metric.Size.y > right.Metric.Size.y; });

			PackedAtlas atlas;
			atlas.Width = width;
			atlas.Height = height;
			// Everything starts as "far outside": 0 is below the on-edge value,
			// so an unpadded texel between two glyphs can never be sampled as
			// ink.
			atlas.Pixels.assign(static_cast<size_t>(width) * height, 0);

			uint32_t penX = 0;
			uint32_t penY = 0;
			uint32_t rowHeight = 0;

			for (RasterisedGlyph& glyph : glyphs)
			{
				const uint32_t glyphWidth = static_cast<uint32_t>(glyph.Metric.Size.x);
				const uint32_t glyphHeight = static_cast<uint32_t>(glyph.Metric.Size.y);
				// A space: no bitmap, but its metrics are already recorded.
				if (glyph.Pixels.empty()) continue;

				if (penX + glyphWidth > width || penY + glyphHeight > height)
				{
					penY += rowHeight + AtlasGap;
					penX = 0;
					rowHeight = 0;
					if (penY + glyphHeight > height) return std::nullopt;
				}

				for (uint32_t row = 0; row < glyphHeight; ++row)
				{
					const size_t destination = (static_cast<size_t>(penY + row) * width) + penX;
					const uint8_t* source = glyph.Pixels.data() + static_cast<size_t>(row) * glyphWidth;
					std::copy_n(source, glyphWidth, atlas.Pixels.begin() + static_cast<ptrdiff_t>(destination));
				}

				const float atlasWidth = static_cast<float>(width);
				const float atlasHeight = static_cast<float>(height);
				glyph.Metric.AtlasUV = { static_cast<float>(penX) / atlasWidth, static_cast<float>(penY) / atlasHeight,
					static_cast<float>(penX + glyphWidth) / atlasWidth, static_cast<float>(penY + glyphHeight) / atlasHeight };

				penX += glyphWidth + AtlasGap;
				rowHeight = std::max(rowHeight, glyphHeight);
			}

			// The whole atlas, empty rows included: section 4.6.2 declares its
			// width and height and stores width*height bytes, and the upload of
			// M5.1 wants exactly that many texels.
			return atlas;
		}

		// Steps 4 for real: the smallest atlas that holds every glyph, or nothing
		// when even the largest does not.
		std::optional<PackedAtlas> PackGlyphs(std::vector<RasterisedGlyph>& glyphs, uint32_t maxSize)
		{
			for (const auto& [width, height] : AtlasSizes(maxSize))
			{
				std::optional<PackedAtlas> packed = PackInto(glyphs, width, height);
				if (packed.has_value()) return packed;
			}
			return std::nullopt;
		}

		// Step 5: every pair of included codepoints, in pixels.
		std::map<uint64_t, float> KerningTable(const stbtt_fontinfo& info, float scale, const std::vector<RasterisedGlyph>& glyphs)
		{
			std::map<uint64_t, float> kerning;
			for (const RasterisedGlyph& left : glyphs)
			{
				for (const RasterisedGlyph& right : glyphs)
				{
					const int advance =
						stbtt_GetCodepointKernAdvance(&info, static_cast<int>(left.Codepoint), static_cast<int>(right.Codepoint));
					if (advance == 0) continue;
					const uint64_t key = (static_cast<uint64_t>(left.Codepoint) << 32) | right.Codepoint;
					kerning.emplace(key, static_cast<float>(advance) * scale);
				}
			}
			return kerning;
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

		// Step 1.
		const std::vector<uint8_t>& bytes = source.GetValue();
		const int fontOffset = stbtt_GetFontOffsetForIndex(bytes.data(), 0);
		stbtt_fontinfo info;
		if (fontOffset < 0 || !stbtt_InitFont(&info, bytes.data(), fontOffset))
		{
			// Section 4.4.7 step 1's message, word for word; the manager adds the
			// path when it logs the failure.
			return MakeError(ErrorCode::ImportFailed, "Unsupported or corrupt font file");
		}

		// Step 2.
		const float scale = stbtt_ScaleForPixelHeight(&info, static_cast<float>(settings.GlyphPixelSize));
		int ascent = 0;
		int descent = 0;
		int lineGap = 0;
		stbtt_GetFontVMetrics(&info, &ascent, &descent, &lineGap);
		const float scaledAscent = static_cast<float>(ascent) * scale;
		const float scaledDescent = static_cast<float>(descent) * scale;
		const float lineHeight = (static_cast<float>(ascent - descent + lineGap)) * scale;

		// Step 3, and the '?' a text run falls back to has to be there.
		std::vector<RasterisedGlyph> glyphs = Rasterise(info, scale, settings);
		const bool hasQuestionMark =
			std::any_of(glyphs.begin(), glyphs.end(), [](const RasterisedGlyph& glyph) { return glyph.Codepoint == 0x3F; });
		if (!hasQuestionMark)
		{
			return MakeError(
				ErrorCode::ImportFailed, "'{}' has no '?' (U+003F); text needs it as its fallback glyph", context.AssetsRelativePath);
		}

		// Step 4.
		std::optional<PackedAtlas> packed = PackGlyphs(glyphs, settings.AtlasMaxSize);
		if (!packed.has_value())
		{
			return MakeError(ErrorCode::ImportFailed, "Font atlas exceeds {}; lower GlyphPixelSize", settings.AtlasMaxSize);
		}

		auto font = CreateRef<Font>();
		font->SetMetrics(
			static_cast<float>(settings.GlyphPixelSize), static_cast<float>(settings.SdfSpread), lineHeight, scaledAscent, scaledDescent);
		std::map<uint32_t, Glyph> metrics;
		for (RasterisedGlyph& glyph : glyphs)
			metrics.emplace(glyph.Codepoint, glyph.Metric);
		font->SetGlyphs(std::move(metrics), KerningTable(info, scale, glyphs));
		font->SetAtlasPixels(packed->Width, packed->Height, std::move(packed->Pixels));

		const Result<std::vector<uint8_t>> blob = AssetSerializer::Serialize(*font);
		if (blob.IsError()) return MakeError(blob.GetError().Code, "{}", blob.GetError().Message);

		ImportResult result;
		result.Blob = blob.GetValue();
		result.Warnings = std::move(warnings);
		// Section 4.4.9: a font has no dependencies.
		return result;
	}
} // namespace Basalt::Editor
