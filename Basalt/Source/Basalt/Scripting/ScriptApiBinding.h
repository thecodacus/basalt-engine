// The Lua half of the API registry: turning a described entry into a callable
// a script can reach. docs/design/09-Scripting.md section 9.5.1.
//
// `ScriptApiRegistry.h` deliberately touches no Lua, which is what lets the
// reference and the LuaLS stubs be generated without a session. The moment a
// callable is installed that split ends, and this header is the seam: it takes a
// plain C function and an entry ID and installs a version that counts.
//
// The bindings in this folder are written against the Lua C API rather than
// sol2, because a value type has to exist while the script importer runs (04
// section 4.4.8 step 2), long before the session VM of 09 section 9.3.2 exists.
// The macros below therefore install C functions; `ScriptApiRegistry.h`'s note
// about `BS_SCRIPT_*` waiting for "the first real usertype" is settled here.

#pragma once

#include "Basalt/Scripting/ScriptApiRegistry.h"

#include <cstdint>
#include <string>
#include <string_view>

struct lua_State;

namespace Basalt::Scripting
{
	// A plain Lua C function.
	using ScriptFunction = int (*)(lua_State*);

	// Pushes `function` wrapped so that a call records a hit against `id` before
	// running it. The wrapper carries the ID and the registry as upvalues, so
	// installing costs no allocation beyond the closure itself and a bound VM
	// keeps working against the registry it was bound to.
	//
	// Operators and the other metamethods are not API entries -- `ScriptApiKind`
	// has no kind for them and the reference would have to name a function `+` --
	// so they are installed directly by `ScriptSetMetamethod`, uncounted.
	void ScriptPushFunction(lua_State* state, ScriptFunction function, std::uint32_t id, const ScriptApiRegistry& registry);

	// Raises one of section 9.5.4's errors -- the C-API spelling of the
	// `ScriptRaise` the section names, and the reason the bindings in this folder
	// are written against the C API rather than sol2.
	//
	// Marked [[noreturn]], because it is: the luaL_error at the end of its definition
	// unwinds the call and no caller sees control come back.
	//
	// It used to be left unmarked so that every caller could supply "the value control
	// would have reached with" after a raise, and the returns that made were dead code
	// all along: MSVC works that out at the /GL link and /W4 /WX turns C4702 into a
	// build failure. Neither compiler is told that Lua's luaL_error never returns, so
	// the definition ends with an abort of its own to say it, and callers stop at the
	// raise.
	[[noreturn]] void ScriptRaise(lua_State* state, const char* format, ...);

	// Installs `function` as the field `name` of the table at `tableIndex",
	// counted against `id`. Asserts that the entry was described.
	void ScriptSetFunction(lua_State* state, int tableIndex, std::string_view name, ScriptFunction function, std::uint32_t id,
		const ScriptApiRegistry& registry);

	// Installs `function` as a metamethod of the metatable whose registry index
	// is at `metatableIndex`. Uncounted, as above.
	void ScriptSetMetamethod(lua_State* state, int metatableIndex, std::string_view metamethod, ScriptFunction function);

	// The name Lua gives the value at `index`, as section 9.5.4's messages spell an
	// argument it did not expect: "number", "string", "table", "nil".
	[[nodiscard]] std::string ScriptTypeName(lua_State* state, int index);

	// BS_SCRIPT_FUNCTION(registry, table, Module, Name, callable)
	// BS_SCRIPT_METHOD(registry, usertype, Module, Name, callable)
	//
	// The two differ only in what they are installed on -- a named table for a
	// module function, a metatable for a usertype method -- and both look the ID
	// up with FindID, which asserts that Describe ran first. A property registers
	// both halves, or only the read half when the member is read-only; component
	// fields never use these macros at all, because section 9.5.3 installs those
	// generically from reflection, one pair per reflected field.
#define BS_SCRIPT_FUNCTION(registry, table, Module, Name, function) \
	::Basalt::Scripting::ScriptSetFunction(                         \
		state, table, Name, function, (registry).FindID(Module, Name, ::Basalt::Scripting::ScriptApiKind::Function), (registry))

#define BS_SCRIPT_METHOD(registry, metatable, Module, Name, function) \
	::Basalt::Scripting::ScriptSetFunction(                           \
		state, metatable, Name, function, (registry).FindID(Module, Name, ::Basalt::Scripting::ScriptApiKind::Method), (registry))

#define BS_SCRIPT_PROPERTY_READ(registry, metatable, Module, Name, function) \
	::Basalt::Scripting::ScriptSetFunction(                                  \
		state, metatable, Name, function, (registry).FindID(Module, Name, ::Basalt::Scripting::ScriptApiKind::PropertyRead), (registry))

#define BS_SCRIPT_PROPERTY_WRITE(registry, metatable, Module, Name, function) \
	::Basalt::Scripting::ScriptSetFunction(                                   \
		state, metatable, Name, function, (registry).FindID(Module, Name, ::Basalt::Scripting::ScriptApiKind::PropertyWrite), (registry))
} // namespace Basalt::Scripting
