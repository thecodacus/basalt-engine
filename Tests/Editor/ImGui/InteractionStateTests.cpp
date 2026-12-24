// The editor's interaction states, docs/design/20-EditorUX.md section 20.5.
//
// The section opens with "Every interactive element has exactly these states, drawn with
// these tokens. No control invents its own." Two halves of that are worth a test, and
// they are checked in two places: the backgrounds belong to the style, so
// EditorUiTokenTests.cpp's "Editor: the theme's colours are the tokens" reads them off
// the style the editor builds. What is left here is the one state a token table cannot
// express -- an icon button's glyph, whose colour depends on whether the button is on and
// whether the cursor is over it.

#include "Common/ImGuiTestContext.h"
#include "Editor/ImGui/EditorIcons.h"
#include "Editor/ImGui/EditorTokens.h"
#include "Editor/ImGui/ImGuiLayer.h"

#include <doctest.h>
#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <cmath>

using namespace Basalt;

namespace
{
	// One comparison per channel: a chain of them can only report that something differed.
	void SameChannel(const char* what, float actual, float expected)
	{
		CHECK_MESSAGE(std::abs(actual - expected) < 0.002f, fmt::format("{}: got {:.3f}, expected {:.3f}", what, actual, expected));
	}

	void SameColour(const char* what, ImVec4 actual, ImVec4 expected)
	{
		SameChannel(what, actual.x, expected.x);
		SameChannel(what, actual.y, expected.y);
		SameChannel(what, actual.z, expected.z);
		SameChannel(what, actual.w, expected.w);
	}
} // namespace

TEST_SUITE("Editor")
{
	// Section 20.5.2: off is no fill and an icon in `text.secondary`; on is a `bg.lifted`
	// fill and the icon in the accent; hover raises an off icon to `text.primary` and
	// leaves an on one the accent. Section 20.5.1 says the same of an idle control's icon
	// generally: `text.primary` is for the label, and an icon beside it is a step quieter.
	TEST_CASE("UI: an icon button has the three states of the section")
	{
		namespace Ui = Basalt::Editor::Ui;
		using Basalt::Editor::ButtonGlyphColour;
		using Basalt::Editor::EditorIcons;

		Basalt::Testing::BeginImGuiTestContext(200.0F, 200.0F);
		// The hovered state is `text.primary`, which is a token and not a constant, so the
		// test asks the theme the editor actually draws with rather than Dear ImGui's
		// default palette.
		Basalt::Editor::ImGuiLayer::ApplyTheme(16);

		SameColour("an idle glyph is text.secondary, not text.primary", ButtonGlyphColour(EditorIcons::ButtonState::Normal, false),
			Ui::Colour(Ui::TextSecondary));
		SameColour("the cursor over it raises it to text.primary", ButtonGlyphColour(EditorIcons::ButtonState::Normal, true),
			Ui::Colour(Ui::TextPrimary));
		SameColour("a button that is on is the accent", ButtonGlyphColour(EditorIcons::ButtonState::On, false), Ui::Colour(Ui::Accent));
		SameColour("and stays the accent under the cursor", ButtonGlyphColour(EditorIcons::ButtonState::On, true), Ui::Colour(Ui::Accent));
		// Section 20.5.1's `Accent` state is the button that owns the state of the whole
		// frame, Play: it is a mode too, so the cursor does not make it louder.
		SameColour(
			"the accent state is the accent either way", ButtonGlyphColour(EditorIcons::ButtonState::Accent, true), Ui::Colour(Ui::Accent));

		// The idle glyph has to be quieter than the text beside it, which is the whole
		// point of the rule; a comparison of two tokens says so without naming bytes.
		CHECK_MESSAGE(Ui::RelativeLuminance(Ui::TextSecondary) < Ui::RelativeLuminance(Ui::TextPrimary),
			"and text.secondary really is the step quieter of the two");

		ImGui::DestroyContext();
	}
} // namespace TEST_SUITE("Editor")
