// The allocator, the watchdog and the sandbox, 09-Scripting.md sections 9.3.2
// and 9.3.3.

#include "ScriptVM.h"

#include "Basalt/Core/Log.h"
#include "ScriptLog.h"

#include <lauxlib.h>
#include <lua.h>

#include <array>
#include <cstdlib>
#include <string_view>

namespace Basalt::Scripting
{
	namespace
	{
		// The unit the soft-limit message reports in, 09-Scripting.md section
		// 9.3.3. Size-typed so the division does not widen a product.
		constexpr std::size_t BytesPerMegabyte = static_cast<std::size_t>(1024) * 1024;

		// The deadline of the call in flight. Lua gives a hook no user data of its
		// own -- 5.4.9 has no `lua_userdatum` -- and the engine is main-thread
		// only, so the call that is running is the one this thread started.
		struct WatchdogState
		{
			std::chrono::steady_clock::time_point Deadline{};
			int BudgetMs = 0;
			bool Active = false;
		};

		WatchdogState g_Watchdog{};

		// 09-Scripting.md section 9.3.3, step 4. The error unwinds the call that
		// is running and nothing else; what the caller does with it -- faulting an
		// instance, say -- is its business.
		void WatchdogHook(lua_State* state, lua_Debug*)
		{
			if (!g_Watchdog.Active) return;
			if (std::chrono::steady_clock::now() <= g_Watchdog.Deadline) return;
			luaL_error(state, "script exceeded time budget of %d ms (infinite loop?)", g_Watchdog.BudgetMs);
		}

		// A script's `print` is its console, so the line goes to the log with the
		// level the session asked for rather than to a console of its own. It is
		// also section 9.6.5's `Log.Info` of the tab-joined values, which is why it
		// is attributed the way that one is rather than as an engine message.
		int ScriptPrint(lua_State* state)
		{
			const int arguments = lua_gettop(state);
			std::string text;
			for (int argument = 1; argument <= arguments; ++argument)
			{
				if (argument > 1) text += "\t";
				// luaL_tolstring, not lua_tolstring: the second answers NULL for nil
				// and for a table, and a script printing either of those would build a
				// string view of nothing. This is `tostring`, which is what section
				// 9.6.5 says print joins.
				std::size_t length = 0;
				const char* value = luaL_tolstring(state, argument, &length);
				if (value != nullptr)
				{
					text.append(value, length);
					lua_pop(state, 1);
				}
			}
			WriteScriptLog(static_cast<LogLevel>(lua_tointeger(state, lua_upvalueindex(1))), state, std::move(text));
			return 0;
		}

		// `load` with the mode forced to text and a reader refused, 09-Scripting.md
		// section 9.3.2 step 3. A binary chunk is how a script would carry code the
		// engine never compiled and an agent never read.
		int ScriptLoad(lua_State* state)
		{
			// A reader function is refused with it: it would let a chunk arrive as
			// a stream of whatever the script could produce, byte by byte.
			if (lua_gettop(state) < 1 || !lua_isstring(state, 1)) return luaL_error(state, "load expects a chunk of text");

			std::size_t size = 0;
			const char* chunk = lua_tolstring(state, 1, &size);
			const std::string chunkName = luaL_optstring(state, 2, "=load");
			// Argument 3 is `mode`. It is read and dropped rather than passed on:
			// the mode is "t" whatever the script asked for.
			(void)luaL_optstring(state, 3, "t");

			if (luaL_loadbufferx(state, chunk, size, chunkName.c_str(), "t") != LUA_OK)
			{
				// The message is already on the stack, and Lua's own `load`
				// returns nil plus that message.
				luaL_pushfail(state);
				lua_insert(state, -2);
				return 2;
			}

			// Argument 4 is `env`, applied the way Lua applies it: as the first
			// upvalue of the new function, which is its `_ENV`.
			if (!lua_isnone(state, 4))
			{
				lua_pushvalue(state, 4);
				if (!lua_setupvalue(state, -2, 1)) lua_pop(state, 1);
			}
			return 1;
		}

		// `collectgarbage` restricted to the three modes that do not move the
		// collector's own state out from under the engine.
		int ScriptCollectGarbage(lua_State* state)
		{
			const std::string_view option = luaL_optstring(state, 1, "collect");
			if (option != "collect" && option != "count" && option != "step")
			{
				const std::string requested{ option };
				return luaL_error(state, "collectgarbage('%s') is not available to a script", requested.c_str());
			}
			// The original travelled as the upvalue when the global was replaced.
			lua_pushvalue(state, lua_upvalueindex(1));
			lua_pushvalue(state, 1);
			return lua_pcall(state, 1, 1, 0);
		}

		// A read or a write of a name that was never declared, 09-Scripting.md
		// section 9.3.2 step 7. A typo'd global is a bug, and a script that reads
		// one should hear about it rather than carry on with nil.
		std::string MissingGlobalName(lua_State* state, int index)
		{
			std::size_t length = 0;
			const char* name = lua_tolstring(state, index, &length);
			if (name != nullptr) return std::string(name, length);
			return lua_typename(state, lua_type(state, index));
		}

