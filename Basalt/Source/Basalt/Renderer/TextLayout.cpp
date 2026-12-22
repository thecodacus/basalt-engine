// Text layout, docs/design/06-Renderer.md section 6.13.2.

#include "Basalt/Renderer/TextLayout.h"

#include <algorithm>
#include <cstddef>

namespace Basalt
{
	namespace
	{
		// Section 6.13.2 step 1. A continuation byte that is not 10xxxxxx, an
		// overlong encoding, a surrogate half and anything past U+10FFFF are all
		// invalid; each byte of a broken sequence costs one U+FFFD, which is what
		// a decoder that resynchronises per byte produces and what makes a
		// truncated buffer at the end of a string predictable.
		constexpr uint32_t UnicodeReplacement = 0xFFFD;

		uint32_t DecodeAt(std::string_view text, size_t index, size_t& length)
		{
			const uint8_t first = static_cast<uint8_t>(text[index]);
			if (first < 0x80)
			{
				length = 1;
				return first;
			}

			const int continuationBytes = first >= 0xF0 ? 3 : (first >= 0xE0 ? 2 : (first >= 0xC0 ? 1 : 0));
			if (continuationBytes == 0 || index + static_cast<size_t>(continuationBytes) >= text.size())
			{
				// A lead byte that is not one, or one with the string ending inside
				// its own sequence.
				length = 1;
				return UnicodeReplacement;
			}

			uint32_t codepoint = first & ((1U << (7 - continuationBytes)) - 1U);
			for (int i = 1; i <= continuationBytes; ++i)
			{
				const uint8_t next = static_cast<uint8_t>(text[index + static_cast<size_t>(i)]);
				if ((next & 0xC0) != 0x80)
				{
					length = 1;
					return UnicodeReplacement;
				}
				codepoint = (codepoint << 6) | (next & 0x3F);
			}

			// Overlong, surrogate or out of range.
			const bool overlong = (continuationBytes == 1 && codepoint < 0x80) || (continuationBytes == 2 && codepoint < 0x800) ||
				(continuationBytes == 3 && codepoint < 0x10000);
			const bool surrogate = codepoint >= 0xD800 && codepoint <= 0xDFFF;
			if (overlong || surrogate || codepoint > 0x10FFFF)
			{
				length = 1;
				return UnicodeReplacement;
			}

			length = static_cast<size_t>(continuationBytes) + 1;
			return codepoint;
		}

		// The codepoint a run draws: the font's own glyph, or '?' when it has
		// none (section 6.13.2 step 1). U+FFFD reaches this as "no glyph", which
		// is how an invalid sequence ends up drawn as a question mark.
		uint32_t ResolveCodepoint(const Font& font, uint32_t codepoint)
		{
			if (font.GetGlyph(codepoint) != nullptr) return codepoint;
			return TextLayout::ReplacementCodepoint;
		}

		// Steps 3 to 5 for one line, before the step 6 shift. `pen` is the
		// baseline's x; the returned width is the pen's travel.
		void LayoutLine(const std::vector<uint32_t>& codepoints, float size, const Font& font, TextLine& line)
		{
			const float scale = size / font.GetLineHeight();
			float pen = 0.0f;
			uint32_t previous = 0;
			bool havePrevious = false;

			for (const uint32_t drawn : codepoints)
			{
				const Glyph* glyph = font.GetGlyph(drawn);
				// A codepoint the font does not have keeps advancing as '?' did;
				// this is only reachable when even '?' is missing, which the
				// baker refuses, so the glyph is skipped rather than placed with
				// zero metrics.
				if (glyph == nullptr) continue;

				const float advance = glyph->Advance + (havePrevious ? font.GetKerning(previous, drawn) : 0.0f);
				TextQuad quad;
				quad.Codepoint = drawn;
				// Step 5: the pen sits on the baseline, the bearing runs to the
				// quad's top-left with +Y down, and both are scaled.
				quad.Position = { pen + glyph->Bearing.x * scale, glyph->Bearing.y * scale };
				quad.Size = { glyph->Size.x * scale, glyph->Size.y * scale };
				quad.Uv = glyph->AtlasUV;
				line.Quads.push_back(quad);

				pen += advance * scale;
				previous = drawn;
				havePrevious = true;
			}

			line.Width = pen;
		}

