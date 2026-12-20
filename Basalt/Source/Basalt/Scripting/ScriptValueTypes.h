// The value types a Lua script can hold, docs/design/09-Scripting.md section
// 9.2.2: Vec2, Vec3, Vec4, Color and Quat.
//
// A script writes `Default = Vec3(0, 1, 0)` in its property table, so the type
// has to exist before anything reads a property. The importer is the first user
// (04-AssetSystem.md section 4.4.8 step 2) and the scripting VM binds the same
// types for the instances of section 9.3.2.
//
// The header names no Lua type: `lua_State` is only ever passed as a pointer,
// and the binding itself lives in the .cpp, because 09 section 9.1 allows Lua
// and sol headers inside this folder only.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct lua_State;

namespace Basalt::Scripting
{
	// Plain component storage. The engine's math types are glm's; these exist
	// because Vec4 and Color are both four floats and Lua needs two distinct
	// types for them.
	struct Vec2Value
	{
		float X = 0.0f;
		float Y = 0.0f;
	};

	struct Vec3Value
	{
		float X = 0.0f;
		float Y = 0.0f;
		float Z = 0.0f;
	};

	struct Vec4Value
	{
		float X = 0.0f;
		float Y = 0.0f;
		float Z = 0.0f;
		float W = 0.0f;
	};

	// Colour components default to white, which is what a material's base colour
	// is when a script leaves it out (09 section 9.2.2).
	struct ColorValue
	{
		float R = 1.0f;
		float G = 1.0f;
		float B = 1.0f;
		float A = 1.0f;
	};

	struct QuatValue
	{
		float X = 0.0f;
		float Y = 0.0f;
		float Z = 0.0f;
		float W = 1.0f;
	};

	// Describes every callable and property the value types install, so that the
	// reference and the LuaLS stubs carry them without a session (section 9.5.1).
	void DescribeScriptValueTypes(ScriptApiRegistry& registry);

	// Registers the constructors (`Vec3(x, y, z)`), the component fields
	// (`v.x`, `c.r`), the methods, the operators and the constants of section
	// 9.6.2 on `state`, counting every call against `registry`. Calling it twice
	// on one state is a programmer error.
	//
	// `registry` may be null, which installs the same callables uncounted. Only
	// the scratch state of ScriptScratch.h does that: it parses a class table, it
	// does not run a game, and coverage is a property of a session.
	void BindScriptValueTypes(lua_State* state, const ScriptApiRegistry* registry);

	// Puts a value of the named type on the stack. `components` is in declaration
	// order and may be shorter than the type, in which case the rest keeps the
	// type's default. An unknown name is a programmer error and asserts, because
	// it means a binding and the table of types disagree.
	void PushScriptValue(lua_State* state, std::string_view name, std::span<const float> components);

	// True when `index` holds one of the value types; `components` then receives
	// its components in declaration order and `name` the Lua name of the type.
	// Anything else, including nil, gives false and leaves both untouched.
	bool ReadScriptValue(lua_State* state, int index, std::string& name, std::vector<float>& components);
} // namespace Basalt::Scripting
