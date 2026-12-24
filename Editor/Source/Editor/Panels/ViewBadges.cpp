// The viewport's view badges, docs/design/20-EditorUX.md section 20.8.2. See the header.

#include "ViewBadges.h"

#include "../ImGui/EditorTokens.h"

namespace Basalt::Editor
{
	const char* DebugViewLabel(Basalt::DebugViewMode mode)
	{
		switch (mode)
		{
			case Basalt::DebugViewMode::Lit:
				return "Lit";
			case Basalt::DebugViewMode::Normals:
				return "Normals";
			case Basalt::DebugViewMode::AmbientOcclusion:
				return "AO";
			case Basalt::DebugViewMode::ShadowCascades:
				return "ShadowCascades";
			case Basalt::DebugViewMode::Overdraw:
				return "Overdraw";
			case Basalt::DebugViewMode::Wireframe:
				return "Wireframe";
		}
		return "Lit";
	}

	std::vector<ViewBadge> BuildViewBadges(const ViewBadgeInputs& inputs)
	{
		std::vector<ViewBadge> badges;

		// The first two only when the editor's view is the one being rendered: over a running
		// game the debug view and the exposure are the game's, and a badge that named a view
		// nobody was looking at would be a lie.
		if (inputs.EditorVisuals && inputs.DebugView != Basalt::DebugViewMode::Lit)
		{
			badges.push_back(ViewBadge{ ViewBadgeKind::DebugView, DebugViewLabel(inputs.DebugView), true });
		}
		if (inputs.EditorVisuals && inputs.Exposure == ViewExposureMode::Locked)
		{
			badges.push_back(ViewBadge{ ViewBadgeKind::Exposure, "Exposure locked", true });
		}
		// Section 20.8.2's third reason, and the one that shows whatever the editor's own
		// visualisation is doing: a session with Simulate on is the only play state where the
		// image is not the game, and it is also the one a user is least likely to have put
		// there on purpose.
		if (inputs.Simulating)
		{
			badges.push_back(ViewBadge{ ViewBadgeKind::Simulating, "Simulating", false });
		}

		return badges;
	}

	ImVec4 ViewBadgePlateColour(const ViewBadgeState state)
	{
		switch (state)
		{
			case ViewBadgeState::Hovered:
				return Ui::Colour(Ui::BgLifted, 0.85f);
			case ViewBadgeState::Held:
				return Ui::Colour(Ui::BgPressed, 0.85f);
			case ViewBadgeState::Idle:
				break;
		}
		return Ui::Colour(Ui::BgRaised, 0.85f);
	}

	ImVec4 ViewBadgeTextColour()
	{
		return Ui::Colour(Ui::TextPrimary);
	}
} // namespace Basalt::Editor
