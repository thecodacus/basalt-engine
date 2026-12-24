// The viewport's view badges and the grid of their geometry, docs/design/20-EditorUX.md
// section 20.8.2.
//
// Two halves live here because a badge is two questions, and only one of them needs the
// editor: what is this view doing that the game's view is not (a question about four
// values, answerable without a context, a renderer or a window), and what the pill looks
// like in each of the interaction states of section 20.5. Keeping the first one free of
// ImGui is what lets its test be a table rather than a frame.

#pragma once

#include "../EditorSettings.h"
#include "Basalt/Renderer/RenderScene.h"

#include <imgui.h>

#include <string>
#include <vector>

namespace Basalt::Editor
{
	// Section 10.3.1 shows AmbientOcclusion as "AO" and the other names as they are. The
	// toolbar's Debug View combo, the overflow menu and the view badge all name a mode with
	// the same word, which is why this is one function and not three.
	[[nodiscard]] const char* DebugViewLabel(Basalt::DebugViewMode mode);

	// One pill over the image. `ResetsSetting` says whether a click can put the view back:
	// section 20.8.2's "clicking it resets that setting" is only meaningful for a view the
	// user chose, and "Simulating" is a state of the session rather than a setting.
	enum class ViewBadgeKind
	{
		DebugView,
		Exposure,
		Simulating,
	};

	struct ViewBadge
	{
		ViewBadgeKind Kind = ViewBadgeKind::DebugView;
		std::string Text;
		bool ResetsSetting = false;
	};

	// The four things a badge can be about. A panel passes what it knows and nothing else:
	// `EditorVisuals` is section 20.8.2's "the view differs from the game's", which is only
	// true while the editor's own view is the one being rendered.
	struct ViewBadgeInputs
	{
		bool EditorVisuals = false;
		Basalt::DebugViewMode DebugView = Basalt::DebugViewMode::Lit;
		ViewExposureMode Exposure = ViewExposureMode::Auto;
		bool Simulating = false;
	};

	// Section 20.8.2's list, in its order: the debug view, the exposure, then Simulate.
	// Empty when the view is the game's view, which is when there is nothing to say.
	[[nodiscard]] std::vector<ViewBadge> BuildViewBadges(const ViewBadgeInputs& inputs);

	// The states of section 20.5, for the pill's plate. Idle is section 20.8.2's `bg.raised`
	// at 85%; a hover and a hold are the same two steps a control in a panel takes, because
	// "no control invents its own".
	enum class ViewBadgeState
	{
		Idle,
		Hovered,
		Held,
	};

	[[nodiscard]] ImVec4 ViewBadgePlateColour(ViewBadgeState state);

	// The text of a badge is a label and not an icon, so section 20.5.1's `text.primary`
	// applies whatever the state; it is here so a test can read it beside the plate.
	[[nodiscard]] ImVec4 ViewBadgeTextColour();
} // namespace Basalt::Editor
