// The `engine.*` commands, docs/design/11-AgentControl.md section 11.4.1.
//
// These describe the interface and the running editor itself: what this build can
// do, whether it is alive, and what it is looking at. An agent asks instead of
// guessing, because a document can be a version behind and a running editor
// cannot.

#pragma once

namespace Basalt::Editor
{
	class CommandRegistry;

	// Registers the `engine.*` commands of section 11.4.1. Start-up only. Every
	// handler reads what it reports through EditorContext and Application::Get, so
	// none of them needs the layer that owns the registry.
	//
	// NOTE (implementation, M16.5): `engine.docs` answers all three names of section
	// 11.4.1. `AgentCommands` and `ScriptingAPI` are rendered from their registries at
	// call time -- the same functions that write the two committed files -- so the
	// answer describes the editor that is running rather than a copy of a document
	// beside it. `AgentGuide` is hand-written (M16.5) and is the one file staged with
	// the editor's own resources, under `Resources/Editor/Docs`, because it is the
	// document an agent reads before it sends anything.
	void RegisterEngineCommands(CommandRegistry& registry);
} // namespace Basalt::Editor
