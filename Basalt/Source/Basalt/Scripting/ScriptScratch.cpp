// The scratch state: sandbox, watchdog, memory ceiling and the copy-out of a
// returned value.

#include "ScriptScratch.h"

#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "ScriptValueTypes.h"

#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <string_view>

namespace Basalt::Scripting
{
	namespace
	{
		// How often the watchdog hook runs. Every call costs a clock read, so the
		// interval trades responsiveness against overhead; 10000 instructions is
		// well under a millisecond of work.
		constexpr int WatchdogInstructions = 10000;

		// Tables nested deeper than this become null. It also breaks the cycle of
		// a table that contains itself.
		constexpr int MaxConvertDepth = 12;

		// The deadline of the run in flight. The hook has no user data of its own,
		// and a scratch state only ever runs on the thread that created it.
		thread_local std::chrono::steady_clock::time_point g_WatchdogDeadline{};

		void WatchdogHook(lua_State* state, lua_Debug*)
		{
			if (std::chrono::steady_clock::now() < g_WatchdogDeadline) return;
			luaL_error(state, "script ran longer than its time budget");
		}

		// The memory ceiling of one state, 09-Scripting.md section 9.3.3. Refusing
		// an allocation makes Lua raise "not enough memory", which the run turns
		// into a script error like any other.
		struct MemoryGuard
		{
			std::size_t Limit = 0;
			std::size_t Used = 0;
		};

		void* ScratchAllocate(void* userData, void* pointer, std::size_t oldSize, std::size_t newSize)
		{
			MemoryGuard& guard = *static_cast<MemoryGuard*>(userData);
			// With a null pointer `oldSize` is a type tag, not a size (09-Scripting
			// section 9.3.3), so it only counts for a block that exists.
			const std::size_t previous = pointer != nullptr ? oldSize : 0;
			if (newSize == 0)
			{
				guard.Used -= previous < guard.Used ? previous : guard.Used;
				// A size of zero is Lua's way of asking for the block to be released,
				// so the block is released. Dropping the pointer without freeing it
				// leaked every allocation a script ever made, which LeakSanitizer
				// found in the editor's script import (09-Scripting section 9.3.3).
				std::free(pointer); // NOLINT(cppcoreguidelines-no-malloc)
				return nullptr;
			}
			const std::size_t used = guard.Used - previous + newSize;
			if (guard.Limit != 0 && used > guard.Limit) return nullptr;
			// The Lua allocator contract is realloc, which no container offers:
			// 14-CodeStyle section 14.3.2 allows the C functions here and only
			// here, and 09-Scripting section 9.3.3 specifies this very call.
			void* const block = std::realloc(pointer, newSize); // NOLINT(cppcoreguidelines-no-malloc)
			if (block == nullptr) return nullptr;
			guard.Used = used;
			return block;
		}

