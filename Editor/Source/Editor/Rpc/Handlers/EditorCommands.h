// The `editor.*` commands, docs/design/11-AgentControl.md section 11.4.2.
//
// The undo stack, the quit path and the state of the editor as a whole. These are
// the commands an agent reaches for when it has to know whether its own edits are
// still there -- and the ones that let a session end from the outside.

#pragma once

namespace Basalt::Editor
{
	class CommandRegistry;
	class EditorLayer;

	// Registers the commands of section 11.4.2. Start-up only, from
	// EditorLayer::OnAttach: `editor.quit` asks the layer to close, so these handlers
	// capture the layer that owns the registry.
	void RegisterEditorCommands(CommandRegistry& registry, EditorLayer& layer);
} // namespace Basalt::Editor
