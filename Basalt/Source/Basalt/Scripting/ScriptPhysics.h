// The physics half of the Lua API: section 9.6.10's `Physics` module and
// section 9.6.7's `RigidBody` and `CharacterController` methods.
//
// It is a separate file from ScriptEntity.cpp even though the component methods
// are installed from that file's member table, because the two halves answer to
// different subsystems: the module is a set of free functions over the running
// scene's `PhysicsSystem`, while a component method is a method on one entity's
// proxy. What ScriptEntity.cpp needs from here is only the callable of each
// method, which is why the eighteen below are declared here and listed there.
//
// 07-Physics.md section 7.7 owns the semantics of every one of them, and
// section 9.6.10 owns the shape of the results. Neither is restated here: the
// bindings convert arguments, call the system and convert the answer back.

#pragma once

#include "Basalt/Scripting/ScriptApiRegistry.h"

#include <lua.h>

namespace Basalt::Scripting
{
	class ScriptEngine;

	// Describes section 9.6.10's eight functions, so that the reference and the
	// LuaLS stubs carry them without a session (section 9.5.1). The component
	// methods are described by the member table they are listed in.
	void DescribeScriptPhysics(ScriptApiRegistry& registry);

	// Installs the `Physics` global table and remembers `engine`, which is how the
	// module reaches the running scene (section 9.6.10: every function raises
	// "physics is not running" outside one).
	void BindScriptPhysics(lua_State* state, const ScriptApiRegistry* registry, ScriptEngine* engine);

	// --- Section 9.6.7's RigidBody methods, installed by ScriptEntity.cpp ---

	int RigidBodyAddForce(lua_State* state);
	int RigidBodyAddForceAtPosition(lua_State* state);
	int RigidBodyAddTorque(lua_State* state);
	int RigidBodyGetLinearVelocity(lua_State* state);
	int RigidBodySetLinearVelocity(lua_State* state);
	int RigidBodyGetAngularVelocity(lua_State* state);
	int RigidBodySetAngularVelocity(lua_State* state);
	int RigidBodyMovePosition(lua_State* state);
	int RigidBodyMoveRotation(lua_State* state);
	int RigidBodyIsSleeping(lua_State* state);
	int RigidBodyWakeUp(lua_State* state);
	int RigidBodySleep(lua_State* state);
	int RigidBodyGetMass(lua_State* state);
	int RigidBodySetMass(lua_State* state);

	// --- Section 9.6.7's CharacterController methods ---

	int CharacterMove(lua_State* state);
	int CharacterJump(lua_State* state);
	int CharacterSetVelocity(lua_State* state);
	int CharacterIsGrounded(lua_State* state);
	int CharacterGetGroundNormal(lua_State* state);
	int CharacterGetVelocity(lua_State* state);
} // namespace Basalt::Scripting
