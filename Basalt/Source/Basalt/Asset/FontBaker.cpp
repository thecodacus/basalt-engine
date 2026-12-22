// The font baker, docs/design/04-AssetSystem.md section 4.4.7.
//
// Rasterising is stb_truetype (ThirdParty/stb), the packing is the shelf packer
// the importer of 04-AssetSystem.md section 4.4.7 step 4 describes, and every
// number below is the section's.

#include "Basalt/Asset/FontBaker.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Core/Result.h"

#include <stb_truetype.h>

#include <algorithm>
#include <cstddef>
#include <map>
#include <numeric>
#include <optional>
#include <utility>

namespace Basalt
{
	namespace
	{
		// The SDF parameters of section 4.4.7 step 3.
		constexpr uint8_t SdfOnEdge = 128;

		// Step 4: the atlas starts small and doubles.
		constexpr uint32_t AtlasStartSize = 256;
		constexpr uint32_t AtlasGap = 1;

		constexpr uint32_t AsciiFirst = 0x20;
		constexpr uint32_t AsciiLast = 0x7E;
		constexpr uint32_t Latin1First = 0xA0;
		constexpr uint32_t Latin1Last = 0xFF;

		// One rasterised codepoint before it is packed: its SDF bytes and where
		// they sit relative to the pen.
		struct RasterisedGlyph
		{
			uint32_t Codepoint = 0;
			Glyph Metric{};
			std::vector<uint8_t> Pixels;
		};

		// The atlas one packing pass writes into.
		struct PackedAtlas
		{
			uint32_t Width = 0;
			uint32_t Height = 0;
			std::vector<uint8_t> Pixels;
		};

		// Step 3. A codepoint the font has no mapping for is skipped; a codepoint
		// it maps to an empty glyph (a space) keeps its metrics and no pixels.
		std::vector<RasterisedGlyph> Rasterise(const stbtt_fontinfo& info, float scale, const FontBakeSettings& settings)
		{
			std::vector<RasterisedGlyph> glyphs;
			const float pixelDistScale = 128.0f / static_cast<float>(settings.SdfSpread);
			for (const uint32_t codepoint : FontCharsetCodepoints(settings.Charset))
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
			// width and height and stores width*height bytes, and the upload
			// wants exactly that many texels.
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

	std::vector<uint32_t> FontCharsetCodepoints(const FontCharset charset)
	{
		std::vector<uint32_t> codepoints;
		for (uint32_t codepoint = AsciiFirst; codepoint <= AsciiLast; ++codepoint)
			codepoints.push_back(codepoint);
		if (charset == FontCharset::Latin1)
		{
			for (uint32_t codepoint = Latin1First; codepoint <= Latin1Last; ++codepoint)
				codepoints.push_back(codepoint);
		}
		return codepoints;
	}

	Result<Ref<Font>> BakeFont(const std::vector<uint8_t>& source, const FontBakeSettings& settings, const std::string_view sourceName)
	{
		// Step 1.
		const int fontOffset = stbtt_GetFontOffsetForIndex(source.data(), 0);
		stbtt_fontinfo info;
		if (fontOffset < 0 || !stbtt_InitFont(&info, source.data(), fontOffset))
		{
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
				ErrorCode::ImportFailed, "'{}' has no '?' (U+003F); text needs it as its fallback glyph", std::string(sourceName));
		}

		// Step 4.
		const std::optional<PackedAtlas> packed = PackGlyphs(glyphs, settings.AtlasMaxSize);
		if (!packed.has_value())
		{
			return MakeError(ErrorCode::ImportFailed, "Font atlas exceeds {}; lower GlyphPixelSize", settings.AtlasMaxSize);
		}

		Ref<Font> font = CreateRef<Font>();
		font->SetMetrics(
			static_cast<float>(settings.GlyphPixelSize), static_cast<float>(settings.SdfSpread), lineHeight, scaledAscent, scaledDescent);
		std::map<uint32_t, Glyph> metrics;
		for (RasterisedGlyph& glyph : glyphs)
			metrics.emplace(glyph.Codepoint, glyph.Metric);
		font->SetGlyphs(std::move(metrics), KerningTable(info, scale, glyphs));
		font->SetAtlasPixels(packed->Width, packed->Height, std::move(packed->Pixels));
		return font;
	}
} // namespace Basalt
