#pragma once

// The `play` RPC commands, section 11.4.10 of 11-AgentControl.md.
//
// They take the play state machine of 10-Editor.md section 10.5 through
// `EditorLayer`, which owns the transitions, and read the session's clock from the
// runtime scene's own `TimeState`. Nothing here duplicates either.

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	class EditorLayer;

	// Registers the `play` commands. Call once, at start-up, before the server starts.
	void RegisterPlayCommands(CommandRegistry& registry, EditorLayer& layer);
} // namespace Basalt::Editor
