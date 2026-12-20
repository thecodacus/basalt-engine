// The entity and component proxies of docs/design/09-Scripting.md section 9.5.3:
// the two userdata types a script holds a reference to, and the rules for
// resolving them.
//
// Neither is a handle into the ECS. EnTT relocates a component's storage when
// any component is added anywhere, so a component pointer taken once is a
// dangling pointer waiting for the next AddComponent; every field access here
// looks the component up again through the registry. An entity is looked up by
// UUID for the same reason: a handle survives the destruction of the entity it
// named, and only the UUID says whether it is still there.

#pragma once

#include "Basalt/Scene/Entity.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"

#include <lua.h>

#include <string>

namespace Basalt
{
	class Scene;
}

namespace Basalt::Scripting
{
	class ScriptEngine;

	// The Lua `Entity`. Section 9.5.3's table, with the name cached at creation
	// for the message a destroyed entity raises: by the time a script touches a
	// dead one there is no component left to ask what it was called.
	struct ScriptEntity
	{
		Scene* Context = nullptr;
		entt::entity Handle = entt::null;
		UUID ID;
		std::string Name;
	};

	// The Lua `Transform`, `RigidBody`, ... A pointer to the descriptor and the
	// entity it belongs to, and nothing else: the component itself is found on
	// every access.
	struct ComponentProxy
	{
		ScriptEntity Owner;
		const ComponentDescriptor* Descriptor = nullptr;
	};

	// Puts an entity on the stack as an `Entity`. Used by the engine when it
	// builds `self` (section 9.3.5 step 2), and by the bindings when they return
	// one from GetParent, GetChildren, ...
	void PushEntity(lua_State* state, Scene* context, entt::entity handle, const UUID id, std::string_view name);

	// Puts a component on the stack as its proxy.
	void PushComponentProxy(lua_State* state, const ComponentProxy& proxy);

	// The type of the value at `index`, or null. Both proxies answer to it, so a
	// binding that takes either one checks the type it was promised.
	const void* ProxyTypeOf(lua_State* state, int index, const char* metatableName);

	// Resolves the `Entity` at `index`, raising with section 9.5.3's message when
	// it no longer names a live entity. `what` names the API in the message, so a
	// script sees "Transform:GetWorldPosition: 'Player#9f3c...' has been
	// destroyed" rather than a bare complaint.
	Entity ResolveEntity(lua_State* state, int index, std::string_view what);

	// Installs the two proxy metatables, the `Entity` methods and the component
	// shorthand. `registry` may be null, which binds without counting -- the
	// scratch state used to parse a schema has no session to count against.
	void BindScriptEntity(lua_State* state, ScriptEngine* engine, const ScriptApiRegistry* registry);

	// Describes every entry section 9.5.3 installs: the Entity API of
	// 09-Scripting.md section 9.6.6, and one (Component, Field,
	// PropertyRead|PropertyWrite) pair per reflected field.
	void DescribeScriptEntity(ScriptApiRegistry& registry);
} // namespace Basalt::Scripting
