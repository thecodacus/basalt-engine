// The Lua half of the API registry, docs/design/09-Scripting.md section 9.5.1.

#include "ScriptApiBinding.h"

#include "Basalt/Core/Assert.h"

#include <lauxlib.h>
#include <lua.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace Basalt::Scripting
{
	namespace
	{
		// The three upvalues, in the order they are pushed: the function first,
		// because a C closure can only be reached through another closure and the
		// counted trampoline is what the script actually calls.
		constexpr int FunctionUpvalue = 1;
		constexpr int IdUpvalue = 2;
		// The registry a bound closure counts against. Carried as an upvalue
		// rather than looked up: a test binds against its own registry, and a VM
		// has no way to answer "which registry".
		constexpr int RegistryUpvalue = 3;

		// Counts one call and runs the function the closure was built around.
		int CountedCall(lua_State* state)
		{
			const ScriptFunction function = reinterpret_cast<ScriptFunction>(lua_touserdata(state, lua_upvalueindex(FunctionUpvalue)));
			const auto id = static_cast<std::uint32_t>(lua_tointeger(state, lua_upvalueindex(IdUpvalue)));
			auto* registry = static_cast<const ScriptApiRegistry*>(lua_touserdata(state, lua_upvalueindex(RegistryUpvalue)));
			registry->Hit(id);
			return function(state);
		}
	} // namespace

	void ScriptPushFunction(lua_State* state, ScriptFunction function, std::uint32_t id, const ScriptApiRegistry& registry)
	{
		// A function pointer is not an object pointer, and the two are the same size
		// here by construction: a C function is reached through a light userdata that
		// holds it and nothing else.
		lua_pushlightuserdata(state, reinterpret_cast<void*>(function));
		lua_pushinteger(state, static_cast<std::int64_t>(id));
		lua_pushlightuserdata(state, const_cast<ScriptApiRegistry*>(&registry));
		lua_pushcclosure(state, &CountedCall, 3);
	}

	void ScriptRaise(lua_State* state, const char* format, ...)
	{
		// Formatted here rather than handed to luaL_error, so that a message
		// carrying a '%' of its own -- a file name, a format string a script passed
		// through -- is not read as a second one.
		char buffer[1024];
		va_list arguments;
		va_start(arguments, format);
		std::vsnprintf(buffer, sizeof(buffer), format, arguments);
		va_end(arguments);
		luaL_error(state, "%s", buffer);
		// Nothing runs here: luaL_error longjmps to the error handler. Saying so is
		// what lets the declaration above be [[noreturn]] and keeps every caller from
		// carrying a return that can never be reached.
		std::abort();
	}

	std::string ScriptTypeName(lua_State* state, int index)
	{
		return lua_typename(state, lua_type(state, index));
	}

	void ScriptSetFunction(lua_State* state, int tableIndex, std::string_view name, ScriptFunction function, std::uint32_t id,
		const ScriptApiRegistry& registry)
	{
		BS_CORE_ASSERT(id < registry.GetEntries().size(), "'{}' was never described", name);
		const std::string key{ name };
		ScriptPushFunction(state, function, id, registry);
		lua_setfield(state, tableIndex, key.c_str());
	}

	void ScriptSetMetamethod(lua_State* state, int metatableIndex, std::string_view metamethod, ScriptFunction function)
	{
		const std::string name{ metamethod };
		lua_pushcfunction(state, function);
		lua_setfield(state, metatableIndex, name.c_str());
	}
} // namespace Basalt::Scripting
