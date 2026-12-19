#pragma once

// The observation RPC commands: `log.*`, `events.*` and `stats.get`, sections
// 11.4.14, 11.4.17 and 11.4.18 of 11-AgentControl.md.
//
// They are the read-only half of the agent interface -- what the editor has
// been doing, what it has seen happen and how it is running -- and none of them
// is flagged Mutating, because none of them changes anything the user can undo.

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	class EditorLayer;

	// Registers the observation commands. Call once, at start-up, before the server
	// starts.
	void RegisterObservationCommands(CommandRegistry& registry, EditorLayer& layer);
} // namespace Basalt::Editor
