// The session VM of 09-Scripting.md section 9.3: creation, the sandbox, the
// watchdog and `Evaluate`.

#include "ScriptEngine.h"

#include "Basalt/FileSystem/FileSystem.h"
#include "ScriptVM.h"

#include <lauxlib.h>
#include <lua.h>
#include <sol/sol.hpp>

#include <chrono>
#include <cmath>
#include <string>
#include <vector>

namespace Basalt::Scripting
{
	namespace
	{
		// The registry of 09-Scripting.md section 9.5.1. A pointer rather than an
		// object so that ShutdownGlobal really releases it and GetApiRegistry has
		// something to assert on afterwards.
		std::unique_ptr<ScriptApiRegistry> g_ApiRegistry;

		// How deep a returned table is copied, 09-Scripting.md section 9.7.3.
		constexpr int MaxEvaluateDepth = 16;

		// The tables on the path from the root to the value being copied. A table
		// that contains itself is a cycle, and the copy stops there rather than
		// running until the stack does. Stack indices, so the path is only ever
		// valid for the state that is being copied.
		bool IsOnCyclePath(const std::vector<int>& path, int index)
		{
			for (const int entry : path)
				if (entry == index) return true;
			return false;
		}

		std::string Describe(lua_State* state, int index)
		{
			switch (lua_type(state, index))
			{
				case LUA_TFUNCTION:
					return "<function>";
				case LUA_TTHREAD:
					return "<thread>";
				default:
					return "<userdata>";
			}
		}

		Json::Document ConvertEvaluated(lua_State* state, int index, int depth, const std::vector<int>& path);

		Json::Document ConvertEvaluatedTable(lua_State* state, int index, int depth, const std::vector<int>& parentPath)
		{
			if (depth >= MaxEvaluateDepth) return FileSystem::FromUtf8("<max depth>");

			const int tableIndex = lua_absindex(state, index);
			if (IsOnCyclePath(parentPath, tableIndex)) return FileSystem::FromUtf8("<cycle>");
			std::vector<int> path{ parentPath };
			path.push_back(tableIndex);

			const std::int64_t length = static_cast<std::int64_t>(lua_rawlen(state, tableIndex));
			Json::Document object = Json::Document::object();
			Json::Document array = Json::Document::array();
			bool sawObjectKey = false;

			// rawlen and rawget rather than len: a metamethod could be a script
			// function, and running one while copying would put script code back
			// into a call that is only reading.
			lua_pushnil(state);
			while (lua_next(state, tableIndex) != 0)
			{
				const std::int64_t key = lua_isinteger(state, -2) ? lua_tointeger(state, -2) : 0;
				const bool inSequence = key >= 1 && key <= length;
				Json::Document converted = ConvertEvaluated(state, lua_gettop(state), depth + 1, path);
				if (inSequence)
				{
					array.push_back(std::move(converted));
				}
				else
				{
					sawObjectKey = true;
					std::size_t nameLength = 0;
					const char* name = lua_tolstring(state, -2, &nameLength);
					object[name != nullptr ? std::string(name, nameLength) : std::string()] = std::move(converted);
				}
				lua_pop(state, 1); // the value; the key stays for lua_next
			}

			if (sawObjectKey) return object;
			if (array.empty()) return object; // an empty table reads as an empty object
			// A sequence with a hole keeps it as null, so the length the table
			// reports is the length the array ends up with.
			while (static_cast<std::int64_t>(array.size()) < length)
				array.push_back(Json::Document());
			return array;
		}

		Json::Document ConvertEvaluated(lua_State* state, int index, int depth, const std::vector<int>& path)
		{
			switch (lua_type(state, index))
			{
				case LUA_TNIL:
					return Json::Document();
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
					return ConvertEvaluatedTable(state, index, depth, path);
				default:
					break;
			}
			// A value type is the array of its components once the bindings of
			// M11.5 exist; until then only the three placeholders above are.
			return FileSystem::FromUtf8(Describe(state, index));
		}
	} // namespace

	struct ScriptEngine::Impl
	{
		ScriptSessionSettings Settings;
		// Declared before the state so it outlives it: Lua frees its last block
		// inside lua_close, which the allocator still has to account for.
		ScriptMemoryState Memory;
		std::unique_ptr<sol::state> Lua;
		std::uint32_t ErrorCount = 0;
		bool Active = false;

		[[nodiscard]] lua_State* State() const { return Lua != nullptr ? Lua->lua_state() : nullptr; }
	};

	ScriptEngine::ScriptEngine() : m_Impl(std::make_unique<Impl>())
	{
	}

	ScriptEngine::~ScriptEngine()
	{
		EndSession();
	}

