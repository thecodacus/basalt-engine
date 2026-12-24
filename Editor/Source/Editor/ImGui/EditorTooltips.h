#pragma once

#include "Basalt/Core/Base.h"

#include <string_view>

namespace Basalt::Editor
{
	// 20-EditorUX.md section 20.6.2's tooltip: what the control does, the shortcut that
	// does it, and -- when the control cannot be used right now -- why and what would
	// make it usable.
	//
	// The three parts are separate strings because they are drawn in two colours and
	// because a control usually has one and not the others. `ImGui::SetTooltip` takes a
	// single printf string, which is why this exists: the shortcut of the specification
	// is `text.secondary`, and one colour for the whole line would put the shortcut on
	// the same footing as the name.
	struct EditorTooltip
	{
		std::string_view Name = {};
		std::string_view Shortcut = {};
		std::string_view Why = {};
	};

	namespace EditorTooltips
	{
		// Opens the tooltip for the item submitted last. The caller decides when: it
		// guards the call with its own hover test, because the flags belong to the item
		// and not to the tooltip -- a disabled control is only hovered with
		// ImGuiHoveredFlags_AllowWhenDisabled, and that is a decision about the control.
		//
		// A tooltip with nothing in it draws nothing, so a caller may pass one it built
		// from fields that are not always filled in.
		void Open(const EditorTooltip& tooltip);

		// The tooltip of a control that is greyed right now: `enabled` is the condition
		// the control's own `BeginDisabled` used, and `why` says what would enable it.
		// One entry point, because the alternative is a hover test with the flag right
		// and a tooltip in one panel and a hover test with the flag wrong in the next --
		// which is what a disabled control's missing tooltip always turned out to be.
		inline void WhenDisabled(bool hovered, bool enabled, std::string_view name, std::string_view why)
		{
			if (enabled || !hovered) return;
			Open(EditorTooltip{ name, {}, why });
		}
	} // namespace EditorTooltips
} // namespace Basalt::Editor
