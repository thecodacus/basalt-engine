// The `project.*` commands, docs/design/11-AgentControl.md section 11.4.3.
//
// Opening, creating, saving and closing projects, and the project's settings
// document. A project is the one thing an agent cannot fake: everything else in
// the interface reads its assets from somewhere, and this is where "somewhere" is
// decided.

#pragma once

namespace Basalt::Editor
{
	class CommandRegistry;
	class EditorLayer;

	// Registers the commands of section 11.4.3. Start-up only, from
	// EditorLayer::OnAttach: these handlers act on the editor's own project, so they
	// capture the layer whose context holds it.
	void RegisterProjectCommands(CommandRegistry& registry, EditorLayer& layer);
} // namespace Basalt::Editor
