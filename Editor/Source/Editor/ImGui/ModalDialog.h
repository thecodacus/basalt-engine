// Escape closes a modal dialog.
//
// Dear ImGui does not do this on its own, and it is not an oversight: `NavUpdateCancelRequest`
// closes the top of the popup stack only when the window on it is *not* modal
// (`imgui.cpp`, the `ImGuiWindowFlags_Modal` branch), because a modal stands for a
// question the program is waiting for an answer to and closing it on a stray key would
// answer it. So every dialog in the editor has to say for itself that Escape means
// "no", and saying it six times is how one of them ends up forgetting.
//
// The helper is called from inside a begun modal, before the dialog's own widgets. It
// closes the popup with ImGui rather than with a flag of the caller's, so a dialog that
// keeps state -- the folder browser keeps its open flag and its selection -- still sees
// the popup go away through the same path as its Cancel button.

#pragma once

#include <imgui.h>

namespace Basalt::Editor
{
	// True when Escape was pressed this frame, and it closes the modal that is open.
	// Call it after `BeginPopupModal` succeeded; the dialog carries on drawing its widgets
	// either way, exactly as it does after its own Cancel button.
	inline bool CloseModalOnEscape()
	{
		if (!ImGui::IsKeyPressed(ImGuiKey_Escape)) return false;
		ImGui::CloseCurrentPopup();
		return true;
	}
} // namespace Basalt::Editor
