#pragma once

// The `scene` RPC namespace, docs/design/11-AgentControl.md section 11.4.4: the
// scene files of a project, what is in the open one, and what the editor is doing
// to it.
//
// The file operations are EditorLayer's -- NewScene, OpenScene, SaveScene,
// RecoverAutosave -- because a scene file written by two code paths is a scene file
// with two ideas about `.meta` sidecars and the project's StartupScene. This file
// turns their Results into the shapes section 11.4.4 asks for.

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	class EditorLayer;

	// Registers `scene.new`, `scene.open`, `scene.save`, `scene.info`,
	// `scene.setSettings`, `scene.tree`, `scene.query`, `scene.dump`,
	// `scene.raycast` and `scene.recoverAutosave`. Start-up only, from
	// EditorLayer::OnAttach.
	void RegisterSceneCommands(CommandRegistry& registry, EditorLayer& layer);
} // namespace Basalt::Editor