		// Steps 1 to 5: the lines of a block with no alignment applied.
		std::vector<TextLine> LayoutLines(std::string_view text, float size, const Font& font)
		{
			const std::vector<uint32_t> codepoints = TextLayout::DecodeUtf8(text);

			std::vector<TextLine> lines;
			std::vector<uint32_t> current;
			for (const uint32_t codepoint : codepoints)
			{
				if (codepoint == '\n')
				{
					// Step 3: a line ends here, and an empty one is still a line.
					lines.emplace_back();
					lines.back().Width = 0.0f;
					LayoutLine(current, size, font, lines.back());
					current.clear();
					continue;
				}
				// Step 1: U+FFFD is drawn as '?', and so is anything the font has
				// no glyph for.
				current.push_back(ResolveCodepoint(font, codepoint));
			}
			// The text after the last '\n', which is a line even when empty.
			lines.emplace_back();
			LayoutLine(current, size, font, lines.back());
			return lines;
		}

	} // namespace

	std::vector<uint32_t> TextLayout::DecodeUtf8(const std::string_view text)
	{
		std::vector<uint32_t> codepoints;
		codepoints.reserve(text.size());
		for (size_t index = 0; index < text.size();)
		{
			size_t length = 1;
			const uint32_t codepoint = DecodeAt(text, index, length);
			codepoints.push_back(codepoint);
			index += length;
		}
		return codepoints;
	}

	TextLayoutResult TextLayout::Build(const std::string_view text, const float size, const Font& font, const OverlayAlign align)
	{
		TextLayoutResult result;
		if (font.GetLineHeight() <= 0.0f) return result;

		result.Scale = size / font.GetLineHeight();
		result.Lines = LayoutLines(text, size, font);

		for (const TextLine& line : result.Lines)
			result.BlockWidth = std::max(result.BlockWidth, line.Width);
		// Step 7's height: every line, including empty ones, takes a full line.
		result.BlockHeight = static_cast<float>(result.Lines.size()) * font.GetLineHeight() * result.Scale;

		// Step 6: each line moves inside the block. The shift depends on the
		// line's own width, so it cannot be folded into a single block offset.
		const float shift = [&]
		{
			switch (align)
			{
				case TextAlignment::Center:
					return 0.5f;
				case TextAlignment::Right:
					return 1.0f;
				case TextAlignment::Left:
					break;
			}
			return 0.0f;
		}();

		for (TextLine& line : result.Lines)
		{
			const float offset = (result.BlockWidth - line.Width) * shift;
			for (TextQuad& quad : line.Quads)
				quad.Position.x += offset;
		}

		return result;
	}

	glm::vec2 TextLayout::AnchorFraction(const TextAnchor anchor)
	{
		switch (anchor)
		{
			case TextAnchor::TopLeft:
				return { 0.0f, 0.0f };
			case TextAnchor::Top:
				return { 0.5f, 0.0f };
			case TextAnchor::TopRight:
				return { 1.0f, 0.0f };
			case TextAnchor::Left:
				return { 0.0f, 0.5f };
			case TextAnchor::Center:
				return { 0.5f, 0.5f };
			case TextAnchor::Right:
				return { 1.0f, 0.5f };
			case TextAnchor::BottomLeft:
				return { 0.0f, 1.0f };
			case TextAnchor::Bottom:
				return { 0.5f, 1.0f };
			case TextAnchor::BottomRight:
				return { 1.0f, 1.0f };
		}
		return { 0.0f, 0.0f };
	}

	glm::vec2 TextLayout::PlaceBlock(const TextAnchor anchor, const glm::vec2 screenSize, const glm::vec2 blockSize, const glm::vec2 offset)
	{
		const glm::vec2 fraction = AnchorFraction(anchor);
		return { fraction.x * screenSize.x + offset.x - fraction.x * blockSize.x,
			fraction.y * screenSize.y + offset.y - fraction.y * blockSize.y };
	}

	glm::vec2 TextLayout::Measure(const std::string_view text, const float size, const Font& font)
	{
		if (font.GetLineHeight() <= 0.0f) return { 0.0f, 0.0f };
		const float scale = size / font.GetLineHeight();

		const std::vector<TextLine> lines = LayoutLines(text, size, font);
		float width = 0.0f;
		for (const TextLine& line : lines)
			width = std::max(width, line.Width);
		return { width, static_cast<float>(lines.size()) * font.GetLineHeight() * scale };
	}
} // namespace Basalt
