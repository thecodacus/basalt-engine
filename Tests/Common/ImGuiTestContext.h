// A Dear ImGui context for a test that drives a panel, docs/design/20-EditorUX.md
// section 20.13.2.
//
// ImGui needs no window and no GPU to lay items out, which is what lets a test draw a
// real panel and read what ImGui made of it. What the test must not have to remember
// is the rest: the atlas path the engine's backend uses, and the routing that turns
// ImGui's recoverable-error messages into Errors in the log (section 20.13.3) so the
// test environment's unexpected-error check sees them.

#pragma once

#include "Editor/ImGui/ImGuiErrorRouting.h"

#include <imgui.h>

namespace Basalt::Testing
{
	// Creates an ImGui context sized for a panel of `width` by `height` pixels and
	// installs the editor's error routing, with the debug build's assert turned back
	// off: a test reports every error a frame produced rather than ending the run at
	// the first. The caller draws its frames with ImGui::NewFrame()/EndFrame() and
	// destroys the context when the test is done.
	//
	// Any context a previous pass of this test case left behind is destroyed first.
	// A doctest SUBCASE runs the whole test case body again for every branch it takes,
	// and the `DestroyContext` at the end of a body is not reached on the passes that
	// only enter one branch -- so without this the second pass would leak a context and,
	// worse, `ImGui::CreateContext` *restores the previous context* when there is one
	// (imgui.cpp), leaving the test drawing into the context its first pass used, with
	// that pass's windows still in it.
	inline void BeginImGuiTestContext(float width, float height)
	{
		if (ImGui::GetCurrentContext() != nullptr) ImGui::DestroyContext();
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2{ width, height };
		// The engine's backend declares that it uploads the atlas itself
		// (ImGuiRendererNvrhi.cpp), so ImGui builds the atlas and does not insist that
		// somebody hands it a legacy texture.
		io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
		io.Fonts->AddFontDefault();
		Editor::InstallImGuiErrorRouting();
		io.ConfigErrorRecoveryEnableAssert = false;
	}
} // namespace Basalt::Testing
