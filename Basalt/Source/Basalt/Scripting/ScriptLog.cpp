// The `Log` module, docs/design/09-Scripting.md section 9.6.5.
//
// Two things make this more than a switch over levels. The message is either the
// format string itself or `string.format` of it, which a script needs because a
// message with a `%` in it is otherwise a format error; and the record is
// attributed to the chunk and line that wrote it, which is what makes a warning
// in a game's log something an agent can act on.

#include "ScriptLog.h"

#include "Basalt/Core/Assert.h"
#include "ScriptApiBinding.h"

#include <lauxlib.h>
#include <lua.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Scripting
{
	namespace
	{
		// Set by BindScriptLog. Null means the state is not counting: the scratch
		// state parses a class table, it does not run a game (9.5.1).
		const ScriptApiRegistry* g_Registry = nullptr;

		// `tostring` of any value. luaL_tolstring never pushes and never fails,
		// which is what a message has to be able to do: a script logging nil has
		// to get "nil" and not a second error.
		[[nodiscard]] std::string TextOf(lua_State* state, int index)
		{
			std::size_t length = 0;
			const char* text = luaL_tolstring(state, index, &length);
			std::string result{ text != nullptr ? std::string_view(text, length) : std::string() };
			if (text != nullptr) lua_pop(state, 1);
			return result;
		}

		// Where in the script the call was made. Level 1 is the caller of this C
		// function, which is the line that wrote the call.
		struct ScriptPosition
		{
			std::string Chunk;
			std::uint32_t Line = 0;
		};

		ScriptPosition CallerPosition(lua_State* state)
		{
			ScriptPosition position;
			lua_Debug frame{};
			if (lua_getstack(state, 1, &frame) == 0) return position;
			// "l" alongside "S" is what fills currentline: without it the frame
			// carries the definition's lines and the caller's line stays zero.
			lua_getinfo(state, "Sl", &frame);
			// short_src is a fixed buffer in the frame, not a pointer, so there is
			// nothing to null-check.
			position.Chunk = frame.short_src;
			position.Line = static_cast<std::uint32_t>(frame.currentline > 0 ? frame.currentline : 0);
			return position;
		}

		// The message of one Log call: `tostring(fmt)` when nothing else was
		// passed, and `string.format(fmt, ...)` otherwise. The second spelling is
		// the script's own `string.format`, which is what the reference says and
		// keeps one reading of a format string; a bad one raises rather than
		// logging a half-formatted line.
		[[nodiscard]] std::string FormatMessage(lua_State* state, std::string_view function)
		{
			const int arguments = lua_gettop(state) - 1;
			if (arguments <= 0) return TextOf(state, 1);

			lua_getglobal(state, "string");
			lua_getfield(state, -1, "format");
			lua_remove(state, -2);
			if (!lua_isfunction(state, -1))
			{
				lua_pop(state, 1);
				ScriptRaise(state, "%.*s: the string library is not available", static_cast<int>(function.size()), function.data());
				return std::string();
			}

			// The arguments are already contiguous at the top of the stack, so the
			// function moves in front of them rather than the other way round.
			lua_insert(state, 1);
			const int callArguments = arguments + 1;
			if (lua_pcall(state, callArguments, 1, 0) != LUA_OK)
			{
				const std::string problem = TextOf(state, -1);
				ScriptRaise(state, "%.*s: %s", static_cast<int>(function.size()), function.data(), problem.c_str());
				return std::string();
			}

			std::string text = TextOf(state, -1);
			lua_pop(state, 1);
			return text;
		}

		void Write(lua_State* state, LogLevel level, std::string_view function)
		{
			WriteScriptLog(level, state, FormatMessage(state, function));
		}

		int LogTrace(lua_State* state)
		{
			Write(state, LogLevel::Trace, "Log.Trace");
			return 0;
		}

		int LogInfo(lua_State* state)
		{
			Write(state, LogLevel::Info, "Log.Info");
			return 0;
		}

		int LogWarn(lua_State* state)
		{
			Write(state, LogLevel::Warn, "Log.Warn");
			return 0;
		}

		int LogError(lua_State* state)
		{
			Write(state, LogLevel::Error, "Log.Error");
			return 0;
		}

		// One level of the module, in the order section 9.6.5 lists them. The
		// signature and the example live next to the function so a binding and its
		// description cannot drift apart.
		struct Level
		{
			std::string_view Name;
			ScriptFunction Function;
			std::string_view Signature;
			std::string_view Description;
			std::string_view Example;
		};

		const Level Levels[] = {
			{ "Trace", &LogTrace, "Log.Trace(fmt, ...)",
             "Logs at Trace, which compiles out of a Dist build. With no extra arguments `tostring(fmt)` is logged as it is, with no "
				"percent processing; otherwise `string.format(fmt, ...)` is logged and a bad format raises.",        "Log.Trace(\"spawned {0} at {1}\", count, position)" },
			{ "Info",  &LogInfo,  "Log.Info(fmt, ...)",
             "Logs at Info. The same two forms as `Log.Trace`, and `print` is this level of the tab-joined values.", "Log.Info(\"player joined\")"                        },
			{ "Warn",  &LogWarn,  "Log.Warn(fmt, ...)",  "Logs at Warn. A warning never faults a script instance.",
             "Log.Warn(\"no collider on {0}\", name)"																													 },
			{ "Error", &LogError, "Log.Error(fmt, ...)",
             "Logs at Error, and counts as an error in a test run: a case fails on one it did not expect.",          "Log.Error(\"save file is corrupt: {0}\", problem)"  },
		};

		// Installs one function on the module table, counted when there is a
		// registry to count against.
		void Install(lua_State* state, int tableIndex, const Level& level)
		{
			const std::string key{ level.Name };
			if (g_Registry == nullptr)
			{
				lua_pushcfunction(state, level.Function);
			}
			else
			{
				const auto id = g_Registry->FindID("Log", level.Name, ScriptApiKind::Function);
				ScriptPushFunction(state, level.Function, id, *g_Registry);
			}
			lua_setfield(state, tableIndex, key.c_str());
		}
	} // namespace

	void WriteScriptLog(LogLevel level, lua_State* state, std::string message)
	{
		// Read before the message is moved: the position comes from the Lua call
		// stack, which nothing here touches, and from the chunk name in the registry
		// rather than from anything owned.
		const ScriptPosition position = CallerPosition(state);
		Log::WriteScript(level, position.Chunk, position.Line, std::move(message));
	}

	void DescribeScriptLog(ScriptApiRegistry& registry)
	{
		for (const Level& level : Levels)
		{
			registry.Register({ .ID = 0,
				.Module = "Log",
				.Name = std::string(level.Name),
				.Kind = ScriptApiKind::Function,
				.Signature = std::string(level.Signature),
				.Description = std::string(level.Description),
				.Example = std::string(level.Example),
				.CallCount = 0 });
		}
	}

	void BindScriptLog(lua_State* state, const ScriptApiRegistry* registry)
	{
		g_Registry = registry;
		lua_createtable(state, 0, 4);
		// The table's absolute index, not -1: Install pushes a function first, which
		// moves the table down one.
		const int table = lua_absindex(state, -1);
		for (const Level& level : Levels)
			Install(state, table, level);
		lua_setglobal(state, "Log");
	}
} // namespace Basalt::Scripting
