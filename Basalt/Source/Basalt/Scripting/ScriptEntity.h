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

	// The proxy argument a component method was called on, or null when slot
	// `index` holds anything else. A binding of a method listed in the component
	// member table needs it to reach the entity again, since a proxy names its
	// entity rather than holding it (section 9.5.3).
	const ComponentProxy* ScriptProxyAt(lua_State* state, int index);

	// The entity behind the `Entity` value at `index`, and nil if there is none.
	// Section 9.5.3's Entity is a userdata, so a value of any other type is the
	// wrong type: `name` names the function in the message that is raised. The
	// entity itself is NOT checked here -- a destroyed entity is a legal argument
	// (section 9.5.3's rule) and each caller says what "gone" means for it.
	[[nodiscard]] Entity ReadEntity(lua_State* state, int index, std::string_view name);

	// What the proxy at `index` names, for section 11.4.15's return-value
	// conversion: `kind` is "Entity" or "Component", `id` and `name` the entity
	// behind it, and `component` the reflected type a component proxy stands for
	// (empty for an Entity). False for any value that is not one of the two.
	//
	// A destroyed entity still answers with what it kept -- section 9.5.3's rule
	// that a proxy names the entity it was taken from, not the entity that is
	// there now -- so an agent can read what a chunk returned about a thing that
	// has since been destroyed.
	bool DescribeScriptProxy(lua_State* state, int index, std::string& kind, UUID& id, std::string& name, std::string& component);

	// Installs the two proxy metatables, the `Entity` methods and the component
	// shorthand. `registry` may be null, which binds without counting -- the
	// scratch state used to parse a schema has no session to count against.
	void BindScriptEntity(lua_State* state, ScriptEngine* engine, const ScriptApiRegistry* registry);

	// Describes every entry section 9.5.3 installs: the Entity API of
	// 09-Scripting.md section 9.6.6, and one (Component, Field,
	// PropertyRead|PropertyWrite) pair per reflected field.
	void DescribeScriptEntity(ScriptApiRegistry& registry);
} // namespace Basalt::Scripting
