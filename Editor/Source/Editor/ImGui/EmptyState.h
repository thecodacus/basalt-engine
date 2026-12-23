#pragma once

#include "Basalt/Core/Base.h"
#include "EditorIcons.h"
#include "EditorTokens.h"

#include <imgui.h>

#include <string_view>

namespace Basalt::Editor
{
	// 20-EditorUX.md section 20.6.5: a panel with nothing to show is never blank. It
	// shows an icon, a title saying what is empty, one line saying how to fill it and at
	// most one button that does it -- centred, with `space.6` of padding.
	//
	// One helper rather than one copy per panel, because the panels that can be empty
	// would otherwise each centre their own way, and a blank panel is exactly the state a
	// user reads as "the editor is broken" rather than as "there is nothing here yet".
	struct EmptyState
	{
		/// The picture above the title. `DrawEmptyState` draws nothing for it when the
		/// atlas did not load, so a caller never has to know.
		UiIcon Icon = UiIcon::Asset;
		/// What is empty, in the panel's own words ("This scene is empty").
		std::string_view Title;
		/// How to fill it, one line ("Create an entity, or drag a model here.").
		std::string_view Line;
		/// The one action that fills it. Empty shows no button.
		std::string_view Button;
	};

	// What the block measures in an area of a given size, so a test can hold a panel to
	// "its empty state fits the panel it is drawn in" without drawing anything.
	struct EmptyStateLayout
	{
		/// How many lines the title wrapped to.
		int TitleLines = 0;
		/// How many lines the message wrapped to.
		int LineLines = 0;
		/// The whole block, button included.
		ImVec2 Size{ 0.0F, 0.0F };
	};

	// Measures with the font and sizes currently on the stack, so a caller that pushes a
	// smaller font first gets the measurement the block will really have. The area size is
	// part of the question: the text wraps to it, so a block measured without one is a
	// different block.
	[[nodiscard]] EmptyStateLayout MeasureEmptyState(const EmptyState& state, ImVec2 areaSize);

	// Draws the block centred in the rectangle `areaTopLeft`, `areaSize`, and returns
	// whether its button was clicked this frame. The block never comes within `space.6` of
	// the area's edges. `icons` may be an atlas that never loaded.
	bool DrawEmptyState(const EmptyState& state, EditorIcons& icons, ImVec2 areaTopLeft, ImVec2 areaSize);
} // namespace Basalt::Editor
