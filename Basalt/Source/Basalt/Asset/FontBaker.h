// The font baker, docs/design/04-AssetSystem.md section 4.4.7.
//
// Turns the bytes of a TrueType or OpenType font into the baked form section
// 4.2.2 describes: a single-channel signed-distance atlas plus the glyph metrics
// and kerning table a text layout runs on.
//
// The baker lives in the engine rather than in the editor's font importer
// because two things need it and only one of them is the editor: the importer
// bakes a project's font, and the built-in default font of section 4.9 is baked
// from the engine's own resource at start-up, in the editor and at runtime
// alike. Keeping one implementation means the default font and an imported font
// are the same kind of object by construction.

#pragma once

#include "Basalt/Asset/Font.h"
#include "Basalt/Core/Result.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Basalt
{
	// Section 4.4.1's Font row: Ascii is U+0020 to U+007E, Latin-1 adds
	// U+00A0 to U+00FF. The C1 controls in between are not text, so neither
	// charset includes them.
	enum class FontCharset : uint8_t
	{
		Ascii,
		Latin1
	};

	struct FontBakeSettings
	{
		// The pixel height of a glyph, in [16, 128]; the section 4.4.1 default.
		int GlyphPixelSize = 48;
		// The distance field's spread in pixels, in [2, 32].
		int SdfSpread = 8;
		FontCharset Charset = FontCharset::Latin1;
		// One of 512, 1024, 2048, 4096. A request that is too small for the font
		// still gets the next larger one rather than failing.
		uint32_t AtlasMaxSize = 2048;
	};

	// Section 4.4.7's five steps. `sourceName` names the file in the failure
	// messages, which are the section's word for word.
	//
	// The atlas comes back as CPU bytes: `Font::GetAtlas()` is null until a
	// device uploads it, which is what makes this safe to call before the
	// graphics device exists.
	[[nodiscard]] Result<Ref<Font>> BakeFont(
		const std::vector<uint8_t>& source, const FontBakeSettings& settings, std::string_view sourceName);

	// The codepoints of a charset, in order. Section 4.4.1's rule, exposed
	// because a test wants to know that a charset holds '?' and nothing else
	// surprising.
	[[nodiscard]] std::vector<uint32_t> FontCharsetCodepoints(FontCharset charset);
} // namespace Basalt
