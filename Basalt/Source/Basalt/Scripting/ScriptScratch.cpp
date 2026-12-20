// The scratch state: sandbox, watchdog, memory ceiling and the copy-out of a
// returned value.

#include "ScriptScratch.h"

#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "ScriptVM.h"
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
		// Tables nested deeper than this become null. It also breaks the cycle of
		// a table that contains itself.
		constexpr int MaxConvertDepth = 12;

		Json::Document ConvertValue(lua_State* state, int index, int depth);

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

	} // namespace

	struct ScratchState::Impl
	{
		explicit Impl(const ScratchLimits& limits) : Limits(limits)
		{
			Memory.HardLimit = limits.MemoryLimitBytes;
			State = lua_newstate(&ScriptAllocator, &Memory);
			if (State == nullptr) return;
			// lua_newstate takes the allocator, so the libraries are opened here
			// rather than by luaL_newstate.
			luaL_openlibs(State);
			BindScriptValueTypes(State, nullptr);
			// A class table is read, not run: its print goes to the log at trace
			// and none of a session's extras are wanted.
			ApplyScriptSandbox(State, ScriptSandboxSettings{ LogLevel::Trace, false });
			ScriptWatchdogInstall(State, ScriptWatchdogInstructions / 10);
		}

		~Impl()
		{
			if (State != nullptr) lua_close(State);
		}

		ScratchLimits Limits;
		ScriptMemoryState Memory;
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
			result.Errors.push_back(ScriptError{ unparsable.Line, DescribeMemoryError(unparsable.Message, m_Impl->Memory.HardLimit) });
			lua_pop(state, 1);
			return result;
		}

		// Only what runs is watched; compiling is bounded by the memory ceiling.
		// A mask of zero would switch hooks off, so the count mask is explicit.
		int status = LUA_ERRRUN;
		{
			const ScriptCallScope scope(m_Impl->Limits.TimeBudget);
			status = lua_pcall(state, 0, 1, 0);
		}
		ScriptCheckSoftLimit(state, m_Impl->Memory);

		if (status != LUA_OK)
		{
			const ScriptError failed = ParseLuaError(chunkName, lua_tostring(state, -1));
			result.Errors.push_back(ScriptError{ failed.Line, DescribeMemoryError(failed.Message, m_Impl->Memory.HardLimit) });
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
