#pragma once

// The `Context` parameter every scene, entity and component command takes,
// section 11.3.4 of 11-AgentControl.md.
//
// The four rules are the same in all twenty-odd commands that take a Context, and
// getting one of them wrong in one command would make that command lie about what
// it wrote. So they are written here once.

#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Editor/PlaySession.h"

namespace Basalt
{
	class Scene;
}

namespace Basalt::Editor
{
	class EditorContext;

	// Which scene a command acts on, and whether it is the one the user is editing.
	struct ResolvedSceneContext
	{
		// The scene to read or write. Never null: an editor with no project is
		// refused before this is reached. `Target` rather than `Scene`, because a
		// member that names the type of its own declaration is -Wchanges-meaning.
		Scene* Target = nullptr;
		SceneContext Context = SceneContext::Edit;

		[[nodiscard]] bool IsPlay() const { return Context == SceneContext::Play; }
	};

	// Resolves `Context` out of `params`, which may not have it.
	//
	// The default is Play while the state is Playing or Paused and Edit otherwise
	// (§11.3.4). `"Play"` in Edit is InvalidState, and so is a `mutating` command
	// asking for Edit while the editor is playing -- the edit scene is not being
	// rendered then, and a write to it would be invisible until the user stopped.
	[[nodiscard]] Result<ResolvedSceneContext> ResolveSceneContext(EditorContext& context, const Json::Document& params, bool mutating);

	// The `Context` property every command that takes one declares, with §11.3.4's
	// default described. Used by the params schemas, not by the handlers.
	[[nodiscard]] Json::Document ContextParamSchema();
} // namespace Basalt::Editor
