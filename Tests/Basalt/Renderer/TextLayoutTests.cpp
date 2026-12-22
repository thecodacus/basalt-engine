// Text layout, docs/design/13-Testing.md section 13.3.6 (Renderer table).
//
// Section 6.13.2 is arithmetic over font metrics, and every mistake in it is a
// layout that is subtly wrong rather than one that crashes: a kerning pair that
// is not applied, an alignment that shifts by the block rather than the line, a
// fallback that draws nothing. The first case pins the numbers for one string
// against a stored reference so a change to the baker or to the layout cannot
// move text without a deliberate edit here.

#include "Basalt/Renderer/TextLayout.h"

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/FontBaker.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Scene/Components.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <glm/glm.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

using namespace Basalt;

namespace
{
	// The stored reference of section 6.13.2: "Hello\nWorld" at size 32 in the
	// engine's own font. These are CPU numbers, so they are not goldens; they are
	// what Inter-Regular baked at GlyphPixelSize 48 and SdfSpread 8 produces, and
	// a change to the baker or to the layout has to be checked against them by
	// hand rather than absorbed.
	struct Reference
	{
		float LineHeight = 48.000004f;
		float Scale = 32.0f / 48.000004f;
		float BlockWidth = 73.543175f;
		float BlockHeight = 64.0f;
		float HelloWidth = 63.741730f;
		float WorldWidth = 73.543175f;
		float FirstGlyphX = -3.333333f;
		float FirstGlyphY = -24.666666f;
		float FirstGlyphSizeX = 25.999998f;
		float FirstGlyphSizeY = 29.999998f;
		float WorldFirstGlyphX = -4.666667f;
	};

	constexpr Reference Expected{};