		int StrictIndex(lua_State* state)
		{
			return luaL_error(state, "%s", ("undeclared global '" + MissingGlobalName(state, 2) + "'").c_str());
		}

		int StrictNewIndex(lua_State* state)
		{
			const std::string message =
				"assignment to undeclared global '" + MissingGlobalName(state, 2) + "' (use 'local', or store shared data in Game)";
			return luaL_error(state, "%s", message.c_str());
		}

		void SetGlobalToNil(lua_State* state, std::string_view name)
		{
			lua_pushnil(state);
			lua_setglobal(state, std::string(name).c_str());
		}

		void SetFieldToNil(lua_State* state, std::string_view name)
		{
			lua_pushnil(state);
			lua_setfield(state, -2, std::string(name).c_str());
		}
	} // namespace

	void* ScriptAllocator(void* userData, void* pointer, std::size_t oldSize, std::size_t newSize)
	{
		ScriptMemoryState& memory = *static_cast<ScriptMemoryState*>(userData);
		// With a null pointer `oldSize` is a type tag, not a size
		// (09-Scripting section 9.3.3), so it only counts for a block that exists.
		const std::size_t previous = pointer != nullptr ? oldSize : 0;
		if (newSize == 0)
		{
			memory.Used -= previous < memory.Used ? previous : memory.Used;
			// A size of zero is Lua's way of asking for the block to be released,
			// so the block is released. Dropping the pointer without freeing it
			// leaked every allocation a script ever made, which LeakSanitizer
			// found in the editor's script import (09-Scripting section 9.3.3).
			std::free(pointer); // NOLINT(cppcoreguidelines-no-malloc)
			return nullptr;
		}

		const std::size_t used = memory.Used - previous + newSize;
		if (memory.HardLimit != 0 && used > memory.HardLimit) return nullptr;

		// The Lua allocator contract is realloc, which no container offers:
		// 14-CodeStyle section 14.3.2 allows the C functions here and only here,
		// and 09-Scripting section 9.3.3 specifies this very call.
		void* const block = std::realloc(pointer, newSize); // NOLINT(cppcoreguidelines-no-malloc)
		if (block == nullptr) return nullptr;
		memory.Used = used;
		if (memory.Peak < used) memory.Peak = used;
		if (memory.SoftLimit != 0 && used > memory.SoftLimit) memory.SoftLimitExceeded = true;
		return block;
	}

	void ScriptCheckSoftLimit(lua_State* state, ScriptMemoryState& memory)
	{
		if (!memory.SoftLimitExceeded) return;
		lua_gc(state, LUA_GCCOLLECT, 0);
		if (memory.Used > memory.SoftLimit && !memory.SoftLimitReported)
		{
			memory.SoftLimitReported = true;
			BS_CORE_ERROR_TAG("Script", "Lua memory above soft limit: {} MB (limit {} MB)", memory.Used / BytesPerMegabyte,
				memory.SoftLimit / BytesPerMegabyte);
		}
		memory.SoftLimitExceeded = false;
	}

	std::string DescribeMemoryError(std::string_view message, std::size_t hardLimit)
	{
		// Refusing an allocation is Lua's "not enough memory" and nothing more, so
		// the ceiling that produced it is added here rather than in the allocator,
		// which cannot raise a message of its own.
		const std::string text{ message };
		if (hardLimit == 0 || text.find("not enough memory") == std::string::npos) return std::string(text);
		return text + " (limit " + std::to_string(hardLimit) + " bytes)";
	}

	void ScriptWatchdogInstall(lua_State* state, int instructionsPerCheck)
	{
		// A mask of zero would switch hooks off, so the count mask is explicit.
		lua_sethook(state, &WatchdogHook, LUA_MASKCOUNT, instructionsPerCheck);
	}

	ScriptCallScope::ScriptCallScope(std::chrono::milliseconds budget)
	{
		// A budget of zero is the watchdog switched off, and a scope inside
		// another one shares its budget rather than starting a new one.
		if (budget.count() <= 0 || g_Watchdog.Active) return;
		g_Watchdog.Deadline = std::chrono::steady_clock::now() + budget;
		g_Watchdog.BudgetMs = static_cast<int>(budget.count());
		g_Watchdog.Active = true;
		m_Owned = true;
	}

	ScriptCallScope::~ScriptCallScope()
	{
		if (m_Owned) g_Watchdog.Active = false;
	}