	Result<void> ScriptEngine::BeginSession(const ScriptSessionSettings& settings)
	{
		if (m_Impl->Active) return MakeError(ErrorCode::InvalidState, "a script session is already running");

		m_Impl->Settings = settings;
		m_Impl->Memory = ScriptMemoryState{ 0, 0, settings.SoftMemoryLimitBytes, settings.HardMemoryLimitBytes, false, false };
		m_Impl->ErrorCount = 0;
		m_Impl->Lua = std::make_unique<sol::state>(sol::default_at_panic, &ScriptAllocator, &m_Impl->Memory);

		lua_State* const state = m_Impl->State();
		if (state == nullptr) return MakeError(ErrorCode::OutOfMemory, "the Lua state could not be created");

		m_Impl->Lua->open_libraries(sol::lib::base, sol::lib::coroutine, sol::lib::string, sol::lib::table, sol::lib::math, sol::lib::utf8,
			sol::lib::os, sol::lib::package, sol::lib::debug);

		// The sandbox runs after the libraries are open and before anything else
		// touches a global: from here on `_G` raises on a name it does not know.
		ApplyScriptSandbox(state, ScriptSandboxSettings{ LogLevel::Info, true });
		ScriptWatchdogInstall(state, ScriptWatchdogInstructions);
		m_Impl->Active = true;
		return {};
	}

	void ScriptEngine::EndSession()
	{
		m_Impl->Lua.reset();
		m_Impl->Memory = ScriptMemoryState{};
		m_Impl->Active = false;
	}

	bool ScriptEngine::IsSessionActive() const
	{
		return m_Impl->Active;
	}

	ScriptMemoryStats ScriptEngine::GetMemoryStats() const
	{
		return ScriptMemoryStats{ m_Impl->Memory.Used, m_Impl->Memory.Peak, m_Impl->Memory.SoftLimit, m_Impl->Memory.HardLimit };
	}

	std::uint32_t ScriptEngine::GetErrorCount() const
	{
		return m_Impl->ErrorCount;
	}

	Result<Json::Document> ScriptEngine::Evaluate(std::string_view code)
	{
		if (!m_Impl->Active) return MakeError(ErrorCode::InvalidState, "there is no script session");

		lua_State* const state = m_Impl->State();
		const std::vector<int> emptyPath{};

		// A plain expression is what an agent types into lua.eval, so a chunk that
		// does not compile on its own is tried again with `return ` in front of it.
		std::string prefixed;
		const char* source = code.data();
		std::size_t sourceSize = code.size();
		if (luaL_loadbufferx(state, source, sourceSize, "=eval", "t") != LUA_OK)
		{
			prefixed = "return ";
			prefixed.append(code);
			source = prefixed.data();
			sourceSize = prefixed.size();
			if (luaL_loadbufferx(state, source, sourceSize, "=eval", "t") != LUA_OK)
			{
				const ScriptError failed = ParseLuaError("=eval", lua_tostring(state, -1));
				lua_pop(state, 1);
				++m_Impl->ErrorCount;
				return MakeError(ErrorCode::ScriptError, "{}", failed.Message);
			}
		}

		const int functionIndex = lua_gettop(state);
		int status = LUA_ERRRUN;
		{
			const ScriptCallScope scope(std::chrono::milliseconds(m_Impl->Settings.TimeBudgetMs));
			status = lua_pcall(state, 0, LUA_MULTRET, 0);
		}

		if (status != LUA_OK)
		{
			const ScriptError failed = ParseLuaError("=eval", lua_tostring(state, -1));
			lua_pop(state, 1);
			++m_Impl->ErrorCount;
			return MakeError(ErrorCode::ScriptError, "{}", failed.Message);
		}

		// lua_pcall popped the function, so the results sit from functionIndex up
		// and there is one more of them than the stack grew by.
		const int base = functionIndex - 1;
		const int results = lua_gettop(state) - base;
		Json::Document value;
		if (results > 1)
		{
			value = Json::Document::array();
			for (int index = base + 1; index <= lua_gettop(state); ++index)
				value.push_back(ConvertEvaluated(state, index, 0, emptyPath));
		}
		else if (results == 1)
		{
			value = ConvertEvaluated(state, base + 1, 0, emptyPath);
		}
		lua_pop(state, results);
		ScriptCheckSoftLimit(state, m_Impl->Memory);
		return value;
	}
	void ScriptEngine::InitializeGlobal()
	{
		// Idempotent: an application that initialises twice keeps the first
		// registry rather than describing every module into it a second time,
		// which Register would reject.
		if (g_ApiRegistry != nullptr) return;
		g_ApiRegistry = std::make_unique<ScriptApiRegistry>();
		DescribeAllModules(*g_ApiRegistry);
	}

	void ScriptEngine::ShutdownGlobal()
	{
		g_ApiRegistry.reset();
	}

	ScriptApiRegistry& ScriptEngine::GetApiRegistry()
	{
		BS_CORE_ASSERT(g_ApiRegistry != nullptr, "ScriptEngine::InitializeGlobal did not run");
		return *g_ApiRegistry;
	}
} // namespace Basalt::Scripting
