// Section 11.4.12's viewport camera commands: what §11-AgentControl.md
// 11.4.12 asks of the editor's own view.
//
// NOTE (M10.6/M10.8). All eight commands of section 11.4.12 are registered here.
// The image commands go through `ViewportPanel::Capture` and `ViewportPanel::Pick`,
// which render one frame at the size that is asked for and put the panel's own size
// back inside the same call (10-Editor.md 10.3.1). `captureSequence` is the one that
// spans frames: it queues the frames in batches of `Every` and takes a picture after
// each, and `captureRenderDoc` can only give the precondition error until there is a
// loader for the in-app API (the NOTE in 11-AgentControl.md 11.4.12).

#pragma once

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	class EditorLayer;

	void RegisterViewportCommands(CommandRegistry& registry, EditorLayer& layer);
} // namespace Basalt::Editor