		// Lua's own error text is "<chunk>:<line>: <message>"; the chunk name is
		// known here, so the line is read after it rather than by scanning for a
		// colon the path may contain.
		ScriptError ParseLuaError(const std::string& chunkName, const char* text)
		{
			const std::string message = text != nullptr ? text : "unknown script error";
			// Lua drops the leading '@' or '=' of the chunk name from its position
			// prefix, so both forms are accepted here.
			const std::string withMark = chunkName + ":";
			const std::string withoutMark =
				(chunkName.starts_with('@') || chunkName.starts_with('=')) ? chunkName.substr(1) + ":" : withMark;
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

		Json::Document ConvertValue(lua_State* state, int index, int depth);

		// Refusing an allocation is Lua's "not enough memory" and nothing more, so
		// the ceiling that produced it is added here rather than in the allocator,
		// which cannot raise a message of its own.
		std::string WithMemoryLimit(const std::string& message, const ScratchLimits& limits)
		{
			if (message.find("not enough memory") == std::string::npos) return message;
			return message + " (limit " + std::to_string(limits.MemoryLimitBytes) + " bytes)";
		}

		// The JSON key of a table key. lua_isstring covers numbers as well, and
		// their text form is exactly what JSON would use as a name; anything else
		// has no name, so it becomes the empty one.
		std::string KeyText(lua_State* state, int index)
		{
			if (lua_isstring(state, index)) return lua_tostring(state, index);
			return std::string{};
		}

		// A table becomes a JSON array when it is a sequence and an object
		// otherwise; a table mixing the two is an object whose keys are the
		// decimal form of the numbers.
		Json::Document ConvertTable(lua_State* state, int index, int depth)
		{
			if (depth >= MaxConvertDepth) return Json::Document();

			const int tableIndex = lua_absindex(state, index);
			// rawlen, not len: a __len metamethod could be a script function and
			// running it outside the call would escape as a C++ exception.
			const std::int64_t length = static_cast<std::int64_t>(lua_rawlen(state, tableIndex));

			Json::Document object = Json::Document::object();
			Json::Document array = Json::Document::array();
			bool sawObjectKey = false;

			lua_pushnil(state);
			while (lua_next(state, tableIndex) != 0)
			{
				const bool isKeyInSequence =
					lua_isinteger(state, -2) && lua_tointeger(state, -2) >= 1 && lua_tointeger(state, -2) <= length;
				Json::Document converted = ConvertValue(state, lua_gettop(state), depth + 1);
				if (isKeyInSequence)
				{
					array.push_back(std::move(converted));
				}
				else
				{
					sawObjectKey = true;
					object[KeyText(state, -2)] = std::move(converted);
				}
				lua_pop(state, 1); // the value; the key stays for lua_next
			}

			if (sawObjectKey) return object;
			if (array.empty()) return object; // an empty table reads as an empty object
			// A sequence with a hole keeps it as null, so the length the table
			// reports is what the array ends up with.
			while (static_cast<std::int64_t>(array.size()) < length)
				array.push_back(Json::Document());
			return array;
		}

		Json::Document ConvertValue(lua_State* state, int index, int depth)
		{
			switch (lua_type(state, index))
			{
				case LUA_TBOOLEAN:
					return Json::Document(lua_toboolean(state, index) != 0);
				case LUA_TNUMBER:
				{
					const lua_Number number = lua_tonumber(state, index);
					const bool whole = std::floor(number) == number && std::fabs(number) < 9.0e15;
					return whole ? Json::Document(static_cast<std::int64_t>(number)) : Json::Document(number);
				}
				case LUA_TSTRING:
				{
					std::size_t length = 0;
					const char* text = lua_tolstring(state, index, &length);
					return FileSystem::FromUtf8(std::string_view(text, length));
				}
				case LUA_TTABLE:
					return ConvertTable(state, index, depth);
				default:
					break;
			}

			// A value type is the array of its components (09-Scripting.md
			// section 9.2.2). Anything else - a function, a thread, a userdata
			// nothing bound - has no JSON form and becomes null.
			std::string typeName;
			std::vector<float> components;
			if (!ReadScriptValue(state, index, typeName, components)) return Json::Document();

			Json::Document array = Json::Document::array();
			for (const float component : components)
				array.push_back(component);
			return array;
		}

		// print in a scratch run: a class table that prints while it loads must
		// not fail and must not flood the console, so the line goes to the log at
		// trace level instead.
		int ScratchPrint(lua_State* state)
		{
			const int arguments = lua_gettop(state);
			std::string text;
			for (int argument = 1; argument <= arguments; ++argument)
			{
				if (argument > 1) text += "\t";
				std::size_t length = 0;
				const char* value = lua_tolstring(state, argument, &length);
				text += value != nullptr ? std::string_view(value, length) : std::string_view(lua_tostring(state, argument));
			}
			BS_CORE_TRACE_TAG("Script", "{}", text);
			return 0;
		}

		// collectgarbage restricted to the modes a scratch run may use,
		// 09-Scripting.md section 9.3.3.
		int ScratchCollectGarbage(lua_State* state)
		{
			const std::string_view option = luaL_optstring(state, 1, "collect");
			if (option != "collect" && option != "count" && option != "step")
			{
				const std::string requested{ option };
				return luaL_error(state, "collectgarbage('%s') is not available while a script is imported", requested.c_str());
			}
			// The original travelled as the upvalue when the global was replaced.
			lua_pushvalue(state, lua_upvalueindex(1));
			lua_pushvalue(state, 1);
			return lua_pcall(state, 1, 1, 0);
		}

		// 09-Scripting.md section 9.3.3: a class table cannot reach the process.
		void ApplySandbox(lua_State* state)
		{
			// debug goes too: with it a script could reach the stack of the state
			// and with it anything the engine put there later.
			for (const std::string_view name : { std::string_view("io"), std::string_view("package"), std::string_view("require"),
					 std::string_view("debug"), std::string_view("dofile"), std::string_view("loadfile"), std::string_view("load") })
			{
				lua_pushnil(state);
				lua_setglobal(state, std::string(name).c_str());
			}

			// os stays for os.time and friends; only the process-level calls go.
			lua_getglobal(state, "os");
			if (lua_istable(state, -1))
			{
				for (const std::string_view name :
					{ std::string_view("execute"), std::string_view("exit"), std::string_view("remove"), std::string_view("rename"),
						std::string_view("setlocale"), std::string_view("tmpname"), std::string_view("getenv") })
				{
					lua_pushnil(state);
					lua_setfield(state, -2, std::string(name).c_str());
				}
			}
			lua_pop(state, 1);

			// print and collectgarbage are replaced, not removed: a class table
			// that prints while it loads must not fail, and the original of
			// collectgarbage travels as the upvalue of its replacement.
			lua_pushcfunction(state, &ScratchPrint);
			lua_setglobal(state, "print");

			lua_getglobal(state, "collectgarbage");
			if (lua_isfunction(state, -1))
			{
				lua_pushvalue(state, -1);
				lua_pushcclosure(state, &ScratchCollectGarbage, 1);
				lua_setglobal(state, "collectgarbage");
			}
			lua_pop(state, 1);
		}

	} // namespace

