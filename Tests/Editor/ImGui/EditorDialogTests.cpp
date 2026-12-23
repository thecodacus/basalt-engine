// The dialogs of the File and Help menus, docs/design/10-Editor.md section 10.3: every
// one of them is asked for by a menu item and drawn from the chrome's status-bar pass,
// which is a different ImGui window. This is the test for the rule that follows from
// that: a popup has to be opened in the window that begins it.
//
// There is no unit test above the chrome itself because the defect is not in the
// chrome's logic -- the menu item fired and asked for the right dialog -- but in what
// ImGui does with the name it was given. These cases pin that behaviour down, so the
// shape of EditorChrome::SpendDialogRequest stays explained and a Dear ImGui upgrade
// that changed it would show up here rather than as five dead menu items.

#include "Editor/ImGui/ModalDialog.h"

#include <doctest.h>
#include <imgui.h>

using Basalt::Editor::CloseModalOnEscape;

namespace
{
	// Draws one frame of a host window holding `body`, and hands back whether the modal
	// was open at the end of it. `escape` puts the key down for that frame alone, which is
	// what `IsKeyPressed` reads: the transition is computed in NewFrame from the key state
	// the backend left in the IO.
	bool DrawDialogFrame(const char* popupId, bool escape, bool* drawn)
	{
		ImGuiIO& io = ImGui::GetIO();
		// A backend feeds keys through `AddKeyEvent`; the queue is drained by NewFrame,
		// which is what turns it into the press `IsKeyPressed` reads.
		io.AddKeyEvent(ImGuiKey_Escape, escape);

		ImGui::NewFrame();
		ImGui::Begin("##Host");
		// Raised once, the way a dialog's own draw site raises it. Raising it every frame
		// would re-open the popup the moment the dialog closed it, which is what the Cancel
		// button and Escape both do.
		if (!ImGui::IsPopupOpen(popupId, ImGuiPopupFlags_AnyPopupId)) ImGui::OpenPopup(popupId);
		if (ImGui::BeginPopupModal(popupId, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			*drawn = true;
			CloseModalOnEscape();
			ImGui::EndPopup();
		}
		ImGui::End();
		ImGui::EndFrame();
		return ImGui::IsPopupOpen(popupId, ImGuiPopupFlags_AnyPopupId);
	}
}

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: a popup is only the popup its own window opened")
	{
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(800.0F, 600.0F);

		// This test draws no pixels and has no backend, and with
		// IMGUI_DISABLE_OBSOLETE_FUNCTIONS the atlas cannot be rasterised by hand any more.
		// RendererHasTextures is the path ImGui leaves for a context that does not upload a
		// legacy texture: ImGui builds the atlas itself and does not insist that somebody
		// uploaded it, which is what a headless frame needs.
		io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

		// The id of a named widget is hashed with the id stack of the window that is
		// current when the name is asked for, so the same string in two windows names two
		// different popups. Every frame of this test draws a menu-bar-shaped window and a
		// host window, which is the pair the editor's chrome has.
		constexpr const char* Dialog = "Dialog###BasaltDialog";

		// What the menu items used to do: open the popup from the menu's window and begin
		// it from the host's. The menu closed, the request went nowhere, and nothing was
		// drawn -- which is how five menu items came to do nothing at all.
		bool begun = false;
		ImGui::NewFrame();
		ImGui::Begin("##MenuBar");
		ImGui::OpenPopup(Dialog);
		ImGui::End();
		ImGui::Begin("##Host");
		begun = ImGui::BeginPopupModal(Dialog, nullptr, ImGuiWindowFlags_AlwaysAutoResize);
		if (begun) ImGui::EndPopup();
		ImGui::End();
		ImGui::EndFrame();
		CHECK_MESSAGE(!begun, "a popup opened in one window is not the popup begun in another");

		// What the chrome does instead: the menu raises a request, and the request is
		// spent in the dialog's own draw, next to the BeginPopupModal it belongs to.
		bool requested = true;
		bool spent = false;
		for (int frame = 0; frame < 2; ++frame)
		{
			ImGui::NewFrame();
			ImGui::Begin("##MenuBar");
			ImGui::End();
			ImGui::Begin("##Host");
			if (requested)
			{
				requested = false;
				ImGui::OpenPopup(Dialog);
				spent = true;
			}
			begun = ImGui::BeginPopupModal(Dialog, nullptr, ImGuiWindowFlags_AlwaysAutoResize);
			if (begun) ImGui::EndPopup();
			ImGui::End();
			ImGui::EndFrame();
			if (begun) break;
		}
		CHECK_MESSAGE(spent, "the request is spent in the window that draws the dialog");
		CHECK_MESSAGE(begun, "and the dialog is there");

		ImGui::DestroyContext();
	}

	TEST_CASE("Editor: Escape closes a modal dialog")
	{
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(800.0F, 600.0F);
		io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

		constexpr const char* Dialog = "Dialog###BasaltEscape";
		bool drawn = false;

		// First the baseline, because the point of this case is that ImGui does *not* close
		// a modal on Escape by itself: `NavUpdateCancelRequest` closes the top of the popup
		// stack only when the window on it is not modal. If a Dear ImGui upgrade ever starts
		// closing them, the editor's own handling becomes a second answer to the same key and
		// this stops holding.
		CHECK_MESSAGE(DrawDialogFrame(Dialog, false, &drawn), "the dialog is open");
		CHECK(drawn);
		CHECK_MESSAGE(DrawDialogFrame(Dialog, false, &drawn), "and a frame with no key leaves it open");

		drawn = false;
		CHECK_MESSAGE(!DrawDialogFrame(Dialog, true, &drawn), "Escape closes the dialog the editor drew");
		CHECK_MESSAGE(drawn, "the frame it closed on is one the dialog was drawn in, so the key was read inside it");

		ImGui::DestroyContext();
	}
}
