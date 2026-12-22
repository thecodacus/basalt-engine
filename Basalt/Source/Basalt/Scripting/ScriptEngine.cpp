// The session VM of 09-Scripting.md section 9.3: creation, the sandbox, the
// watchdog and `Evaluate`.

#include "ScriptEngine.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Scene.h"
#include "ScriptAssets.h"
#include "ScriptAudio.h"
#include "ScriptCoroutine.h"
#include "ScriptDebug.h"
#include "ScriptEntity.h"
#include "ScriptInput.h"
#include "ScriptLog.h"
#include "ScriptMath.h"
#include "ScriptPhysics.h"
#include "ScriptScene.h"
#include "ScriptStorage.h"
#include "ScriptTest.h"
#include "ScriptTime.h"
#include "ScriptUI.h"
#include "ScriptVM.h"
#include "ScriptValueTypes.h"

#include <lauxlib.h>
#include <lua.h>
#include <sol/sol.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ranges>
#include <string>
#include <unordered_map>
#include <vector>

namespace Basalt::Scripting
{
	namespace
	{
		// How deep a returned table is copied, 09-Scripting.md section 9.7.3.
		constexpr int MaxEvaluateDepth = 16;

		// The tables on the path from the root to the value being copied, identified by
		// `lua_topointer`. A table that contains itself is a cycle, and the copy stops
		// there rather than running until the stack does.
		//
		// A stack slot would not do: `lua_next` puts the value it hands back on top, so
		// the table the root *is* and the copy of it the root holds sit at two different
		// indices, and comparing indices finds no cycle in exactly the case it exists
		// for. A pointer identifies the table, and nothing else about the slot matters.
		bool IsOnCyclePath(const std::vector<const void*>& path, const void* table)
		{
			for (const void* entry : path)
				if (entry == table) return true;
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

		Json::Document ConvertEvaluated(lua_State* state, int index, int depth, const std::vector<const void*>& path);

		Json::Document ConvertEvaluatedTable(lua_State* state, int index, int depth, const std::vector<const void*>& parentPath)
		{
			if (depth >= MaxEvaluateDepth) return FileSystem::FromUtf8("<max depth>");

			// The copy pushes a nil and then the key and the value `lua_next` hands
			// back, and a plain push does not grow the stack: Lua's contract is that a C
			// function asks first. Without this, a chunk that hands back a table nested
			// nine deep walks off the top of the stack -- an assert under
			// LUA_USE_APICHECK and a scribbled stack otherwise. The depth limit bounds
			// the recursion; this bounds it by the stack that is really there.
			if (!lua_checkstack(state, 4)) return FileSystem::FromUtf8("<max depth>");

			const int tableIndex = lua_absindex(state, index);
			const void* const table = lua_topointer(state, tableIndex);
			if (IsOnCyclePath(parentPath, table)) return FileSystem::FromUtf8("<cycle>");
			std::vector<const void*> path{ parentPath };
			path.push_back(table);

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

		Json::Document ConvertEvaluated(lua_State* state, const int index, const int depth, const std::vector<const void*>& path)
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
			// Section 11.4.15's table for the values that are not plain JSON: a
			// value type is the array of its components, an Entity and a component
			// proxy are what they name, and only a function, a thread and a
			// userdata the copy does not know keeps a placeholder.
			std::string valueName;
			std::vector<float> components;
			if (ReadScriptValue(state, index, valueName, components))
			{
				Json::Document array = Json::Document::array();
				for (const float component : components)
					array.push_back(component);
				return array;
			}

			std::string kind;
			std::string proxyName;
			std::string componentType;
			UUID identifier;
			if (DescribeScriptProxy(state, index, kind, identifier, proxyName, componentType))
			{
				Json::Document object = Json::Document::object();
				object["ID"] = identifier.ToString();
				object["Name"] = proxyName;
				// NOTE (X690): the table of section 11.4.15 lists `Entity` and not a
				// component proxy, and a proxy is otherwise `"<userdata>"` -- which is
				// nothing an agent can read out of `return e.Transform`. It names the
				// entity and the reflected type it stands for.
				if (!componentType.empty()) object["Component"] = std::move(componentType);
				return object;
			}

			return FileSystem::FromUtf8(Describe(state, index));
		}

		// Section 9.3.4's callbacks and section 9.2.3's `PausedUpdate`, read from a
		// class table with the C API rather than through sol2's table proxy, whose
		// conversion to an object is ambiguous for some compilers. Read at load and
		// again after every reload, because a reload can add or drop a callback.
		void ReadClassFlags(
			lua_State* state, int tableIndex, std::bitset<std::size_t(ScriptCallback::Count)>& callbacks, bool& pausedUpdate)
		{
			callbacks.reset();
			for (std::size_t index = 0; index < ScriptCallbackNames.size(); ++index)
			{
				lua_getfield(state, tableIndex, std::string(ScriptCallbackNames[index]).c_str());
				callbacks.set(index, lua_isfunction(state, -1) != 0);
				lua_pop(state, 1);
			}
			lua_getfield(state, tableIndex, "PausedUpdate");
			pausedUpdate = lua_type(state, -1) == LUA_TBOOLEAN && lua_toboolean(state, -1) != 0;
			lua_pop(state, 1);
		}

		// Section 9.4 step 2's key rules, applied to a table that keeps its identity:
		// every key `fresh` has is copied over, and every key it does not have is
		// removed. The metatable of `old` is not a key, so it stays -- which is what
		// keeps the class table inheriting `ScriptBase` through a reload.
		//
		// Two passes, because the first has to know which keys are missing before the
		// second starts writing. Both walk string keys: a class table is keyed by the
		// names of its methods and properties, and `lua_tolstring` on anything else
		// would rewrite that key on the way to reading it.
		void PatchTableInPlace(lua_State* state, int oldIndex, int freshIndex)
		{
			std::vector<std::string> missing;
			// A nil key is what tells `lua_next` to start from the beginning. Anything
			// else is looked up as a key of the table, and a value that is not one of the
			// table's own keys makes `lua_next` raise -- outside a protected call, where
			// a raise is a dead process rather than an error.
			lua_pushnil(state);
			while (lua_next(state, oldIndex) != 0)
			{
				// The stack carries the key under the value, and the key is what the next
				// step of the walk continues from.
				if (lua_type(state, -2) == LUA_TSTRING)
				{
					std::size_t length = 0;
					const char* const key = lua_tolstring(state, -2, &length);
					lua_getfield(state, freshIndex, key);
					if (lua_isnil(state, -1)) missing.emplace_back(key, length);
					lua_pop(state, 1);
				}
				lua_pop(state, 1);
			}
			// A `lua_next` that found nothing has already taken the key it held, so the
			// walk leaves the stack where it found it and both tables stay where the
			// caller put them.

			// The keys come off after the walk rather than during it: taking a key out of
			// a table `lua_next` is walking is not something the manual allows.
			for (const std::string& key : missing)
			{
				lua_pushnil(state);
				lua_setfield(state, oldIndex, key.c_str());
			}

			lua_pushnil(state);
			while (lua_next(state, freshIndex) != 0)
			{
				if (lua_type(state, -2) == LUA_TSTRING)
				{
					std::size_t length = 0;
					const char* const key = lua_tolstring(state, -2, &length);
					lua_pushvalue(state, -1); // the new value, for `lua_setfield` to take
					lua_setfield(state, oldIndex, key);
				}
				lua_pop(state, 1);
			}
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

		// 09-Scripting.md section 9.3.1: the class cache and the instances.
		// `Ordered` is what every iteration of section 9.3.4 walks; the two maps
		// are for lookup.
		std::unordered_map<AssetHandle, std::unique_ptr<ScriptClass>> Classes;
		// Section 9.6.14's `ScriptBase`, which `LoadClass` hangs off every class
		// table. Held by value so the registry reference keeps the table alive for
		// the life of the session.
		sol::table ScriptBase;
		std::unordered_map<UUID, std::unique_ptr<ScriptInstance>> Instances;
		std::vector<ScriptInstance*> Ordered;
		// Non-owning: the scene outlives the session's instances, not the other
		// way round, and section 9.3.5 resolves an Entity property against it.
		Scene* ActiveScene = nullptr;
		// Non-owning, like ActiveScene: the editor or the game owns the engine and
		// hands it to the session through RuntimeSessionOptions (08 section 8.1).
		AudioEngine* Audio = nullptr;
		// 09-Scripting.md section 9.6.20's run state, which `BindScriptTest` hands
		// the module when the session was started with `TestMode` and nothing else.
		TestRun Test;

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

		// Every binding counts against the registry of section 9.5.1, and an engine
		// that was built before the application described anything still has one.
		InitializeGlobal();

		m_Impl->Settings = settings;
		// A session that is not a test run binds `Test` with no run, and one that is
		// starts from a clean slate rather than from the run the last test left.
		m_Impl->Test = TestRun{};
		m_Impl->Memory = ScriptMemoryState{ 0, 0, settings.SoftMemoryLimitBytes, settings.HardMemoryLimitBytes, false, false };
		m_Impl->ErrorCount = 0;
		m_Impl->Lua = std::make_unique<sol::state>(sol::default_at_panic, &ScriptAllocator, &m_Impl->Memory);

		lua_State* const state = m_Impl->State();
		if (state == nullptr) return MakeError(ErrorCode::OutOfMemory, "the Lua state could not be created");

		m_Impl->Lua->open_libraries(sol::lib::base, sol::lib::coroutine, sol::lib::string, sol::lib::table, sol::lib::math, sol::lib::utf8,
			sol::lib::os, sol::lib::package, sol::lib::debug);

		// The value types go in before the sandbox, which is the order the scratch
		// state uses too: once `_G` is strict a global can still be read and
		// overwritten by its real entry, but a class table that builds a Vec3 at
		// load time (09-Scripting.md section 9.2.2) needs `Vec3` to exist first.
		BindScriptValueTypes(state, &GetApiRegistry());
		BindScriptMath(state, &GetApiRegistry());
		BindScriptRandom(state, &GetApiRegistry(), settings.Deterministic, settings.Seed);
		BindScriptLog(state, &GetApiRegistry());
		BindScriptTime(state, &GetApiRegistry(), this);
		BindScriptInput(state, &GetApiRegistry());
		// Section 9.6.14: the four waits are globals and `ScriptBase` is the table
		// every class table inherits from, so the table is kept for `LoadClass`.
		m_Impl->ScriptBase = ScriptCoroutines::Bind(state, this, &GetApiRegistry());
		BindScriptEntity(state, this, &GetApiRegistry());
		// Section 9.6.9's `Assets` and the `Asset` value: the manager comes from the
		// scene, which is not here yet, so every call asks the engine.
		BindScriptAssets(state, &GetApiRegistry(), this);
		BindScriptScene(state, &GetApiRegistry(), this);
		// Section 9.6.10's `Physics`: like `Assets` it reads the running scene, which
		// is not here yet either, so every call asks the engine -- and one that is not
		// playing raises the message the section names.
		BindScriptPhysics(state, &GetApiRegistry(), this);
		// Section 9.6.11's `Audio`: like `Physics` it reads the running session, and
		// the engine it plays on is handed to it through SetAudioEngine; one that is
		// not running raises the message the section names.
		BindScriptAudio(state, &GetApiRegistry(), this);
		// Section 9.6.16's `UI`: the immediate-mode screen draws reach the frame's
		// overlay renderer through the Renderer facade, while an `Asset` or a path
		// argument is resolved through the engine's scene, as `Physics` does.
		BindScriptUI(state, &GetApiRegistry(), this);
		// Section 9.6.17's `Debug`: the four draw calls reach the frame's debug
		// renderer through the Renderer facade, so the module holds no engine and is a
		// no-op when none is registered.
		BindScriptDebug(state, &GetApiRegistry());
		// Section 9.3.2 step 9 loads the store as the session starts. A session with
		// no storage path gets no `Storage` at all (ScriptStorage.h).
		BindScriptStorage(state, &GetApiRegistry(), settings.StoragePath);
		// Section 9.6.20: `Test` is a global of every session, test run or not, so
		// that a session that is not one raises the message the section names rather
		// than "attempt to index a nil value".
		BindScriptTest(state, &GetApiRegistry(), settings.TestMode ? &m_Impl->Test : nullptr);

		// The sandbox runs after the libraries are open and before anything else
		// touches a global: from here on `_G` raises on a name it does not know.
		ApplyScriptSandbox(state, ScriptSandboxSettings{ LogLevel::Info, true, settings.Vfs });
		ScriptWatchdogInstall(state, ScriptWatchdogInstructions);
		m_Impl->Active = true;
		return {};
	}

	void ScriptEngine::EndSession()
	{
		// Section 9.6.15: the end of a session saves the store, and it does so while
		// the VM is still alive, so a script that saved from a shutdown callback and
		// one that did not both end up on disk.
		SaveScriptStorage(m_Impl->State());
		m_Impl->Ordered.clear();
		m_Impl->Instances.clear();
		m_Impl->Classes.clear();
		m_Impl->ActiveScene = nullptr;
		m_Impl->Audio = nullptr;
		// A reference into the VM cannot outlive the VM: the table goes first.
		m_Impl->ScriptBase = sol::table{};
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

	Result<Json::Document> ScriptEngine::Evaluate(std::string_view code, ScriptEvalFailure* failure)
	{
		if (!m_Impl->Active) return MakeError(ErrorCode::InvalidState, "there is no script session");

		lua_State* const state = m_Impl->State();
		const std::vector<const void*> emptyPath{};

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
				if (failure != nullptr)
				{
					// A chunk that does not compile has no call stack, so only the
					// message and the line Lua blamed are there.
					failure->Line = failed.Line;
					failure->Message = failed.Message;
				}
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
			// The traceback is read while the error message is still on the stack:
			// `luaL_traceback` pushes the rendering next to it.
			if (failure != nullptr)
			{
				failure->Line = failed.Line;
				failure->Message = failed.Message;
				luaL_traceback(state, state, nullptr, 0);
				const char* const rendered = lua_tostring(state, -1);
				if (rendered != nullptr) failure->Traceback = rendered;
				lua_pop(state, 1);
			}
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
	// Whether a global can be called. The value types are registered as a table
	// with a `__call` metamethod rather than as a function, so that the global also
	// holds the type's constants (`Quat.Identity`, 09-Scripting.md section 9.5.2)
	// -- which makes `lua_isfunction` false for all of them.
	bool IsCallableGlobal(lua_State* state, std::string_view name)
	{
		lua_getglobal(state, std::string(name).c_str());
		const int type = lua_type(state, -1);
		bool callable = type == LUA_TFUNCTION;
		if (type == LUA_TTABLE && lua_getmetatable(state, -1) != 0)
		{
			lua_getfield(state, -1, "__call");
			callable = !lua_isnil(state, -1);
			lua_pop(state, 1);
		}
		lua_pop(state, 1);
		return callable;
	}

	// One property's value in Lua, which is the JSON -> Lua half of
	// 09-Scripting.md section 9.2.3.
	//
	// A vector, a colour and a quaternion go through the script API's own
	// constructors, so `self.Axis` is the same kind of userdata a class table
	// builds at load time and not a second representation of it. The constructors
	// are engine functions that only copy components, so the call cannot run for
	// long and needs no watchdog deadline of its own.
	//
	// A reference property is left unset: turning a handle into an asset and a UUID
	// into an entity is section 9.5.3's business, and it lands with the proxies.
	// Returns false when the value could not be written, which the caller reports
	// and moves past.
	std::string AssignPropertyValue(
		lua_State* state, int selfIndex, ScriptPropertyType type, const std::string& name, const Json::Document& value)
	{
		// Section 9.2.3: a vector, a colour and a quaternion arrive as the array of
		// their components and are built by the global of their type.
		const std::string_view constructor = [&type]
		{
			switch (type)
			{
				case ScriptPropertyType::Vec2:
					return std::string_view("Vec2");
				case ScriptPropertyType::Vec3:
					return std::string_view("Vec3");
				case ScriptPropertyType::Vec4:
					return std::string_view("Vec4");
				case ScriptPropertyType::Color:
					return std::string_view("Color");
				case ScriptPropertyType::Quat:
					return std::string_view("Quat");
				default:
					return std::string_view();
			}
		}();

		if (!constructor.empty() && value.is_array())
		{
			if (!IsCallableGlobal(state, constructor))
			{
				return std::string("'") + std::string(constructor) + "' is not available";
			}
			lua_getglobal(state, std::string(constructor).c_str());
			for (const Json::Document& component : value)
			{
				if (!component.is_number())
				{
					// The schema rejected this value already; a class table that
					// changed a Default under us is the only way to get here.
					lua_pop(state, 1);
					return "a component is not a number";
				}
				lua_pushnumber(state, component.get<double>());
			}
			if (lua_pcall(state, static_cast<int>(value.size()), 1, 0) != LUA_OK)
			{
				const std::string reason = lua_tostring(state, -1) != nullptr ? lua_tostring(state, -1) : "the constructor failed";
				lua_pop(state, 1);
				return reason;
			}
			lua_setfield(state, selfIndex, name.c_str());
			return {};
		}

		if (value.is_boolean())
		{
			lua_pushboolean(state, value.get<bool>() ? 1 : 0);
		}
		else if (value.is_number_integer())
		{
			// An Int stays an integer, so a script that divides it gets an integer
			// division the way section 9.2.3's table asks for.
			lua_pushinteger(state, value.get<std::int64_t>());
		}
		else if (value.is_number())
		{
			lua_pushnumber(state, value.get<double>());
		}
		else if (value.is_string())
		{
			const std::string text = value.get<std::string>();
			lua_pushstring(state, text.c_str());
		}
		else
		{
			// A reference property, whose handle becomes an Entity or an asset with
			// the proxies of section 9.5.3.
			return {};
		}
		lua_setfield(state, selfIndex, name.c_str());
		return {};
	}

	ScriptClass* ScriptEngine::LoadClass(AssetHandle handle)
	{
		if (!m_Impl->Active) return nullptr;
		const auto cached = m_Impl->Classes.find(handle);
		if (cached != m_Impl->Classes.end()) return cached->second.get();

		// Section 9.3.5 step 2 reads the asset through the scene's runtime context:
		// the scene borrows the asset manager, and so does the session.
		AssetManagerBase* assets = m_Impl->ActiveScene != nullptr ? m_Impl->ActiveScene->GetRuntimeContext().Assets : nullptr;
		if (assets == nullptr)
		{
			BS_CORE_ERROR("a script class was requested with no scene to read its asset from");
			return nullptr;
		}
		const Ref<ScriptAsset> script = assets->GetAsset<ScriptAsset>(handle);
		// A missing or errored asset means no instance. The message names the
		// entity, which only the caller knows.
		if (script == nullptr || !script->GetErrors().empty()) return nullptr;

		lua_State* const state = m_Impl->State();
		const std::string& chunkName = script->GetChunkName();
		const std::string& source = script->GetSource();
		if (luaL_loadbufferx(state, source.data(), source.size(), chunkName.c_str(), "t") != LUA_OK)
		{
			const ScriptError failed = ParseLuaError(chunkName, lua_tostring(state, -1));
			lua_pop(state, 1);
			++m_Impl->ErrorCount;
			BS_CORE_ERROR("{}", failed.Message);
			return nullptr;
		}

		// Section 9.2.1: top-level code runs once per VM, when the class is first
		// loaded, and this is the only place that happens for a session.
		const int status = lua_pcall(state, 0, 1, 0);
		if (status != LUA_OK)
		{
			const ScriptError failed = ParseLuaError(chunkName, lua_tostring(state, -1));
			lua_pop(state, 1);
			++m_Impl->ErrorCount;
			BS_CORE_ERROR("{}", failed.Message);
			return nullptr;
		}
		if (!lua_istable(state, -1))
		{
			// The wording of section 9.2.1.
			BS_CORE_ERROR("{}: script must return its class table", chunkName);
			++m_Impl->ErrorCount;
			lua_pop(state, 1);
			return nullptr;
		}

		// Section 9.3.4: a callback the class defines is a function value under its
		// name. A class that defines none still gets an instance and runs nothing.
		// Section 9.2.3: PausedUpdate is read from the class table at load time and
		// is not part of the asset.
		const int tableIndex = lua_absindex(state, lua_gettop(state));
		std::bitset<std::size_t(ScriptCallback::Count)> callbacks;
		bool pausedUpdate = false;
		ReadClassFlags(state, tableIndex, callbacks, pausedUpdate);

		// Section 9.6.14: the class table inherits `ScriptBase`, which is where
		// `self:StartCoroutine` and its siblings come from. It is the class table that
		// carries it and not the instance's, because section 9.4 patches the class
		// table in place and an instance table is rebuilt for every entity.
		ScriptCoroutines::MakeClassTable(state, tableIndex);

		// The class table is what the chunk returned; it is referenced off the
		// stack before the stack is cleaned up.
		sol::table table = sol::object{ state, tableIndex }.as<sol::table>();
		lua_pop(state, 1);

		auto scriptClass = std::make_unique<ScriptClass>(std::move(table), handle);
		scriptClass->Properties = ScriptPropertySchema{ script->GetProperties() };
		scriptClass->Callbacks = callbacks;
		scriptClass->PausedUpdate = pausedUpdate;

		ScriptClass* const loaded = scriptClass.get();
		m_Impl->Classes.emplace(handle, std::move(scriptClass));
		return loaded;
	}

	Result<void> ScriptEngine::ReloadClass(const AssetHandle handle, const std::string_view source, const std::string_view chunkName,
		const std::vector<ScriptPropertyDesc>& properties)
	{
		if (!m_Impl->Active) return MakeError(ErrorCode::InvalidState, "there is no script session");

		const auto cached = m_Impl->Classes.find(handle);
		if (cached == m_Impl->Classes.end())
		{
			// Step 3 patches a class the session has loaded. One it has not loaded has
			// nothing to patch, and loading it here would run its top-level code from a
			// call that was never about creating an instance.
			return MakeError(ErrorCode::NotFound, "the session has not loaded a class for that script");
		}
		ScriptClass& target = *cached->second;

		lua_State* const state = m_Impl->State();
		if (state == nullptr) return MakeError(ErrorCode::InvalidState, "there is no script session");
		const std::string name(chunkName);
		// Read by the stack-balance assert below, which Dist compiles out.
		[[maybe_unused]] const int base = lua_gettop(state);

		// Step 3.1: the new chunk runs in a call scope of its own, so a script that
		// loops at load time runs out of budget like any other call.
		const ScriptCallScope callScope(std::chrono::milliseconds{ m_Impl->Settings.TimeBudgetMs });
		if (luaL_loadbufferx(state, source.data(), source.size(), name.c_str(), "t") != LUA_OK)
		{
			const ScriptError failed = ParseLuaError(name, lua_tostring(state, -1));
			lua_pop(state, 1);
			++m_Impl->ErrorCount;
			BS_CORE_ERROR_TAG("Script", "{}", failed.Message);
			return MakeError(ErrorCode::ParseError, "{}", failed.Message);
		}

		const int status = lua_pcall(state, 0, 1, 0);
		if (status != LUA_OK)
		{
			const ScriptError failed = ParseLuaError(name, lua_tostring(state, -1));
			lua_pop(state, 1);
			++m_Impl->ErrorCount;
			BS_CORE_ERROR_TAG("Script", "{}", failed.Message);
			return MakeError(ErrorCode::ValidationFailed, "{}", failed.Message);
		}
		if (!lua_istable(state, -1))
		{
			const std::string message = name + ": script must return its class table";
			lua_pop(state, 1);
			++m_Impl->ErrorCount;
			BS_CORE_ERROR_TAG("Script", "{}", message);
			return MakeError(ErrorCode::TypeMismatch, "{}", message);
		}
		const int freshIndex = lua_absindex(state, lua_gettop(state));

		// Step 3.2: the class table is patched in place, so every instance's `__index`
		// keeps pointing at the table its fields were written to. Step 3.3 reads the
		// flags off the patched table, before it comes off the stack.
		sol::stack::push(state, target.Table);
		const int oldIndex = lua_absindex(state, lua_gettop(state));
		PatchTableInPlace(state, oldIndex, freshIndex);
		ReadClassFlags(state, oldIndex, target.Callbacks, target.PausedUpdate);
		lua_pop(state, 2);

		// The new schema, which is what the instances' missing properties come from.
		target.Properties = ScriptPropertySchema{ properties };

		// Step 3.4: every instance of this script, in creation order.
		for (ScriptInstance* const instance : m_Impl->Ordered)
		{
			if (instance->m_Script != handle || instance->m_Destroyed) continue;
			AssignReloadedProperties(*instance);

			// Section 9.3.1: a reload un-faults the instances of its script. Their
			// coroutines do not come back -- section 9.6.14 discarded them when the
			// instance faulted -- and the section says so rather than pretending.
			instance->m_Faulted = false;

			if (target.Callbacks.test(static_cast<std::size_t>(ScriptCallback::OnReload)))
			{
				Call(*instance, ScriptCallback::OnReload, CallbackPolicy::Normal, {});
			}
		}
		// Read before the assert rather than inside it, for the reason `Call` gives.
		[[maybe_unused]] const int after = lua_gettop(state);
		BS_CORE_ASSERT(after == base, "reloading a class left the stack behind");
		return {};
	}

	void ScriptEngine::AssignReloadedProperties(ScriptInstance& instance)
	{
		lua_State* const state = m_Impl->State();
		if (state == nullptr || instance.m_Class == nullptr) return;
		const ScriptPropertySchema& schema = instance.m_Class->Properties;
		if (schema.GetProperties().empty()) return;

		// The overrides are the component's, which is where the inspector writes them;
		// an entity whose component is gone gets the defaults alone.
		std::map<std::string, Json::Document> overrides;
		std::string entityName;
		if (const Scene* const scene = m_Impl->ActiveScene)
		{
			const Entity entity = scene->FindEntityByUUID(instance.m_EntityID);
			entityName = entity.GetName();
			if (const ScriptComponent* const component = entity.TryGetComponent<ScriptComponent>(); component != nullptr)
			{
				overrides = component->Properties;
			}
		}

		const std::map<std::string, Json::Document> resolved = ResolveScriptProperties(
			schema, overrides, [&entityName](const std::string& message) { BS_CORE_WARN("'{}': {}", entityName, message); });

		sol::stack::push(state, instance.m_Self);
		const int selfIndex = lua_absindex(state, lua_gettop(state));
		for (const auto& [name, value] : resolved)
		{
			// Section 9.4: a property the instance already has keeps what the instance
			// wrote. That is the point of patching in place.
			lua_pushstring(state, name.c_str());
			lua_rawget(state, selfIndex);
			const bool absent = lua_isnil(state, -1);
			lua_pop(state, 1);
			if (!absent) continue;

			const ScriptPropertyDesc* const property = schema.Find(name);
			if (property == nullptr) continue;
			const std::string failure = AssignPropertyValue(state, selfIndex, property->Type, name, value);
			if (!failure.empty()) BS_CORE_WARN("'{}': {}", entityName, failure);
		}
		lua_pop(state, 1);
	}

	Result<void> ScriptEngine::ReloadModule(const std::string_view name)
	{
		if (!m_Impl->Active) return MakeError(ErrorCode::InvalidState, "there is no script session");
		lua_State* const state = m_Impl->State();
		if (state == nullptr) return MakeError(ErrorCode::InvalidState, "there is no script session");
		const std::string key(name);
		// Read by the stack-balance assert below, which Dist compiles out.
		[[maybe_unused]] const int base = lua_gettop(state);

		// `package.loaded[name]`, which is where the module's table lives.
		lua_getglobal(state, "package");
		if (!lua_istable(state, -1))
		{
			lua_pop(state, 1);
			return MakeError(ErrorCode::InvalidState, "the session has no module table to reload from");
		}
		lua_getfield(state, -1, "loaded");
		if (!lua_istable(state, -1))
		{
			lua_pop(state, 2);
			return MakeError(ErrorCode::InvalidState, "the session has no module table to reload from");
		}
		const int loadedIndex = lua_absindex(state, lua_gettop(state));
		lua_pushstring(state, key.c_str());
		lua_gettable(state, loadedIndex);

		if (!lua_istable(state, -1))
		{
			// Section 9.4's second case: a module that is not a table has no identity
			// to keep, so it goes and the next `require` reads the file again.
			lua_pop(state, 1);
			lua_pushnil(state);
			lua_setfield(state, loadedIndex, key.c_str());
			lua_pop(state, 2);
			return {};
		}

		// The old table, held by reference while the file is read again. A script that
		// captured it as a local keeps seeing it, because the table is patched rather
		// than replaced.
		sol::table previous = sol::object{ state, -1 }.as<sol::table>();
		lua_pop(state, 1);
		lua_pushnil(state);
		lua_setfield(state, loadedIndex, key.c_str());

		lua_getglobal(state, "require");
		if (!lua_isfunction(state, -1))
		{
			lua_pop(state, 1);
			sol::stack::push(state, previous);
			lua_setfield(state, loadedIndex, key.c_str());
			lua_pop(state, 2);
			return MakeError(ErrorCode::InvalidState, "the session has no require to reload the module with");
		}
		lua_pushstring(state, key.c_str());
		const int status = lua_pcall(state, 1, 1, 0);

		std::string failure;
		if (status != LUA_OK)
		{
			failure = lua_isstring(state, -1) ? std::string{ lua_tostring(state, -1) } : "the module failed to load";
		}
		else if (!lua_istable(state, -1))
		{
			failure = key + ": a module must return a table";
		}

		if (!failure.empty())
		{
			// The file will not run, so the module goes back as it was rather than
			// disappearing under the scripts that hold it.
			lua_pop(state, 1);
			sol::stack::push(state, previous);
			lua_setfield(state, loadedIndex, key.c_str());
			lua_pop(state, 2);
			return MakeError(ErrorCode::ValidationFailed, "{}", failure);
		}

		const int freshIndex = lua_absindex(state, lua_gettop(state));
		sol::stack::push(state, previous);
		const int oldIndex = lua_absindex(state, lua_gettop(state));
		PatchTableInPlace(state, oldIndex, freshIndex);

		// The patched table is the module, so it goes back into the cache. What comes
		// off afterwards is the fresh table, then `loaded`, then `package`.
		lua_setfield(state, loadedIndex, key.c_str());
		lua_pop(state, 3);
		[[maybe_unused]] const int after = lua_gettop(state);
		BS_CORE_ASSERT(after == base, "reloading a module left the stack behind");
		return {};
	}

	ScriptInstance* ScriptEngine::CreateInstance(Entity entity, const ScriptClass& scriptClass)
	{
		const ScriptComponent* const component = entity.TryGetComponent<ScriptComponent>();
		if (component == nullptr) return nullptr;

		// 09-Scripting.md section 9.3.5 step 2: self = setmetatable({}, { __index =
		// classTable }). The metatable is built with the C API rather than through
		// the `setmetatable` global: a script can clear that global, and an instance
		// must not depend on what the script left behind.
		lua_State* const state = m_Impl->State();
		lua_newtable(state); // self
		const int selfIndex = lua_absindex(state, lua_gettop(state));
		lua_newtable(state);                        // the metatable
		sol::stack::push(state, scriptClass.Table); // the class table
		lua_setfield(state, -2, "__index");         // the metatable, pointing at the class
		lua_setmetatable(state, selfIndex);         // self, with that metatable
		const sol::table self = sol::object{ state, selfIndex }.as<sol::table>();

		// 09-Scripting.md section 9.5.3: `self.Entity` is the proxy of the entity
		// the instance belongs to, set once here so every method of the class can
		// reach the entity without a parameter. It is a raw set: an instance table
		// inherits the class through __index, and assigning through that would run
		// the class's __newindex if it had one.
		lua_pushvalue(state, selfIndex);
		lua_pushliteral(state, "Entity");
		PushEntity(state, entity.GetScene(), entity.GetHandle(), entity.GetUUID(), entity.GetName());
		lua_rawset(state, -3);

		// Section 9.2.3: the override if it is valid, else the default. An override
		// of the wrong type is worked around rather than refused, because the scene
		// file is already on disk; the message names the entity, which is the
		// caller's to know.
		const std::string entityName = entity.GetName();
		const std::map<std::string, Json::Document> resolved = ResolveScriptProperties(scriptClass.Properties, component->Properties,
			[&entityName](const std::string& message) { BS_CORE_WARN("'{}': {}", entityName, message); });

		for (const auto& [name, value] : resolved)
		{
			const ScriptPropertyDesc* const property = scriptClass.Properties.Find(name);
			const std::string failure = property != nullptr ? AssignPropertyValue(state, selfIndex, property->Type, name, value)
															: std::string("the schema has no such property");
			if (!failure.empty())
			{
				// Reached only by a value the schema let through and Lua refused.
				BS_CORE_WARN("'{}': script property '{}' was not assigned: {}", entityName, name, failure);
			}
		}
		lua_pop(state, 1);

		auto instance = std::make_unique<ScriptInstance>();
		instance->m_EntityID = entity.GetUUID();
		instance->m_Script = scriptClass.Script;
		instance->m_Self = self;
		instance->m_Class = &scriptClass;
		// Section 5.8.2: the creation index is the only order for observable
		// iteration, and section 9.3.6's teardown walks it in reverse.
		if (const IDComponent* const id = entity.TryGetComponent<IDComponent>()) instance->m_CreationIndex = id->CreationIndex;

		ScriptInstance* const created = instance.get();
		m_Impl->Instances.emplace(instance->m_EntityID, std::move(instance));
		m_Impl->Ordered.push_back(created);
		return created;
	}

	bool ScriptEngine::Call(
		ScriptInstance& instance, const ScriptCallback callback, const CallbackPolicy policy, const std::optional<float> argument)
	{
		if (!CanCall(instance, callback, policy)) return false;

		// The function goes on the stack next to its arguments, which is what
		// `lua_pcall` counts (section 9.3.4's "the callback is looked up on the
		// class table"). The instance's __index is the class table, so the lookup
		// through `self` finds a method the class inherits as well as one it
		// declares itself.
		lua_State* const state = m_Impl->State();
		const int base = lua_gettop(state);
		sol::stack::push(state, instance.m_Self);
		// Section 9.6.1's table gives exactly one callback an argument:
		// `OnFixedUpdate(dt)`, the fixed step rather than the frame. It goes on
		// before the lookup so that the function lands below it.
		if (argument.has_value()) lua_pushnumber(state, static_cast<double>(*argument));
		// An absolute index: the instance sits at base + 1 whether or not the
		// argument went on after it.
		return CallPrepared(state, base, &instance, ScriptCallbackNames[static_cast<std::size_t>(callback)].data());
	}

	bool ScriptEngine::CanCall(const ScriptInstance& instance, const ScriptCallback callback, const CallbackPolicy policy) const
	{
		if (!m_Impl->Active || instance.m_Destroyed) return false;

		// Section 9.3.4: a faulted instance is called no more, except that OnDisable
		// and OnDestroy are still attempted on it while it is destroyed.
		const bool teardown = callback == ScriptCallback::OnDisable || callback == ScriptCallback::OnDestroy;
		if (instance.m_Faulted && !(policy == CallbackPolicy::Destruction && teardown)) return false;
		// The three per-frame callbacks belong to an enabled instance. OnCreate runs
		// before the enabled flag is known and OnDisable and OnDestroy after it is
		// cleared, so neither of those is gated on it. The four contact callbacks are
		// per-frame callbacks too: they arrive between updates.
		if (!instance.m_Enabled &&
			(callback == ScriptCallback::OnUpdate || callback == ScriptCallback::OnFixedUpdate ||
				callback == ScriptCallback::OnLateUpdate || callback == ScriptCallback::OnCollisionEnter ||
				callback == ScriptCallback::OnCollisionExit || callback == ScriptCallback::OnTriggerEnter ||
				callback == ScriptCallback::OnTriggerExit))
		{
			return false;
		}

		const ScriptClass* const scriptClass = instance.m_Class;
		return scriptClass != nullptr && scriptClass->Callbacks.test(static_cast<std::size_t>(callback));
	}

	bool ScriptEngine::CallPrepared(lua_State* state, const int base, ScriptInstance* instance, const std::string_view callbackName)
	{
		lua_getfield(state, base + 1, callbackName.data());
		if (!lua_isfunction(state, -1))
		{
			// The class says it declares the callback and the table says otherwise,
			// which a reload can leave behind. Nothing is called and nothing is
			// reported: there is no script error to report.
			lua_settop(state, base);
			return false;
		}
		// The callback has to sit below its arguments: `lua_pcall` calls the value at
		// -(nargs + 1). The instance went on first because that is what the lookup
		// goes through, so it moves up one.
		lua_insert(state, base + 1);
		const int argc = lua_gettop(state) - base - 1;

		// Section 9.3.7: every C++ -> Lua call is protected, and an error carries a
		// traceback. The budget of the call in flight belongs to the
		// ScriptCallScope that set it (section 9.3.3).
		const ScriptCallScope callScope(std::chrono::milliseconds{ m_Impl->Settings.TimeBudgetMs });
		if (lua_pcall(state, argc, 0, 0) != LUA_OK)
		{
			const std::string_view message = lua_tostring(state, -1) != nullptr ? lua_tostring(state, -1) : "an error with no message";
			std::string text(message);
			luaL_traceback(state, state, nullptr, 0);
			if (lua_isstring(state, -1))
			{
				text += '\n';
				text += lua_tostring(state, -1);
			}
			// A protected call has already popped the function and the arguments, so
			// the error message is the only thing this frame added.
			lua_settop(state, base);
			ReportScriptError(instance, text);
			return true;
		}
		// Read before the assert rather than inside it: a condition with a side
		// effect is checked in a debug build and thrown away in a release one, and
		// the stack is exactly the thing worth checking in both.
		[[maybe_unused]] const int after = lua_gettop(state);
		BS_CORE_ASSERT(after == base, "a script call left the stack behind");
		return true;
	}

	void ScriptEngine::ReportScriptError(ScriptInstance* instance, std::string_view message)
	{
		++m_Impl->ErrorCount;

		// Step 2: one Error tagged Script. The message already begins with the
		// "<file>:<line>: <message>" Lua gives and ends with the traceback, which is
		// what the section asks the log to carry; the structured File and Line fields
		// belong to step 3's event and arrive with the RPC surface.
		BS_CORE_ERROR_TAG("Script", "{}", message);

		if (instance != nullptr)
		{
			// Step 4: the instance is faulted and the game keeps running. Section
			// 9.6.14 discards its coroutines with it: a coroutine is part of the
			// instance that started it, and one that outlived the error would keep
			// running against an instance nothing calls any more.
			instance->m_Faulted = true;
			ScriptCoroutines::Discard(*instance);
		}
		// NOTE (M11.9): step 3's `ScriptError` event needs the RPC surface.
	}

	void ScriptEngine::OnSceneStart(Scene& scene)
	{
		m_Impl->ActiveScene = &scene;
		// Section 9.3.5: the instances are created first and only then called, so
		// that `OnCreate` of any instance can reach every other one.
		std::vector<ScriptInstance*> created;
		CreateInstancesInto(scene.GetEntitiesInCreationOrder(), created);
		for (ScriptInstance* instance : created)
		{
			// Section 9.3.5 step 3 then step 4, after every instance exists.
			RunCreationCallbacks(*instance);
		}
	}

	void ScriptEngine::OnSceneStop()
	{
		// Section 9.3.6: reverse creation order, so a child leaves before its
		// parent and a script that queries another's state during teardown still
		// finds it.
		for (ScriptInstance* const instance : std::views::reverse(m_Impl->Ordered))
		{
			RunTeardown(*instance);
		}
		m_Impl->Ordered.clear();
		m_Impl->Instances.clear();
		m_Impl->Classes.clear();
		m_Impl->ActiveScene = nullptr;
	}

	void ScriptEngine::RunCreationCallbacks(ScriptInstance& instance)
	{
		// Section 9.3.5 step 3, then step 4. The enabled flag follows the entity
		// before `OnEnable` runs, so a script that reads itself in its own callback
		// sees the state it is being told about.
		instance.m_Created = true;
		Call(instance, ScriptCallback::OnCreate, CallbackPolicy::Normal, std::nullopt);

		const bool active = m_Impl->ActiveScene != nullptr ? m_Impl->ActiveScene->FindEntityByUUID(instance.m_EntityID).IsActive() : false;
		instance.m_Enabled = active;
		if (active)
		{
			Call(instance, ScriptCallback::OnEnable, CallbackPolicy::Normal, std::nullopt);
		}
	}

	void ScriptEngine::RunTeardown(ScriptInstance& instance)
	{
		// Section 9.3.6 step 1: the coroutines go first. A coroutine the script
		// started is not allowed to touch an instance that is being destroyed, so
		// its thread ends before `OnDisable` runs rather than after it.
		ScriptCoroutines::Discard(instance);

		// Section 9.3.6: OnDisable if enabled, then OnDestroy. Both are attempted
		// even on a faulted instance, and an error in either is logged and carried
		// past rather than stopping the destruction.
		const bool wasEnabled = instance.m_Enabled;
		instance.m_Enabled = false;
		if (wasEnabled)
		{
			Call(instance, ScriptCallback::OnDisable, CallbackPolicy::Destruction, std::nullopt);
		}
		Call(instance, ScriptCallback::OnDestroy, CallbackPolicy::Destruction, std::nullopt);
		instance.m_Destroyed = true;
	}

	void ScriptEngine::CreateInstances(std::span<const Entity> entities)
	{
		if (!m_Impl->Active) return;
		// Section 9.3.5's runtime creation: steps 2 to 4 for this list only, before
		// the creating call returns.
		std::vector<ScriptInstance*> created;
		CreateInstancesInto(entities, created);
		for (ScriptInstance* instance : created)
		{
			RunCreationCallbacks(*instance);
		}
	}

	void ScriptEngine::CreateInstancesInto(std::span<const Entity> entities, std::vector<ScriptInstance*>& created)
	{
		if (!m_Impl->Active) return;
		for (const Entity& entity : entities)
		{
			const ScriptComponent* const component = entity.TryGetComponent<ScriptComponent>();
			if (component == nullptr) continue;

			ScriptClass* const scriptClass = LoadClass(component->Script);
			if (scriptClass == nullptr)
			{
				// Section 9.3.5 step 2: one error per entity, and the entity keeps
				// running without a behaviour.
				BS_CORE_ERROR("'{}': script '{}' failed to load; entity has no behaviour", entity.GetName(), component->Script.ToString());
				continue;
			}
			if (ScriptInstance* const instance = CreateInstance(entity, *scriptClass)) created.push_back(instance);
		}
	}

	void ScriptEngine::DestroyInstance(const Entity& entity)
	{
		const auto found = m_Impl->Instances.find(entity.GetUUID());
		if (found == m_Impl->Instances.end()) return;
		ScriptInstance* const instance = found->second.get();
		RunTeardown(*instance);
		m_Impl->Ordered.erase(std::remove(m_Impl->Ordered.begin(), m_Impl->Ordered.end(), instance), m_Impl->Ordered.end());
		m_Impl->Instances.erase(found);
	}

	void ScriptEngine::OnEntityActiveChanged(const Entity& entity, const bool active)
	{
		ScriptInstance* const instance = GetInstance(entity);
		if (instance == nullptr || instance->m_Destroyed || instance->m_Faulted) return;
		if (instance->m_Enabled == active) return;

		instance->m_Enabled = active;
		Call(*instance, active ? ScriptCallback::OnEnable : ScriptCallback::OnDisable, CallbackPolicy::Normal, std::nullopt);
	}

	void ScriptEngine::FixedUpdate(const float fixedDeltaTime)
	{
		RunUpdates(ScriptCallback::OnFixedUpdate, fixedDeltaTime);
		// Section 9.6.14: a `WaitForFixedUpdate` resumes right after the fixed step's
		// `OnFixedUpdate` calls, and not after the frames.
		ScriptCoroutines::ResumeFixedUpdate(*this, std::chrono::milliseconds{ m_Impl->Settings.TimeBudgetMs });
	}

	void ScriptEngine::Update(const float deltaTime)
	{
		// Section 5.8.1 step 2: a paused scene runs `OnUpdate` only for the classes
		// that set `PausedUpdate`, and never `OnLateUpdate`.
		if (IsScenePaused())
		{
			for (ScriptInstance* instance : m_Impl->Ordered)
			{
				if (instance == nullptr || instance->m_Class == nullptr || !instance->m_Class->PausedUpdate) continue;
				Call(*instance, ScriptCallback::OnUpdate, CallbackPolicy::Normal, deltaTime);
			}
		}
		else
		{
			RunUpdates(ScriptCallback::OnUpdate, deltaTime);
		}
		// Section 9.6.14: the resume point of the `Seconds`, `Frames` and `Until`
		// waits, after every `OnUpdate` of the frame -- and a paused scene reaches it
		// too, where only the classes that set `PausedUpdate` run at all.
		ScriptCoroutines::ResumeFrame(*this, std::chrono::milliseconds{ m_Impl->Settings.TimeBudgetMs });
	}

	namespace
	{
		// Section 9.3.4's four contact callbacks.
		ScriptCallback ContactCallbackOf(const PhysicsContactEvent::EventType type)
		{
			switch (type)
			{
				case PhysicsContactEvent::EventType::CollisionEnter:
					return ScriptCallback::OnCollisionEnter;
				case PhysicsContactEvent::EventType::CollisionExit:
					return ScriptCallback::OnCollisionExit;
				case PhysicsContactEvent::EventType::TriggerEnter:
					return ScriptCallback::OnTriggerEnter;
				case PhysicsContactEvent::EventType::TriggerExit:
					return ScriptCallback::OnTriggerExit;
			}
			return ScriptCallback::OnCollisionEnter;
		}

		bool IsContactEnter(const PhysicsContactEvent::EventType type)
		{
			return type == PhysicsContactEvent::EventType::CollisionEnter || type == PhysicsContactEvent::EventType::TriggerEnter;
		}

		// Section 9.3.4's `contact` table: the point of the contact, the normal that
		// points from the other body towards `self`, and the impulse estimate. An
		// Exit gets no table at all -- there is no contact left to describe.
		void PushContactTable(lua_State* state, const PhysicsContactEvent& event)
		{
			const auto pushVector = [state](std::string_view name, const glm::vec3& value)
			{
				lua_newtable(state);
				lua_pushnumber(state, static_cast<double>(value.x));
				lua_setfield(state, -2, "x");
				lua_pushnumber(state, static_cast<double>(value.y));
				lua_setfield(state, -2, "y");
				lua_pushnumber(state, static_cast<double>(value.z));
				lua_setfield(state, -2, "z");
				lua_setfield(state, -2, name.data());
			};
			lua_newtable(state);
			pushVector("Point", event.Point);
			pushVector("Normal", event.Normal);
			lua_pushnumber(state, static_cast<double>(event.Impulse));
			lua_setfield(state, -2, "Impulse");
		}
	} // namespace

	bool ScriptEngine::CallContact(ScriptInstance& instance, const ScriptCallback callback, const PhysicsContactEvent& event)
	{
		if (!CanCall(instance, callback, CallbackPolicy::Normal)) return false;

		// The other entity goes on the stack as an `Entity`, resolved by UUID because
		// that is section 9.5.3's rule for a script-visible reference. It may be one
		// the scene is about to destroy -- section 9.3.4 has the script ask
		// `other:IsValid()` -- and such an entity still has a handle to pass on. Its
		// name is already gone, so the script gets an empty one rather than a
		// destroyed entity raising from `GetName`.
		const Entity other = m_Impl->ActiveScene == nullptr ? Entity{} : m_Impl->ActiveScene->FindEntityByUUID(event.EntityB);
		const std::string otherName = other.IsValid() ? other.GetName() : std::string{};

		lua_State* const state = m_Impl->State();
		const int base = lua_gettop(state);
		sol::stack::push(state, instance.m_Self);
		PushEntity(state, m_Impl->ActiveScene, other.GetHandle(), event.EntityB, otherName);
		if (IsContactEnter(event.Type)) PushContactTable(state, event);
		return CallPrepared(state, base, &instance, ScriptCallbackNames[static_cast<std::size_t>(callback)].data());
	}

	void ScriptEngine::DispatchContactEvents(std::span<const PhysicsContactEvent> events)
	{
		if (events.empty()) return;

		// Section 9.3.4's callback runs on the entity the event is addressed to, which
		// is `EntityA`. An entity destroyed while the physics step ran is invalid here,
		// and its events are dropped rather than delivered to an instance that is on
		// its way out.
		for (const PhysicsContactEvent& event : events)
		{
			if (m_Impl->ActiveScene == nullptr) return;
			const Entity receiver = m_Impl->ActiveScene->FindEntityByUUID(event.EntityA);
			if (!receiver.IsValid()) continue;
			ScriptInstance* const instance = GetInstance(receiver);
			if (instance == nullptr) continue;
			CallContact(*instance, ContactCallbackOf(event.Type), event);
		}
	}

	void ScriptEngine::LateUpdate(const float deltaTime)
	{
		if (IsScenePaused()) return;
		RunUpdates(ScriptCallback::OnLateUpdate, deltaTime);
	}

	void ScriptEngine::RunUpdates(ScriptCallback callback, float deltaTime)
	{
		for (ScriptInstance* instance : m_Impl->Ordered)
		{
			Call(*instance, callback, CallbackPolicy::Normal, deltaTime);
		}
	}

	TimeState* ScriptEngine::GetTimeState()
	{
		return m_Impl->ActiveScene == nullptr ? nullptr : &m_Impl->ActiveScene->GetTime();
	}

	Scene* ScriptEngine::GetActiveScene() const
	{
		return m_Impl->ActiveScene;
	}

	void ScriptEngine::SetAudioEngine(AudioEngine* audio)
	{
		m_Impl->Audio = audio;
	}

	AudioEngine* ScriptEngine::GetAudioEngine() const
	{
		return m_Impl->Audio;
	}

	TestRun& ScriptEngine::GetTestRun()
	{
		return m_Impl->Test;
	}

	bool ScriptEngine::IsScenePaused() const
	{
		return m_Impl->ActiveScene != nullptr && m_Impl->ActiveScene->GetState() == SceneState::Paused;
	}

	std::vector<UUID> ScriptEngine::GetFaultedEntities() const
	{
		std::vector<UUID> faulted;
		for (const ScriptInstance* instance : m_Impl->Ordered)
		{
			if (instance != nullptr && instance->m_Faulted) faulted.push_back(instance->m_EntityID);
		}
		return faulted;
	}

	ScriptInstance* ScriptEngine::GetInstance(const Entity& entity) const
	{
		return GetInstanceByEntityID(entity.GetUUID());
	}

	ScriptInstance* ScriptEngine::GetInstanceByEntityID(const UUID& id) const
	{
		const auto found = m_Impl->Instances.find(id);
		return found == m_Impl->Instances.end() ? nullptr : found->second.get();
	}

	ScriptInstance* ScriptEngine::FindInstanceBySelf(lua_State* state, const int index) const
	{
		// The table is the identity: `rawequal` against each instance's own `m_Self`,
		// which is exact and holds no reference a script could outlive. An instance is
		// not a cheap thing to look up, so the search is only for the methods that
		// have to find one, and those a script calls once in a while.
		for (ScriptInstance* instance : m_Impl->Ordered)
		{
			if (instance == nullptr || !instance->m_Self.valid()) continue;
			sol::stack::push(state, instance->m_Self);
			const bool same = lua_rawequal(state, index, -1) != 0;
			lua_pop(state, 1);
			if (same) return instance;
		}
		return nullptr;
	}

	lua_State* ScriptEngine::GetState()
	{
		return m_Impl->State();
	}

	std::span<ScriptInstance*> ScriptEngine::GetInstances() const
	{
		return m_Impl->Ordered;
	}

	void ScriptEngine::InitializeGlobal()
	{
		// The registry is built and described by the function that owns it, so a session
		// and a caller that never makes one -- the editor's script test batch -- ask the
		// same question and get the same answer.
		(void)GetGlobalApiRegistry();
	}

	void ScriptEngine::ShutdownGlobal()
	{
		ShutdownGlobalApiRegistry();
	}

	ScriptApiRegistry& ScriptEngine::GetApiRegistry()
	{
		return GetGlobalApiRegistry();
	}
} // namespace Basalt::Scripting