	struct ScratchState::Impl
	{
		explicit Impl(const ScratchLimits& limits) : Limits(limits)
		{
			State = lua_newstate(&ScratchAllocate, &Guard);
			if (State == nullptr) return;
			// The ceiling applies to the script, not to the state that was just
			// built with it.
			Guard.Limit = limits.MemoryLimitBytes;
			// lua_newstate takes the allocator, so the libraries are opened here
			// rather than by luaL_newstate.
			luaL_openlibs(State);
			BindScriptValueTypes(State);
			ApplySandbox(State);
		}

		~Impl()
		{
			if (State != nullptr) lua_close(State);
		}

		ScratchLimits Limits;
		MemoryGuard Guard;
		lua_State* State = nullptr;
	};

	ScratchState::ScratchState(const ScratchLimits& limits) : m_Impl(std::make_unique<Impl>(limits))
	{
	}

	ScratchState::~ScratchState() = default;

	ScratchResult ScratchState::Evaluate(const std::string& source, const std::string& chunkName)
	{
		ScratchResult result;
		lua_State* state = m_Impl->State;
		if (state == nullptr)
		{
			result.Errors.push_back(ScriptError{ 0, "the script state could not be created" });
			return result;
		}

		lua_settop(state, 0);
		if (luaL_loadbufferx(state, source.data(), source.size(), chunkName.c_str(), "t") != LUA_OK)
		{
			const ScriptError unparsable = ParseLuaError(chunkName, lua_tostring(state, -1));
			result.Errors.push_back(ScriptError{ unparsable.Line, WithMemoryLimit(unparsable.Message, m_Impl->Limits) });
			lua_pop(state, 1);
			return result;
		}

		// Only what runs is watched; compiling is bounded by the memory ceiling.
		// A mask of zero would switch hooks off, so the count mask is explicit.
		g_WatchdogDeadline = std::chrono::steady_clock::now() + m_Impl->Limits.TimeBudget;
		lua_sethook(state, &WatchdogHook, LUA_MASKCOUNT, WatchdogInstructions);
		const int status = lua_pcall(state, 0, 1, 0);
		lua_sethook(state, nullptr, 0, 0);

		if (status != LUA_OK)
		{
			const ScriptError failed = ParseLuaError(chunkName, lua_tostring(state, -1));
			result.Errors.push_back(ScriptError{ failed.Line, WithMemoryLimit(failed.Message, m_Impl->Limits) });
			lua_pop(state, 1);
			return result;
		}

		result.IsTable = lua_istable(state, -1);
		result.TypeName = lua_typename(state, lua_type(state, -1));
		try
		{
			// Copying reads fields, and a field read can run a script through
			// __index. Nothing is inside a call here, so an error would leave the
			// state; it becomes one more entry instead.
			result.Returned = ConvertValue(state, lua_gettop(state), 0);
		}
		catch (const std::exception& error)
		{
			result.Errors.push_back(ScriptError{ 0, error.what() });
		}
		lua_pop(state, 1);
		return result;
	}
} // namespace Basalt::Scripting
