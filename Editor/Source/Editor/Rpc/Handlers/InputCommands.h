#pragma once

// The `input` RPC commands, section 11.4.11 of 11-AgentControl.md.
//
// They inject events into the engine's input system (03-CoreSystems.md section
// 3.6.5) rather than driving the editor, and they never advance frames: a caller
// that wants the game to see them follows up with `play.runFrames`.

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	class EditorLayer;

	// Registers the `input` commands. Call once, at start-up, before the server starts.
	void RegisterInputCommands(CommandRegistry& registry, EditorLayer& layer);
} // namespace Basalt::Editor
