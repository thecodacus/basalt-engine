// The `entity` RPC commands of docs/design/11-AgentControl.md section 11.4.5:
// create, createMany, destroy, duplicate, get, rename, setParent, setActive and
// setTag.
//
// Every mutation goes through an EditorCommand in Edit and through the scene
// directly in Play (section 11.3.4), and every one of them resolves its context and
// its entity reference through the two helpers the component namespace uses, so the
// two namespaces answer the same way for the same mistakes.

#pragma once

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	class EditorLayer;

	// Registers the nine `entity.*` methods on `registry`.
	void RegisterEntityCommands(CommandRegistry& registry, EditorLayer& layer);
} // namespace Basalt::Editor
