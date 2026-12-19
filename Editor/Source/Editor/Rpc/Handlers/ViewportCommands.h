// Section 11.4.12's viewport camera commands: what §11-AgentControl.md
// 11.4.12 asks of the editor's own view.
//
// NOTE (M10.6). The four commands of section 11.4.12 that change no pixel --
// `getCamera`, `setCamera`, `focus` and `setDebugView` -- are registered here.
// The image commands are not: `screenshot`, `captureSequence`, `pick` and
// `captureRenderDoc` all need a render at a size and a target the viewport panel
// does not have today, because the panel renders into the offscreen target its
// ImGui image is taken from and defers a resize to the next frame
// (10-Editor.md 10.3.1). That is a piece of machinery of its own and comes
// after these, rather than a screenshot of whatever size the panel happens to be.

#pragma once

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	class EditorLayer;

	void RegisterViewportCommands(CommandRegistry& registry, EditorLayer& layer);
} // namespace Basalt::Editor
