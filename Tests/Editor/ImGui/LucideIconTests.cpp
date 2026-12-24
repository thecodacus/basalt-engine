// The editor's icons are Lucide, docs/design/20-EditorUX.md section 20.3.
//
// The section names a Lucide icon for every concept the editor draws and says so: "check
// each one against the pinned Lucide version when the font is added, and replace any that
// does not exist with the closest existing icon". This is that check, and it runs rather
// than being read once, because the enum grows, the pinned mapping can be re-downloaded
// and a codepoint that is off by one still lands inside the font's range -- so the check
// asks the font the editor actually merges whether it has the glyph.

#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Common/ImGuiTestContext.h"
#include "Editor/ImGui/EditorIcons.h"
#include "Editor/ImGui/ImGuiLayer.h"
#include "Editor/ImGui/LucideIcons.h"

#include <doctest.h>
#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>

using namespace Basalt;

namespace
{
	// The engine scheme is mounted at the executable directory, which is where the editor's
	// staged Resources live (10-Editor.md section 10.1.1) -- the same mount the editor
	// itself makes, so the test reads the file the editor reads.
	VirtualFileSystem MountEngineResources()
	{
		VirtualFileSystem fileSystem;
		const Result<void> mounted = fileSystem.MountDirectory("engine", std::filesystem::path(BS_TEST_EXECUTABLE).parent_path(), false);
		if (!mounted.IsOk()) return fileSystem;
		return fileSystem;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("UI: every icon the editor names is a glyph the font has")
	{
		using Basalt::Editor::LucideFontPath;
		using Basalt::Editor::LucideIcons;
		using Basalt::Editor::LucideName;
		using Basalt::Editor::UiIcon;

		VirtualFileSystem fileSystem = MountEngineResources();
		const Result<std::filesystem::path> staged = fileSystem.ResolveToDisk(Basalt::Editor::LucideFontPath);
		REQUIRE_MESSAGE(staged.IsOk(), "Lucide-Regular.ttf is not staged beside the editor: " << staged.GetError().Message);

		LucideIcons lucide;
		// The pinned mapping is the release's own file, so this also proves the font and
		// its mapping were staged together.
		REQUIRE_MESSAGE(lucide.Load(fileSystem), "LucideCodepoints.json could not be read");
		CHECK_MESSAGE(lucide.Count() > 2000, "the mapping is the whole release's, not a hand-kept list");

		Basalt::Testing::BeginImGuiTestContext(200.0F, 200.0F);
		ImGuiIO& io = ImGui::GetIO();
		// The editor's own font at the editor's own size, so this merges into the same font
		// the editor merges into. Inter-Regular is where the icons have to land: the point of
		// 20.3 is that an icon is a character of the text font, not a texture of its own.
		static constexpr float ReferenceSize = 16.0F;
		const Result<std::filesystem::path> inter = fileSystem.ResolveToDisk("engine://Resources/Fonts/Inter-Regular.ttf");
		REQUIRE_MESSAGE(inter.IsOk(), "Inter-Regular.ttf is not staged beside the editor");
		ImFontConfig fontConfig;
		// The Private Use Area is Inter's to keep out of the way: it maps some of those
		// codepoints to outlines of its own, and an icon whose codepoint the text font also
		// has draws the text font's glyph.
		fontConfig.GlyphExcludeRanges = Basalt::Editor::IconRanges;
		io.Fonts->AddFontFromFileTTF(inter.GetValue().string().c_str(), ReferenceSize, &fontConfig); // check-allow: string()
		REQUIRE_MESSAGE(lucide.MergeIconFont(fileSystem, io, ReferenceSize), "the icon font could not be merged into Inter");

		int missingName = 0;
		int missingCodePoint = 0;
		int missingGlyph = 0;
		int foreignGlyph = 0;
		int outsidePrivateUse = 0;
		for (int index = 0; index < static_cast<int>(UiIcon::Count); ++index)
		{
			const UiIcon icon = static_cast<UiIcon>(index);
			const std::string_view name = LucideName(icon);
			if (name.empty())
			{
				++missingName;
				continue;
			}
			const std::uint16_t codePoint = lucide.CodePoint(name);
			if (codePoint == 0)
			{
				++missingCodePoint;
				continue;
			}
			// Lucide's icons live in the Private Use Area, and a codepoint outside it is a
			// name that resolved to something Inter also has -- a label glyph where an icon
			// belongs.
			if (codePoint < 0xE000 || codePoint > 0xF8FF) ++outsidePrivateUse;

			// Found the way EditorIcons::DrawAt finds it, which is the half of this that is
			// easy to get wrong: the editor merges the icons into whichever Inter weight it
			// loaded last, so the font that has the glyph is not necessarily the first, and
			// a font that merely claims a codepoint in its file is not a font that can draw
			// it. Inter's file has a glyph index at nineteen of Lucide's codepoints, and
			// `ImFont::IsGlyphInFont` answers yes for those while the atlas holds nothing.
			const Basalt::Editor::IconGlyph hit = LucideIcons::FindGlyph(io, static_cast<ImWchar>(codePoint), ReferenceSize);
			if (hit.Glyph == nullptr)
			{
				++missingGlyph;
				continue;
			}
			// And the glyph found has to be Lucide's, not one of Inter's outlines that
			// survived into the atlas -- a name check alone passes while the editor draws the
			// wrong shape.
			if (static_cast<int>(hit.Glyph->SourceIdx) != hit.Font->Sources.Size - 1) ++foreignGlyph;
		}

		CHECK_MESSAGE(
			missingName == 0, fmt::format("{} of {} concepts have no Lucide icon named", missingName, static_cast<int>(UiIcon::Count)));
		CHECK_MESSAGE(missingCodePoint == 0,
			fmt::format("{} named icons are not in the pinned mapping -- Lucide renamed or dropped them", missingCodePoint));
		CHECK_MESSAGE(
			missingGlyph == 0, fmt::format("{} icons are not glyphs of the merged font, so they would draw nothing", missingGlyph));
		CHECK_MESSAGE(foreignGlyph == 0,
			fmt::format("{} icons are glyphs of the text font rather than of Lucide, so they would draw the wrong shape", foreignGlyph));
		CHECK_MESSAGE(outsidePrivateUse == 0, "{} icons resolved outside the Private Use Area", outsidePrivateUse);

		// 20.3: "one concept, one icon, and no icon used for two concepts". Two enum
		// members sharing a Lucide name would be one icon doing two jobs.
		std::unordered_map<std::string_view, int> uses;
		for (int index = 0; index < static_cast<int>(UiIcon::Count); ++index)
		{
			const std::string_view name = LucideName(static_cast<UiIcon>(index));
			if (!name.empty()) ++uses[name];
		}
		int doubled = 0;
		for (const auto& [name, count] : uses)
		{
			if (count > 1) ++doubled;
		}
		CHECK_MESSAGE(doubled == 0, "{} Lucide icons are used for two concepts", doubled);

		ImGui::DestroyContext();
	}
} // namespace TEST_SUITE("Editor")
