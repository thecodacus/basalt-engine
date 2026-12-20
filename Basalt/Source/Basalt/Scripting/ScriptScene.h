// The `Scene` module of docs/design/09-Scripting.md section 9.6.8: the part of
// the scene a script reaches without holding one.
//
// Everything here works on the scene the session is driving. A session is not a
// scene -- it outlives the scene it ran in -- so the module asks the engine
// every time rather than keeping a pointer, and answers with a raise when
// there is no scene: "there is no scene" and "there is no such entity" are
// different things for a script to tell apart.
//
// `Scene.Instantiate` is M14 and is not bound here: it needs a prefab instance
// to clone, which is the part of the asset system that arrives with it.

#pragma once

#include "Basalt/Scripting/ScriptApiRegistry.h"

#include <lua.h>

namespace Basalt::Scripting
{
	class ScriptEngine;

	// Describes the twelve entries section 9.6.8 installs, minus `Instantiate`.
	void DescribeScriptScene(ScriptApiRegistry& registry);

	// Installs the `Scene` global. `engine` may be null, which binds without
	// counting -- the scratch state used to parse a schema has no session.
	void BindScriptScene(lua_State* state, const ScriptApiRegistry* registry, ScriptEngine* engine);
} // namespace Basalt::Scripting
