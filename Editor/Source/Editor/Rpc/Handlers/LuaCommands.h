#pragma once

// The `lua` RPC namespace, section 11.4.15 of 11-AgentControl.md: `lua.eval`, the
// chunk an agent types when it wants to look at a running game rather than at the
// scene's data.
//
// The chunk runs in the session's VM, so section 9.7.3's compile, watchdog, sandbox
// and conversion are the engine's and not a second copy here. What the editor
// adds is the section 11.3.4 context rules and the `Logs` the chunk printed.

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	// Registers the `lua` commands. Call once, at start-up, before the server starts.
	void RegisterLuaCommands(CommandRegistry& registry);
} // namespace Basalt::Editor
