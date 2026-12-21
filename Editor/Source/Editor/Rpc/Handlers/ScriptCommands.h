#pragma once

// The `script` RPC commands, section 11.4.9 of 11-AgentControl.md: the four that
// author a script (`script.create`, `script.read`, `script.write`, `script.validate`).
//
// A script is a Lua file under `Assets/`, so these go through the asset manager's
// text source write and read the file back the way the importer does. What a source
// *means* is section 4.4.8's business: `ParseScriptSchema` reads the class table's
// `Properties` without an import, which is what lets `script.write` answer whether
// what it just wrote is a valid script in the same call.

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	// Registers the authoring `script` commands. Call once, at start-up, before the
	// server starts.
	void RegisterScriptCommands(CommandRegistry& registry);
} // namespace Basalt::Editor
