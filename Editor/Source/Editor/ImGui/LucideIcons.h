// The Lucide icon font's names and codepoints, 20-EditorUX.md section 20.3.
//
// The section's decision is that the editor's icons are Lucide, loaded as an icon font
// and merged into Inter, so an icon is a character rather than a texture: it is sharp at
// every size, it takes the colour of the text beside it, and it can sit inside a label,
// a menu item or a button with no widget of its own.
//
// The names come from `Editor/Resources/Fonts/LucideCodepoints.json`, which is the pinned
// release's own mapping and is not edited here. Reading it at run time rather than
// generating a table at build time is deliberate: a generated table is a second copy of
// the mapping that can drift from the one it was made from, and this one cannot.
//
// Lucide has 2557 icons and the editor uses a few dozen. The font is merged into Inter
// with a glyph range of the Private Use Area only, so the rest are never rasterised.

#pragma once

#include <imgui.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace Basalt
{
	class VirtualFileSystem;
}

namespace Basalt::Editor
{
	// Where the pinned mapping and the font live, under the engine scheme the editor
	// mounts at its own directory (10-Editor.md section 10.1.1).
	inline constexpr std::string_view LucideFontPath = "engine://Resources/Editor/Fonts/Lucide-Regular.ttf";
	inline constexpr std::string_view LucideCodepointsPath = "engine://Resources/Editor/Fonts/LucideCodepoints.json";

	// The slice of the Unicode Private Use Area the merge rasterises.
	//
	// Inter is not empty here. Its own cmap maps a number of PUA codepoints to real
	// outlines -- `play`, `circle`, `settings` and others -- and a font built from several
	// sources serves a codepoint from one of them, so an icon whose codepoint Inter also
	// claims would draw Inter's glyph instead. The text fonts are therefore loaded with this
	// range excluded and only Lucide provides the Private Use Area.
	inline constexpr ImWchar IconRanges[] = { 0xE000, 0xE900, 0 };

	// A codepoint's glyph where the atlas really holds it: the font, the bake at the size
	// the icon is drawn at, and the glyph inside that bake. Any of the three is null when
	// no font held one.
	struct IconGlyph
	{
		ImFont* Font = nullptr;
		ImFontBaked* Baked = nullptr;
		ImFontGlyph* Glyph = nullptr;
	};

	// The codepoints Lucide assigns its icons, by name.
	//
	// `CodePoint` returns 0 for a name the pinned mapping does not have, which is a
	// programmer error rather than a run-time condition: the names are written beside the
	// enum they belong to and "UI: every icon the editor names is a glyph the font has"
	// checks every one of them before the editor is ever started.
	class LucideIcons
	{
	public:
		// Reads the pinned mapping through `fileSystem`. Call once, before the font is
		// merged. A mapping that cannot be read leaves every name unresolved, which shows
		// up as an icon that draws nothing rather than as a crash.
		bool Load(VirtualFileSystem& fileSystem);

		[[nodiscard]] std::uint16_t CodePoint(std::string_view lucideName) const;
		[[nodiscard]] bool IsLoaded() const { return m_Loaded; }
		[[nodiscard]] std::size_t Count() const { return m_CodePoints.size(); }

		// Merges the font through `fileSystem` into whatever ImGui has already loaded, so
		// an icon is a character of the same font as the text beside it. Static and separate
		// from the mapping above: merging is something the layer that owns the ImGui context
		// does once, and it needs the font's path and nothing else.
		//
		// `referenceSizePixels` is the pixel size the icon is rasterised at and the em the
		// alignment nudge is a fraction of; ImGui requires a non-zero size as soon as a
		// config sets a glyph offset. The editor's own font size is the honest answer, and
		// ImGui rescales the merged glyphs at bake time regardless of it.
		//
		// False when the font cannot be read, which leaves the icons undrawn rather than the
		// text broken.
		[[nodiscard]] static bool MergeIconFont(VirtualFileSystem& fileSystem, ImGuiIO& io, float referenceSizePixels);

		// The glyph `code` has at `size` in whichever of `io`'s fonts really holds one, in
		// the order they were added.
		//
		// Asked of the bake rather than of `ImFont::IsGlyphInFont`, because that answers a
		// different question: it asks the font's *file* whether it has a glyph index for the
		// codepoint, which Inter does for a number of the Private Use Area's -- some of them
		// the ones Lucide uses -- while `IconRanges` keeps those outlines out of the atlas.
		// A font that only claims a codepoint is not a font that can draw it, and searching
		// by the claim is how nineteen icons came to draw nothing at all.
		[[nodiscard]] static IconGlyph FindGlyph(ImGuiIO& io, ImWchar code, float size);

	private:
		bool m_Loaded = false;
		std::unordered_map<std::string, std::uint16_t> m_CodePoints;
	};
} // namespace Basalt::Editor
