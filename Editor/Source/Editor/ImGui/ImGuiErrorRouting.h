// Dear ImGui's recoverable-error routing, docs/design/20-EditorUX.md section 20.13.3.
//
// ImGui detects the mistakes a UI code makes -- a window that extends its own bounds,
// an End() without a Begin(), an ID stack that does not balance -- and recovers from
// them silently unless someone listens. Left alone they are invisible: the panel draws
// something slightly wrong and nothing anywhere says so. Routing them into the log as
// an Error is what makes 13-Testing.md's "no unexpected error" check cover the UI, so
// a test whose frames produce one fails like any other test that logged an Error.
//
// Every ImGui context needs it installed, which means every place that creates one:
// ImGuiLayer for the editor's own, and each test that builds a context to drive a
// panel through.

#pragma once

namespace Basalt::Editor
{
	// Sends Dear ImGui's recoverable-error messages to the engine log as Error under
	// the tag "ImGui", and asks for ImGui's own assert on them in a debug build. Call
	// it once, after ImGui::CreateContext() and before the first frame.
	void InstallImGuiErrorRouting();
} // namespace Basalt::Editor
