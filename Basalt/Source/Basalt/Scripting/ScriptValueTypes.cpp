// The Lua bindings of the value types, docs/design/09-Scripting.md section 9.2.2.
//
// The bindings use the plain Lua C API rather than sol2 on purpose: a value has
// to exist while the script importer runs (04-AssetSystem.md section 4.4.8
// step 2), long before the session VM of section 9.3.2 exists, and all the
// importer needs is to read a value's components back.

#include "ScriptValueTypes.h"

#include <lauxlib.h>
#include <lua.h>

#include <array>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <span>
#include <string>

namespace Basalt::Scripting
{
	namespace
	{
		// The component names of each type, in the order the JSON of 09 section
		// 9.2.2 stores them.
		constexpr std::array<std::string_view, 2> Vec2ComponentNames = { "x", "y" };
		constexpr std::array<std::string_view, 3> Vec3ComponentNames = { "x", "y", "z" };
		constexpr std::array<std::string_view, 4> Vec4ComponentNames = { "x", "y", "z", "w" };
		constexpr std::array<std::string_view, 4> ColorComponentNames = { "r", "g", "b", "a" };
		constexpr std::array<std::string_view, 4> QuatComponentNames = { "x", "y", "z", "w" };

		// The implicit defaults of 09 section 9.2.2: a `Color()` a script leaves
		// empty is white and a `Quat()` is the identity.
		constexpr Vec2Value DefaultVec2{};
		constexpr Vec3Value DefaultVec3{};
		constexpr Vec4Value DefaultVec4{};
		constexpr ColorValue DefaultColor{};
		constexpr QuatValue DefaultQuat{};

		// A value type as the generic metamethods see it: the offsets let one
		// __index and one __newindex serve all five. The order is 09 section
		// 9.2.2's type table, which ReadScriptValue walks.
		struct ValueTypeInfo
		{
			std::string_view Name;                        // "Vec3"
			const char* MetatableName;                    // "Basalt.Vec3"
			std::span<const std::string_view> Components; // x, y, z
			std::size_t Size;
			const void* Default;
			std::array<std::size_t, 4> Offsets;
		};

		constexpr std::array<ValueTypeInfo, 5> ValueTypes = {
			ValueTypeInfo{ .Name = "Vec2",
						  .MetatableName = "Basalt.Vec2",
						  .Components = Vec2ComponentNames,
						  .Size = sizeof(Vec2Value),
						  .Default = &DefaultVec2,
						  .Offsets{ offsetof(Vec2Value, X), offsetof(Vec2Value, Y), 0, 0 }                                               },
			ValueTypeInfo{ .Name = "Vec3",
						  .MetatableName = "Basalt.Vec3",
						  .Components = Vec3ComponentNames,
						  .Size = sizeof(Vec3Value),
						  .Default = &DefaultVec3,
						  .Offsets{ offsetof(Vec3Value, X), offsetof(Vec3Value, Y), offsetof(Vec3Value, Z), 0 }                          },
			ValueTypeInfo{ .Name = "Vec4",
						  .MetatableName = "Basalt.Vec4",
						  .Components = Vec4ComponentNames,
						  .Size = sizeof(Vec4Value),
						  .Default = &DefaultVec4,
						  .Offsets{ offsetof(Vec4Value, X), offsetof(Vec4Value, Y), offsetof(Vec4Value, Z), offsetof(Vec4Value, W) }     },
			ValueTypeInfo{ .Name = "Color",
						  .MetatableName = "Basalt.Color",
						  .Components = ColorComponentNames,
						  .Size = sizeof(ColorValue),
						  .Default = &DefaultColor,
						  .Offsets{ offsetof(ColorValue, R), offsetof(ColorValue, G), offsetof(ColorValue, B), offsetof(ColorValue, A) } },
			ValueTypeInfo{ .Name = "Quat",
						  .MetatableName = "Basalt.Quat",
						  .Components = QuatComponentNames,
						  .Size = sizeof(QuatValue),
						  .Default = &DefaultQuat,
						  .Offsets{ offsetof(QuatValue, X), offsetof(QuatValue, Y), offsetof(QuatValue, Z), offsetof(QuatValue, W) }     }
		};

		const ValueTypeInfo* FindType(std::string_view name)
		{
			for (const ValueTypeInfo& info : ValueTypes)
			{
				if (info.Name == name) return &info;
			}
			return nullptr;
		}

		// The type of the userdata at `index`, or null. The name comes from the
		// metatable, so no per-type registry has to exist.
		const ValueTypeInfo* TypeOf(lua_State* state, int index)
		{
			if (lua_getmetatable(state, index) == 0) return nullptr;
			lua_getfield(state, -1, "__name");
			// Copied: the name leaves the stack with the two pops below.
			const std::string name = lua_isstring(state, -1) ? lua_tostring(state, -1) : std::string{};
			lua_pop(state, 2);
			return FindType(name);
		}

		// __index and __newindex for every type: the self is a userdata of that
		// type and the key one of its component names.
		int IndexField(lua_State* state)
		{
			const ValueTypeInfo* info = TypeOf(state, 1);
			if (info == nullptr) return 0;
			const std::string_view key = luaL_checkstring(state, 2);
			const char* data = static_cast<const char*>(lua_touserdata(state, 1));
			for (std::size_t component = 0; component < info->Components.size(); ++component)
			{
				if (info->Components[component] != key) continue;
				lua_pushnumber(state, *reinterpret_cast<const float*>(data + info->Offsets[component]));
				return 1;
			}
			lua_pushnil(state);
			return 1;
		}