	// The engine's own font, baked the way BuiltinAssets bakes the default.
	Ref<Font> EngineFont()
	{
		const std::filesystem::path path = PlatformUtils::GetExecutableDirectory() / "Resources" / "Fonts" / "Inter-Regular.ttf";
		std::ifstream file(path, std::ios::binary);
		if (!file.is_open()) return nullptr;
		const std::vector<uint8_t> bytes{ std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
		const FontBakeSettings settings;
		const Result<Ref<Font>> baked = BakeFont(bytes, settings, "engine://Resources/Fonts/Inter-Regular.ttf");
		return baked.IsOk() ? baked.GetValue() : nullptr;
	}

	// Section 6.13.3's nine anchors, in the order TextAnchor lists them.
	constexpr std::pair<TextAnchor, glm::vec2> AllAnchors[] = {
		{ TextAnchor::TopLeft,     { 0.0f, 0.0f } },
		{ TextAnchor::Top,         { 0.5f, 0.0f } },
		{ TextAnchor::TopRight,    { 1.0f, 0.0f } },
		{ TextAnchor::Left,        { 0.0f, 0.5f } },
		{ TextAnchor::Center,      { 0.5f, 0.5f } },
		{ TextAnchor::Right,       { 1.0f, 0.5f } },
		{ TextAnchor::BottomLeft,  { 0.0f, 1.0f } },
		{ TextAnchor::Bottom,      { 0.5f, 1.0f } },
		{ TextAnchor::BottomRight, { 1.0f, 1.0f } },
	};
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Text: layout")
	{
		Testing::TestEnvironment env;
		const Ref<Font> font = EngineFont();
		REQUIRE_MESSAGE(font != nullptr, "the engine's font bakes");

		const TextLayoutResult layout = TextLayout::Build("Hello\nWorld", 32.0f, *font);

		// Step 7's metrics, against the stored reference.
		CHECK(layout.Scale == doctest::Approx(Expected.Scale).epsilon(1e-6f));
		CHECK(layout.BlockWidth == doctest::Approx(Expected.BlockWidth).epsilon(1e-4f));
		CHECK(layout.BlockHeight == doctest::Approx(Expected.BlockHeight).epsilon(1e-4f));
		REQUIRE_MESSAGE(layout.Lines.size() == 2, "the string is two lines");

		// Measure returns the same block (step 7), and takes no alignment because
		// the block's size does not depend on it.
		const glm::vec2 measured = TextLayout::Measure("Hello\nWorld", 32.0f, *font);
		CHECK(measured.x == doctest::Approx(Expected.BlockWidth).epsilon(1e-4f));
		CHECK(measured.y == doctest::Approx(Expected.BlockHeight).epsilon(1e-4f));

		// Steps 3 to 5 for the first glyph of each line: the bearing puts the
		// quad above the baseline (negative Y is up), and the second line starts
		// one line height down and one 'W' further left, because 'W' is wider.
		const TextQuad& helloFirst = layout.Lines[0].Quads.front();
		CHECK(helloFirst.Codepoint == 0x48);
		CHECK(helloFirst.Position.x == doctest::Approx(Expected.FirstGlyphX).epsilon(1e-4f));
		CHECK(helloFirst.Position.y == doctest::Approx(Expected.FirstGlyphY).epsilon(1e-4f));
		CHECK(helloFirst.Size.x == doctest::Approx(Expected.FirstGlyphSizeX).epsilon(1e-4f));
		CHECK(helloFirst.Size.y == doctest::Approx(Expected.FirstGlyphSizeY).epsilon(1e-4f));
		// The last glyph of "Hello" is an 'o', whose box starts at the x-height:
		// above the baseline, and below a capital's.
		CHECK(layout.Lines[0].Quads.back().Codepoint == 0x6F);
		CHECK(layout.Lines[0].Quads.back().Position.y < 0.0f);
		CHECK(layout.Lines[0].Quads.back().Position.y > Expected.FirstGlyphY);

		const TextQuad& worldFirst = layout.Lines[1].Quads.front();
		CHECK(worldFirst.Codepoint == 0x57);
		CHECK(worldFirst.Position.x == doctest::Approx(Expected.WorldFirstGlyphX).epsilon(1e-4f));

		// Every glyph's UV is inside the atlas, which is the packing of
		// 04-AssetSystem.md section 4.4.7 step 4 showing through.
		for (const TextLine& line : layout.Lines)
		{
			for (const TextQuad& quad : line.Quads)
			{
				CHECK(quad.Uv.x >= 0.0f);
				CHECK(quad.Uv.x <= 1.0f);
				CHECK(quad.Uv.y >= 0.0f);
				CHECK(quad.Uv.y <= 1.0f);
				CHECK(quad.Uv.z > quad.Uv.x);
				CHECK(quad.Uv.w > quad.Uv.y);
			}
		}

		// Step 6: the shift is per line and inside the block, so the shorter line
		// moves and the wider one does not.
		CHECK(layout.Lines[0].Width == doctest::Approx(Expected.HelloWidth).epsilon(1e-4f));
		CHECK(layout.Lines[1].Width == doctest::Approx(Expected.WorldWidth).epsilon(1e-4f));

		const TextLayoutResult centered = TextLayout::Build("Hello\nWorld", 32.0f, *font, TextAlignment::Center);
		const float halfShift = (Expected.BlockWidth - Expected.HelloWidth) * 0.5f;
		CHECK(centered.Lines[0].Quads.front().Position.x == doctest::Approx(Expected.FirstGlyphX + halfShift).epsilon(1e-4f));
		CHECK(centered.Lines[1].Quads.front().Position.x == doctest::Approx(Expected.WorldFirstGlyphX).epsilon(1e-4f));
		CHECK(centered.BlockWidth == doctest::Approx(Expected.BlockWidth).epsilon(1e-4f));

		const TextLayoutResult rightAligned = TextLayout::Build("Hello\nWorld", 32.0f, *font, TextAlignment::Right);
		const float fullShift = Expected.BlockWidth - Expected.HelloWidth;
		CHECK(rightAligned.Lines[0].Quads.front().Position.x == doctest::Approx(Expected.FirstGlyphX + fullShift).epsilon(1e-4f));

		// Section 6.13.3's screen placement, at every anchor: the anchor point is
		// (ax*W, ay*H) plus the offset, and the same relative point of the block
		// sits on it.
		const glm::vec2 screenSize{ 1280.0f, 720.0f };
		const glm::vec2 blockSize{ layout.BlockWidth, layout.BlockHeight };
		for (const auto& [anchor, fraction] : AllAnchors)
		{
			const glm::vec2 actual = TextLayout::AnchorFraction(anchor);
			CHECK(actual.x == doctest::Approx(fraction.x));
			CHECK(actual.y == doctest::Approx(fraction.y));

			const glm::vec2 placed = TextLayout::PlaceBlock(anchor, screenSize, blockSize);
			CHECK(placed.x == doctest::Approx(fraction.x * (screenSize.x - blockSize.x)).epsilon(1e-3f));
			CHECK(placed.y == doctest::Approx(fraction.y * (screenSize.y - blockSize.y)).epsilon(1e-3f));

			// The offset moves the block without moving the anchor point.
			const glm::vec2 offset{ 12.0f, -8.0f };
			const glm::vec2 moved = TextLayout::PlaceBlock(anchor, screenSize, blockSize, offset);
			CHECK(moved.x == doctest::Approx(placed.x + offset.x).epsilon(1e-3f));
			CHECK(moved.y == doctest::Approx(placed.y + offset.y).epsilon(1e-3f));
		}
	}

	TEST_CASE("Text: layout replaces what the font cannot draw")
	{
		Testing::TestEnvironment env;
		const Ref<Font> font = EngineFont();
		REQUIRE_MESSAGE(font != nullptr, "the engine's font bakes");

		// Step 1: an invalid byte becomes U+FFFD, and U+FFFD has no glyph, so it
		// is drawn as '?'. A codepoint the charset simply lacks does the same.
		const std::string broken{ 'A', '\xc3', 'B' };
		const std::vector<uint32_t> decoded = TextLayout::DecodeUtf8(broken);
		REQUIRE_MESSAGE(decoded.size() == 3, "a broken continuation byte costs one codepoint");
		CHECK(decoded[0] == 0x41);
		CHECK(decoded[1] == 0xFFFD);
		CHECK(decoded[2] == 0x42);

		const TextLayoutResult layout = TextLayout::Build(broken, 32.0f, *font);
		REQUIRE_MESSAGE(layout.Lines.size() == 1, "the string is one line");
		REQUIRE_MESSAGE(layout.Lines[0].Quads.size() == 3, "three quads, the middle one substituted");
		CHECK(layout.Lines[0].Quads[1].Codepoint == TextLayout::ReplacementCodepoint);

		// A valid two-byte sequence that the font does have would draw itself;
		// one it does not have falls back the same way. '€' is U+20AC, outside
		// Latin-1.
		const std::vector<uint32_t> euro = TextLayout::DecodeUtf8("\xe2\x82\xac");
		REQUIRE_MESSAGE(euro.size() == 1, "'\u20ac' decodes to one codepoint");
		CHECK(euro[0] == 0x20AC);
		const TextLayoutResult substituted = TextLayout::Build("\xe2\x82\xac", 32.0f, *font);
		REQUIRE_MESSAGE(!substituted.Lines.empty(), "a run always lays out");
		REQUIRE_MESSAGE(!substituted.Lines[0].Quads.empty(), "and always draws something");
		CHECK(substituted.Lines[0].Quads.front().Codepoint == TextLayout::ReplacementCodepoint);

		// A truncated sequence at the end of the string is one replacement, not
		// a read past the end.
		const std::vector<uint32_t> truncated = TextLayout::DecodeUtf8("A\xe2\x82");
		REQUIRE_MESSAGE(truncated.size() == 3, "each missing continuation byte costs one");
		CHECK(truncated[1] == 0xFFFD);
		CHECK(truncated[2] == 0xFFFD);
	}

	TEST_CASE("Text: layout measures an empty run as one line")
	{
		Testing::TestEnvironment env;
		const Ref<Font> font = EngineFont();
		REQUIRE_MESSAGE(font != nullptr, "the engine's font bakes");

		// Step 3 counts lines, and an empty string is one empty line rather than
		// none, so a UI that lays out an empty label still reserves its height.
		const TextLayoutResult empty = TextLayout::Build("", 32.0f, *font);
		REQUIRE_MESSAGE(empty.Lines.size() == 1, "an empty string is one line");
		CHECK(empty.BlockWidth == doctest::Approx(0.0f));
		CHECK(empty.BlockHeight == doctest::Approx(font->GetLineHeight() * empty.Scale).epsilon(1e-4f));

		const TextLayoutResult trailing = TextLayout::Build("Hello\n", 32.0f, *font);
		REQUIRE_MESSAGE(trailing.Lines.size() == 2, "a trailing newline is a second, empty line");
		CHECK(trailing.Lines[1].Quads.empty());

		// A space advances without drawing, which is what keeps a word's spacing.
		const TextLayoutResult spaced = TextLayout::Build(" ", 32.0f, *font);
		REQUIRE_MESSAGE(!spaced.Lines.empty(), "a space lays out");
		REQUIRE_MESSAGE(!spaced.Lines[0].Quads.empty(), "and produces a quad with no ink");
		CHECK(spaced.Lines[0].Quads.front().Size.x == doctest::Approx(0.0f));
		CHECK(spaced.Lines[0].Width > 0.0f);
	}
}
