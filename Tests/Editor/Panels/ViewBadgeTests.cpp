// The viewport's view badge, docs/design/20-EditorUX.md section 20.8.2, and the three
// states of section 20.5 that its pill draws with.
//
// The badge is the only overlay that tells a user their viewport is not showing what the
// game shows, which makes it the one overlay worth testing twice over: once for the words
// (a badge that says "Lit" or names a view nobody switched on is worse than no badge) and
// once for the states, because section 20.5 opens with "no control invents its own".

#include "Editor/ImGui/EditorTokens.h"
#include "Editor/Panels/ViewBadges.h"

#include <doctest.h>
#include <spdlog/fmt/fmt.h>

#include <cmath>
#include <vector>

using namespace Basalt;
using namespace Basalt::Editor;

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
	TEST_CASE("UI: the view badge names what the view is doing")
	{
		using Basalt::Editor::BuildViewBadges;
		using Basalt::Editor::ViewBadgeInputs;
		using Basalt::Editor::ViewBadgeKind;

		// Section 20.8.2's condition is "whenever the view differs from the game's", so the
		// edit view left alone is silent: a badge over an ordinary viewport is noise.
		ViewBadgeInputs inputs;
		inputs.EditorVisuals = true;
		CHECK_MESSAGE(BuildViewBadges(inputs).empty(), "an ordinary edit view carries no badge");

		// A non-`Lit` debug view is named with the word the Debug View combo uses, so the
		// badge and the control that caused it cannot disagree.
		inputs.DebugView = DebugViewMode::Normals;
		std::vector<Basalt::Editor::ViewBadge> badges = BuildViewBadges(inputs);
		REQUIRE_MESSAGE(badges.size() == 1u, "one reason, one badge");
		CHECK_MESSAGE(badges[0].Text == "Normals", "the badge is named after the view");
		CHECK(badges[0].Kind == ViewBadgeKind::DebugView);
		CHECK_MESSAGE(badges[0].ResetsSetting, "the view is a setting the user chose, so a click puts it back");

		inputs.DebugView = DebugViewMode::AmbientOcclusion;
		badges = BuildViewBadges(inputs);
		REQUIRE(badges.size() == 1u);
		CHECK_MESSAGE(badges[0].Text == "AO", "section 10.3.1's spelling carries over to the badge");

		// A locked exposure is the other reason, and section 20.8.3 says the badge reads
		// "Exposure locked" while it is on.
		inputs.DebugView = DebugViewMode::Lit;
		inputs.Exposure = ViewExposureMode::Locked;
		badges = BuildViewBadges(inputs);
		REQUIRE(badges.size() == 1u);
		CHECK_MESSAGE(badges[0].Text == "Exposure locked", "section 20.8.3 names the badge itself");
		CHECK(badges[0].Kind == ViewBadgeKind::Exposure);
		CHECK(badges[0].ResetsSetting);

		// Section 20.8.3's Auto is what the badge puts back, and with it there is nothing
		// left to say.
		inputs.Exposure = ViewExposureMode::Auto;
		CHECK_MESSAGE(BuildViewBadges(inputs).empty(), "Auto exposure says nothing");

		// Both reasons at once: the section lists the debug view first and the exposure
		// second, and the two stack down the corner in that order.
		inputs.DebugView = DebugViewMode::Wireframe;
		inputs.Exposure = ViewExposureMode::Locked;
		badges = BuildViewBadges(inputs);
		REQUIRE(badges.size() == 2u);
		CHECK_MESSAGE(badges[0].Text == "Wireframe", "the debug view is the first pill");
		CHECK_MESSAGE(badges[1].Text == "Exposure locked", "the exposure is the second");

		// A running game renders with its own view, so the editor's debug view and exposure
		// are not what is on screen and naming them would be a lie.
		inputs.EditorVisuals = false;
		CHECK_MESSAGE(BuildViewBadges(inputs).empty(), "over a running game the editor's view says nothing");

		// Simulate is the exception: it is a state of the session rather than a setting, so
		// the badge appears whatever the editor's visualisation is doing and a click has
		// nothing to put back. Stopping the game from a badge over the image would be a
		// surprise, so the pill is not a button.
		inputs.Simulating = true;
		badges = BuildViewBadges(inputs);
		REQUIRE(badges.size() == 1u);
		CHECK_MESSAGE(badges[0].Text == "Simulating", "Simulate is the third reason");
		CHECK(badges[0].Kind == ViewBadgeKind::Simulating);
		CHECK_FALSE_MESSAGE(badges[0].ResetsSetting, "a state of the session is not a setting to reset");

		inputs.EditorVisuals = true;
		badges = BuildViewBadges(inputs);
		REQUIRE(badges.size() == 3u);
		CHECK_MESSAGE(badges[2].Text == "Simulating", "Simulate is last of the section's three");
	}

	TEST_CASE("UI: the view badge has the three states of the section")
	{
		namespace Ui = Basalt::Editor::Ui;
		using Basalt::Editor::ViewBadgePlateColour;
		using Basalt::Editor::ViewBadgeState;
		using Basalt::Editor::ViewBadgeTextColour;

		// Section 20.8.2: `bg.raised` at 85%. Not a plate of its own -- section 20.5 opens
		// with "no control invents its own".
		SameColour("idle is bg.raised at 85%", ViewBadgePlateColour(ViewBadgeState::Idle), Ui::Colour(Ui::BgRaised, 0.85f));
		SameColour("a hover raises the plate to bg.lifted", ViewBadgePlateColour(ViewBadgeState::Hovered), Ui::Colour(Ui::BgLifted, 0.85f));
		SameColour("a hold presses it to bg.pressed", ViewBadgePlateColour(ViewBadgeState::Held), Ui::Colour(Ui::BgPressed, 0.85f));

		// The same three surfaces, and the same 85%: a hover that also changed the alpha
		// would be a second rule beside the one the tokens carry.
		for (const ViewBadgeState state : { ViewBadgeState::Idle, ViewBadgeState::Hovered, ViewBadgeState::Held })
		{
			const ImVec4 colour = ViewBadgePlateColour(state);
			SameChannel("the plate is 85% opaque in every state", colour.w, 0.85f);
		}

		// Section 20.5.1: `text.primary` is for the label. The word on a badge is a label,
		// and unlike an icon it does not step quieter.
		SameColour("the text is text.primary", ViewBadgeTextColour(), Ui::Colour(Ui::TextPrimary));
	}
}
