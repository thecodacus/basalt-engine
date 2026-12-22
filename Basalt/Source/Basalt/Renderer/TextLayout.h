// Text layout, docs/design/06-Renderer.md section 6.13.2.
//
// One layout is shared by screen text, world text and the Lua UI calls: it
// turns a string and a font into the quads a renderer submits. Nothing here
// touches the GPU, which is why the whole of section 6.13.2 is testable on a
// machine with no Vulkan device.

#pragma once

#include "Basalt/Asset/Font.h"
#include "Basalt/Scene/Components.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string_view>
#include <vector>

namespace Basalt
{
	// Section 6.13.3 calls this OverlayAlign. It is the same three values as the
	// reflected TextAlignment a TextComponent carries (05-ECS-Scene.md), so there
	// is one enum and this is its name on the renderer's side.
	using OverlayAlign = TextAlignment;

	// One glyph's quad, in the units the layout was asked for: logical pixels
	// for screen text, metres for world text (section 6.13.2 step 2).
	struct TextQuad
	{
		uint32_t Codepoint = 0;
		// The quad's top-left, +Y down, relative to the block's top-left.
		glm::vec2 Position{ 0.0f };
		glm::vec2 Size{ 0.0f };
		// u0, v0, u1, v1 in [0, 1] of the font's atlas.
		glm::vec4 Uv{ 0.0f };
	};

	struct TextLine
	{
		float Width = 0.0f;
		std::vector<TextQuad> Quads;
	};

	struct TextLayoutResult
	{
		// Section 6.13.2 step 7: the block's size, and the scale every number
		// below was produced with.
		float BlockWidth = 0.0f;
		float BlockHeight = 0.0f;
		float Scale = 0.0f;
		std::vector<TextLine> Lines;
	};

	class TextLayout
	{
	public:
		// Steps 1 to 6. `align` shifts each line inside the block (step 6), so
		// the quads come back already positioned for the caller's anchor;
		// `Measure` is the same block without the shift.
		[[nodiscard]] static TextLayoutResult Build(
			std::string_view text, float size, const Font& font, OverlayAlign align = OverlayAlign::Left);

		// Step 7: the block's width and height for a string at a size. The
		// alignment does not change the block's size, so this takes none.
		[[nodiscard]] static glm::vec2 Measure(std::string_view text, float size, const Font& font);

		// Section 6.13.3's screen placement of a TextComponent: the anchor point
		// is (ax*W, ay*H) plus the component's Offset, and the block is placed so
		// the *same* relative point of its bounding box sits there. `anchor` and
		// `alignment` are independent -- the anchor positions the block on screen,
		// the alignment positions each line inside it.
		[[nodiscard]] static glm::vec2 AnchorFraction(TextAnchor anchor);
		[[nodiscard]] static glm::vec2 PlaceBlock(
			TextAnchor anchor, glm::vec2 screenSize, glm::vec2 blockSize, glm::vec2 offset = { 0.0f, 0.0f });

		// Section 6.13.2 step 1: the codepoints of a UTF-8 string, with every
		// invalid sequence collapsed to one U+FFFD. Exposed because the fallback
		// to '?' is what a caller has to see, not what the decoder returned.
		[[nodiscard]] static std::vector<uint32_t> DecodeUtf8(std::string_view text);

		// The codepoint a run falls back to when the font has no glyph for one,
		// and the one an invalid sequence decodes to (section 6.13.2 step 1).
		static constexpr uint32_t ReplacementCodepoint = 0x3F;
	};
} // namespace Basalt
