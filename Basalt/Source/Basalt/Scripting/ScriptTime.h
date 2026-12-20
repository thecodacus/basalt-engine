// The `Time` module, docs/design/09-Scripting.md section 9.6.13.
//
// Every field is a read of the scene's own TimeState rather than a copy the
// engine keeps for scripts, because the scene is the only thing that advances
// time: a cached delta would be one frame stale in a callback that runs
// between two updates, and `TimeScale` written from a script has to reach the
// scene's fixed step or it would do nothing.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"

struct lua_State;

namespace Basalt
{
	class ScriptEngine;
}

namespace Basalt::Scripting
{
	// Describes `Time.DeltaTime` and its five siblings, so that the reference
	// carries them without a session (section 9.5.1).
	void DescribeScriptTime(ScriptApiRegistry& registry);

	// Installs the `Time` global on `state`, counting every read and the one
	// write against `registry`. The engine is where the scene being driven lives,
	// and it is what answers with its TimeState; before `OnSceneStart` and after
	// `OnSceneStop` there is none and every field reads zero, which is what a
	// paused scene reads anyway.
	void BindScriptTime(lua_State* state, const ScriptApiRegistry* registry, ScriptEngine* engine);
} // namespace Basalt::Scripting
