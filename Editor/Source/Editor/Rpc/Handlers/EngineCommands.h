// The `engine.*` commands, docs/design/11-AgentControl.md section 11.4.1.
//
// These are the commands that need nothing but the registry: they describe the
// interface itself, which is what lets an agent find out what this build can do
// instead of guessing from a document that may be a version behind.

#pragma once

namespace Basalt::Editor
{
	class CommandRegistry;

	// Registers the commands of section 11.4.1 that exist so far. Start-up only.
	//
	// NOTE (M10.2): `engine.listCommands` only. `engine.info` and `engine.ping`
	// need the editor's own state -- the GPU, the project, the frame counter -- and
	// come with the rest of the `engine.*` family in M10.3, along with the
	// `editor.*`, `project.*` and `selection.*` commands.
	void RegisterEngineCommands(CommandRegistry& registry);
} // namespace Basalt::Editor