		int NewIndexField(lua_State* state)
		{
			const ValueTypeInfo* info = TypeOf(state, 1);
			if (info == nullptr) return 0;
			const std::string_view key = luaL_checkstring(state, 2);
			char* data = static_cast<char*>(lua_touserdata(state, 1));
			for (std::size_t component = 0; component < info->Components.size(); ++component)
			{
				if (info->Components[component] != key) continue;
				*reinterpret_cast<float*>(data + info->Offsets[component]) = static_cast<float>(luaL_checknumber(state, 3));
				return 0;
			}
			const std::string unknown{ key };
			return luaL_error(state, "%s has no field '%s'", info->Name.data(), unknown.c_str());
		}

		int ToText(lua_State* state)
		{
			const ValueTypeInfo* info = TypeOf(state, 1);
			if (info == nullptr) return 0;
			const char* data = static_cast<const char*>(lua_touserdata(state, 1));
			std::string text = std::string(info->Name) + "(";
			for (std::size_t component = 0; component < info->Components.size(); ++component)
			{
				if (component > 0) text += ", ";
				text += std::to_string(*reinterpret_cast<const float*>(data + info->Offsets[component]));
			}
			text += ")";
			lua_pushstring(state, text.c_str());
			return 1;
		}

		const ValueTypeInfo& TypeAt(std::size_t index)
		{
			return ValueTypes[index];
		}

		// Pushes a value of `info` holding the implicit default.
		void PushValue(lua_State* state, const ValueTypeInfo& info)
		{
			char* data = static_cast<char*>(lua_newuserdata(state, info.Size));
			std::memcpy(data, info.Default, info.Size);
			luaL_setmetatable(state, info.MetatableName);
		}

		// The constructor of one type: the components come from the arguments and
		// a missing one keeps its default. Argument 1 is the type's own table,
		// because a table is called through its __call metamethod with itself as
		// the first argument.
		int ConstructValue(lua_State* state, std::size_t typeIndex)
		{
			const ValueTypeInfo& info = TypeAt(typeIndex);
			PushValue(state, info);
			char* data = static_cast<char*>(lua_touserdata(state, -1));
			for (std::size_t component = 0; component < info.Components.size(); ++component)
			{
				const int argument = static_cast<int>(component) + 2;
				if (argument > lua_gettop(state)) break;
				*reinterpret_cast<float*>(data + info.Offsets[component]) = static_cast<float>(luaL_checknumber(state, argument));
			}
			return 1;
		}

		int NewVec2(lua_State* state)
		{
			return ConstructValue(state, 0);
		}
		int NewVec3(lua_State* state)
		{
			return ConstructValue(state, 1);
		}
		int NewVec4(lua_State* state)
		{
			return ConstructValue(state, 2);
		}
		int NewColor(lua_State* state)
		{
			return ConstructValue(state, 3);
		}
		int NewQuat(lua_State* state)
		{
			return ConstructValue(state, 4);
		}

		// One global per type, callable like the constructor (`Vec3(0, 1, 0)`)
		// and holding the type's constants (`Quat.Identity`), which is why the
		// global is a table with a __call metamethod and not a function.
		void RegisterType(lua_State* state, std::size_t typeIndex, lua_CFunction constructor)
		{
			const ValueTypeInfo& info = TypeAt(typeIndex);
			lua_createtable(state, 0, 2);
			lua_newtable(state);
			lua_pushcfunction(state, constructor);
			lua_setfield(state, -2, "__call");
			lua_setmetatable(state, -2);
			lua_setglobal(state, info.Name.data());
		}

		// Creates one metatable per type, shared by every value of it.
		void RegisterMetatables(lua_State* state)
		{
			for (const ValueTypeInfo& info : ValueTypes)
			{
				if (luaL_newmetatable(state, info.MetatableName) == 0) continue; // bound already
				lua_pushstring(state, info.Name.data());
				lua_setfield(state, -2, "__name");
				lua_pushcfunction(state, &IndexField);
				lua_setfield(state, -2, "__index");
				lua_pushcfunction(state, &NewIndexField);
				lua_setfield(state, -2, "__newindex");
				lua_pushcfunction(state, &ToText);
				lua_setfield(state, -2, "__tostring");
				lua_pop(state, 1);
			}
		}
	} // namespace

	void BindScriptValueTypes(lua_State* state)
	{
		RegisterMetatables(state);
		RegisterType(state, 0, &NewVec2);
		RegisterType(state, 1, &NewVec3);
		RegisterType(state, 2, &NewVec4);
		RegisterType(state, 3, &NewColor);
		RegisterType(state, 4, &NewQuat);

		// Quat.Identity is the implicit default of a Quat property (09 section
		// 9.2.2), so a script writes it like any other value.
		lua_getglobal(state, "Quat");
		PushValue(state, TypeAt(4));
		lua_setfield(state, -2, "Identity");
		lua_pop(state, 1);
	}

	bool ReadScriptValue(lua_State* state, int index, std::string& name, std::vector<float>& components)
	{
		const ValueTypeInfo* info = TypeOf(state, index);
		if (info == nullptr) return false;
		const char* data = static_cast<const char*>(lua_touserdata(state, index));
		if (data == nullptr) return false;

		name = info->Name;
		components.clear();
		components.reserve(info->Components.size());
		for (std::size_t component = 0; component < info->Components.size(); ++component)
		{
			components.push_back(*reinterpret_cast<const float*>(data + info->Offsets[component]));
		}
		return true;
	}
} // namespace Basalt::Scripting
