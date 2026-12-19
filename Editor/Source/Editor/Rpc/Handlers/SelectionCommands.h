#pragma once

// The `selection` RPC namespace, section 11.4.13 of 11-AgentControl.md: reading
// and writing what the editor has selected.
//
// Selection is editor state rather than scene state, so writing it is not an
// EditorCommand and never appears in the undo history (the section says so
// outright): an agent's click is not the user's, and undoing it would move the
// user's selection back to where the agent's was.

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	// Registers `selection.get` and `selection.set`. Call once, at start-up, before
	// the server starts. Neither command needs the layer: the selection and the edit
	// scene both live on the context.
	void RegisterSelectionCommands(CommandRegistry& registry);
} // namespace Basalt::Editor