	void ApplyScriptSandbox(lua_State* state, const ScriptSandboxSettings& settings)
	{
		// The process and the file system: nothing a script reaches for should be
		// able to run a command or open a file of its own choosing.
		for (const std::string_view name :
			{ std::string_view("io"), std::string_view("dofile"), std::string_view("loadfile"), std::string_view("warn") })
			SetGlobalToNil(state, name);

		if (settings.Session)
		{
			// `require` and `package` come back in M11.6 with the searchers of
			// 09-Scripting section 9.3.2 step 3, which read through the VFS. Until
			// then they are gone rather than left pointing at the file system.
			SetGlobalToNil(state, "require");
			SetGlobalToNil(state, "package");

			// debug keeps `traceback` and nothing else: getinfo, sethook and
			// friends reach the stack of the state and with it anything the engine
			// put there.
			lua_getglobal(state, "debug");
			if (lua_istable(state, -1))
			{
				for (const std::string_view name : { std::string_view("debug"), std::string_view("gethook"), std::string_view("getinfo"),
						 std::string_view("getlocal"), std::string_view("getmetatable"), std::string_view("getregistry"),
						 std::string_view("getupvalue"), std::string_view("getuservalue"), std::string_view("sethook"),
						 std::string_view("setlocal"), std::string_view("setupvalue"), std::string_view("setmetatable"),
						 std::string_view("upvalueid"), std::string_view("upvaluejoin") })
					SetFieldToNil(state, name);
			}
			lua_pop(state, 1);
		}
		else
		{
			// A state that only reads a class table has no use for any of them.
			for (const std::string_view name :
				{ std::string_view("package"), std::string_view("require"), std::string_view("debug"), std::string_view("load") })
				SetGlobalToNil(state, name);
		}

		// os stays for os.time and friends; only the process-level calls go.
		lua_getglobal(state, "os");
		if (lua_istable(state, -1))
		{
			for (const std::string_view name : { std::string_view("execute"), std::string_view("exit"), std::string_view("getenv"),
					 std::string_view("remove"), std::string_view("rename"), std::string_view("setlocale"), std::string_view("tmpname") })
				SetFieldToNil(state, name);
		}
		lua_pop(state, 1);

		// string keeps every function except dump: a bytecode string is a chunk
		// the engine never saw compiled.
		lua_getglobal(state, "string");
		if (lua_istable(state, -1)) SetFieldToNil(state, "dump");
		lua_pop(state, 1);

		// print and collectgarbage are replaced, not removed: a script that prints
		// must not fail, and the original of collectgarbage travels as the
		// upvalue of its replacement.
		lua_pushinteger(state, static_cast<std::int32_t>(settings.PrintLevel));
		lua_pushcclosure(state, &ScriptPrint, 1);
		lua_setglobal(state, "print");

		lua_getglobal(state, "collectgarbage");
		if (lua_isfunction(state, -1))
		{
			lua_pushvalue(state, -1);
			lua_pushcclosure(state, &ScriptCollectGarbage, 1);
			lua_setglobal(state, "collectgarbage");
		}
		lua_pop(state, 1);

		if (settings.Session)
		{
			lua_pushcfunction(state, &ScriptLoad);
			lua_setglobal(state, "load");

			// The persistent Game table, 09-Scripting.md section 9.3.2 step 6: the
			// one place a script may keep state between calls. It goes in before
			// `_G` gets strict, which is the last thing this function does.
			lua_newtable(state);
			lua_setglobal(state, "Game");

			// Strict globals, 09-Scripting.md section 9.3.2 step 7, and last of
			// all: every read above went through `_G`, and a strict table would
			// raise on the names this function has just removed.
			// `_G` goes on first: lua_setmetatable takes the table it sets from
			// the top of the stack and the object from the index.
			lua_getglobal(state, "_G");
			if (lua_istable(state, -1))
			{
				lua_newtable(state);
				lua_pushcfunction(state, &StrictIndex);
				lua_setfield(state, -2, "__index");
				lua_pushcfunction(state, &StrictNewIndex);
				lua_setfield(state, -2, "__newindex");
				lua_setmetatable(state, -2);
			}
			lua_pop(state, 1);
		}
	}

	ScriptError ParseLuaError(const std::string& chunkName, const char* text)
	{
		const std::string message = text != nullptr ? text : "unknown script error";
		// Lua drops the leading '@' or '=' of the chunk name from its position
		// prefix, so both forms are accepted here.
		const std::string withMark = chunkName + ":";
		const std::string withoutMark = (chunkName.starts_with('@') || chunkName.starts_with('=')) ? chunkName.substr(1) + ":" : withMark;
		const std::string& prefix = message.starts_with(withMark) ? withMark : withoutMark;
		if (!message.starts_with(prefix)) return ScriptError{ 0, message };

		std::size_t position = prefix.size();
		std::uint32_t line = 0;
		std::size_t digits = 0;
		while (position + digits < message.size() && message[position + digits] >= '0' && message[position + digits] <= '9')
		{
			line = line * 10 + static_cast<std::uint32_t>(message[position + digits] - '0');
			++digits;
		}
		if (digits == 0) return ScriptError{ 0, message };

		position += digits;
		if (position < message.size() && message[position] == ':')
		{
			++position;
			if (position < message.size() && message[position] == ' ') ++position;
		}
		return ScriptError{ line, message.substr(position) };
	}
} // namespace Basalt::Scripting
