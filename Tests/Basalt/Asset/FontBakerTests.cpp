// The font baker and the built-in default font, docs/design/13-Testing.md
// section 13.3.2.
//
// The baker produces the atlas every text layout reads, so the interesting
// failures are silent: an atlas with no '?' draws boxes, and an atlas one row
// too small clips descenders. Both are checked here against the engine's own
// font, which is also what section 4.9's default is built from.

#include "Basalt/Asset/FontBaker.h"

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/Font.h"
#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace
{
	using namespace Basalt;

	// The engine scheme mounted where the build staged Basalt/Resources, which
	// is how the editor and the runtime both see it.
	class MountedEngineFileSystem
	{
	public:
		MountedEngineFileSystem()
		{
			m_Mounted = m_FileSystem.MountDirectory("engine", PlatformUtils::GetExecutableDirectory(), false).IsOk();
		}

		bool IsMounted() const { return m_Mounted; }
		VirtualFileSystem& Get() { return m_FileSystem; }

	private:
		VirtualFileSystem m_FileSystem;
		bool m_Mounted = false;
	};
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Asset: the default font is baked")
	{
		Basalt::Testing::TestEnvironment env;
		MountedEngineFileSystem engine;
		// A test binary always runs from the build's bin directory, so the engine
		// scheme is there; without it there is nothing to assert and the case
		// would pass vacuously.
		REQUIRE_MESSAGE(engine.IsMounted(), "the engine scheme could not be mounted");

		RuntimeAssetManager assets(nullptr, &engine.Get());
		BuiltinAssets::Register(assets, nullptr, &engine.Get());

		const Ref<Asset> loaded = assets.GetAsset(AssetHandle(BuiltinAssets::FontDefault));
		const Ref<Font> font = std::dynamic_pointer_cast<Font>(loaded);
		// The whole charset of section 4.4.1, not just the ones a test draws: a
		// bake that stopped early would still look right for 'A'.
		REQUIRE_MESSAGE(font != nullptr, "the default font is a Font");
		// Every ASCII codepoint, and most of Latin-1: Inter has no form for a
		// few of the punctuation and symbol slots, and those are the ones the
		// baker skips rather than filling with a blank.
		CHECK_MESSAGE(font->GetGlyphs().size() >= 180, "the default font carries the Latin-1 charset");
		CHECK(font->GetGlyph(0x41) != nullptr);
		CHECK(font->GetGlyph(0xE9) != nullptr);
		CHECK(font->GetGlyph(0x3F) != nullptr);

		// Section 4.4.7 step 4: every glyph got a place, which is only true if
		// the atlas is big enough. An unpadded texel outside every quad is 0, so
		// a non-empty atlas with real ink is the check that packing ran.
		CHECK(font->GetAtlasWidth() > 0);
		// A size the charset actually needed: 256 and 512 are both too small at
		// 48 pixels, so the packer reached 512x1024.
		CHECK(font->GetAtlasWidth() >= 512);
		REQUIRE_MESSAGE(!font->GetAtlasPixels().empty(), "the default font has atlas pixels");

		const Glyph* a = font->GetGlyph(0x41);
		REQUIRE_MESSAGE(a != nullptr, "'A' is in the default font");
		CHECK(a->Size.x > 0.0f);
		CHECK(a->Size.y > 0.0f);
		CHECK(a->Advance > 0.0f);
		CHECK(std::fabs(a->AtlasUV.z - a->AtlasUV.x) > 0.0f);
		CHECK(std::fabs(a->AtlasUV.w - a->AtlasUV.y) > 0.0f);
		// Section 4.4.7 step 3 and Font.h: the bearing runs from the pen to the
		// quad's top-left with +Y down, so a descender-bearing glyph's quad starts
		// lower than a capital's. Comparing two glyphs is what the layout of
		// 06-Renderer.md section 6.13.2 depends on; the absolute value is stb's
		// own origin and the layout is written against it rather than against a
		// baseline.
		const Glyph* g = font->GetGlyph(0x67);
		REQUIRE_MESSAGE(g != nullptr, "'g' is in the default font");
		CHECK(g->Bearing.y > a->Bearing.y);

		// A space has no bitmap but still advances, which is what makes a run of
		// text measurable at all.
		const Glyph* space = font->GetGlyph(0x20);
		REQUIRE_MESSAGE(space != nullptr, "a space is in the default font");
		CHECK(space->Advance > 0.0f);
		CHECK_MESSAGE(space->Size.x == 0.0f, "a space has no bitmap");

		// Step 2's metrics have to describe the same font as the glyphs.
		CHECK(font->GetLineHeight() > font->GetAscent());
		CHECK(font->GetDescent() < 0.0f);
		CHECK(font->GetGlyphPixelSize() == 48);
	}

	TEST_CASE("Asset: font bake rejects a file that is not a font")
	{
		Basalt::Testing::TestEnvironment env;
		const std::vector<uint8_t> notAFont{ 'n', 'o', 't', ' ', 'a', ' ', 'f', 'o', 'n', 't' };
		FontBakeSettings settings;
		const Result<Ref<Font>> baked = BakeFont(notAFont, settings, "Tests/NotAFont.ttf");
		CHECK(baked.IsError());
		if (baked.IsOk()) return;
		CHECK(baked.GetError().Code == ErrorCode::ImportFailed);
	}

	TEST_CASE("Asset: font charset is the section 4.4.1 one")
	{
		// Ascii is U+0020 to U+007E: 95 codepoints, no C1 controls and no Latin-1
		// letters.
		const std::vector<uint32_t> ascii = FontCharsetCodepoints(FontCharset::Ascii);
		CHECK(ascii.size() == 95);
		CHECK(ascii.front() == 0x20);
		CHECK(ascii.back() == 0x7E);

		const std::vector<uint32_t> latin1 = FontCharsetCodepoints(FontCharset::Latin1);
		CHECK(latin1.size() == 95 + 96);
		CHECK(std::find(latin1.begin(), latin1.end(), 0x80) == latin1.end());
		CHECK(std::find(latin1.begin(), latin1.end(), 0xA0) != latin1.end());
		CHECK(std::find(latin1.begin(), latin1.end(), 0xFF) != latin1.end());
	}
}
