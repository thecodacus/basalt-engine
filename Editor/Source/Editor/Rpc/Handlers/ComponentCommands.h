#pragma once

// The `component` RPC namespace, docs/design/11-AgentControl.md section 11.4.6:
// what the engine's components are and what they hold.
//
// Everything here is described by the same reflection descriptors the inspector
// draws and the scene file stores, so the listing, the schema and what a write is
// held to cannot disagree -- the descriptors are the one authority (03-CoreSystems.md
// section 3.10).

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	// Registers `component.types`, `component.schema`, `component.add`,
	// `component.remove`, `component.get`, `component.set` and
	// `component.fitCollider`. Start-up only, from EditorLayer::OnAttach.
	void RegisterComponentCommands(CommandRegistry& registry);
} // namespace Basalt::Editor
