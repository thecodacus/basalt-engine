// The audio half of the scripting API: the `Audio` module of docs/design/
// 09-Scripting.md section 9.6.11 and the `AudioSource` component methods of
// section 9.6.7.
//
// The split follows the rest of the folder. `DescribeScriptAudio` writes the
// module's five entries into a `ScriptApiRegistry` without a VM, which is what
// lets Docs/ScriptingAPI.md and the LuaLS stubs be generated at application
// start (section 9.5.1). `BindScriptAudio` installs the global `Audio` table
// on a session's VM and remembers the engine, the way ScriptPhysics.cpp and
// ScriptTime.cpp do. The nine `AudioSource*` callables are free functions so
// ScriptEntity.cpp can list them in its member table beside the physics
// methods; each one resolves its entity's `AudioSourceInstance` through the
// scene and raises the message section 9.5's verification order names when
// the session is not playing.

#pragma once

#include "Basalt/Scripting/ScriptApiRegistry.h"

#include <lua.h>

namespace Basalt::Scripting
{
	class ScriptEngine;

	void DescribeScriptAudio(ScriptApiRegistry& registry);
	void BindScriptAudio(lua_State* state, const ScriptApiRegistry* registry, ScriptEngine* engine);

	// Section 9.6.7's AudioSource methods, installed by ScriptEntity.cpp's member
	// table.
	int AudioSourcePlay(lua_State* state);
	int AudioSourceStop(lua_State* state);
	int AudioSourcePause(lua_State* state);
	int AudioSourceResume(lua_State* state);
	int AudioSourceIsPlaying(lua_State* state);
	int AudioSourceIsPaused(lua_State* state);
	int AudioSourceSeek(lua_State* state);
	int AudioSourceGetPlaybackPosition(lua_State* state);
	int AudioSourceGetLength(lua_State* state);
} // namespace Basalt::Scripting
