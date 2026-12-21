// A script class that records every lifecycle callback, for the tests that assert
// the order of docs/design/09-Scripting.md section 9.3.4 and the stage order of
// docs/design/05-ECS-Scene.md section 5.8.
//
// Header-only: two suites use it and neither wants a translation unit of its own.

#pragma once

#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Scripting/ScriptClass.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Basalt/Scripting/ScriptProperties.h"

#include <sol/sol.hpp>

#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Basalt::Testing
{
	// `RegisterAsset` is protected, so a test that needs a registered asset does
	// what every real loader does and subclasses the manager.
	// Not sealed: a test that needs a second kind of registered asset -- the play
	// session test serves scene assets as well -- subclasses it rather than repeating
	// the script source.
	class RecordingScriptAssets : public RuntimeAssetManager
	{
	public:
		using RuntimeAssetManager::RuntimeAssetManager;

		void Add(const Ref<ScriptAsset>& script, AssetMetadata metadata) { RegisterAsset(script, std::move(metadata)); }
	};

	// One class with every callback of section 9.3.4 recording into its own `Log`
	// table, so two classes running side by side never mix. Every record names the
	// entity that produced it, through the `Name` property of section 9.2.2, which
	// makes an interleaving of two instances readable in the expectation.
	//
	// The recording lives on the class table rather than in a global because a
	// class chunk runs with the sandbox's strict globals: a global assignment in
	// it raises. `updateBody` is spliced into OnUpdate, so one shape of file
	// expresses both a healthy and a raising script.
	inline AssetHandle AddRecordingScript(
		RecordingScriptAssets& assets, const AssetHandle handle, const std::string& path, const std::string& updateBody = std::string{})
	{
		const std::string source = std::string{ "local Class = {}\n"
												"Class.Log = {}\n"
												"local function Trace()\n"
												"\treturn Class.Log\n"
												"end\n" } +
			"Class.Properties = { Name = { Type = \"String\", Default = \"?\" } }\n"
			"local function Record(self, name)\n"
			"\tlocal trace = Trace()\n"
			"\ttrace[#trace + 1] = self.Name .. \".\" .. name\n"
			"end\n"
			"function Class:OnCreate() Record(self, \"OnCreate\") end\n"
			"function Class:OnEnable() Record(self, \"OnEnable\") end\n"
			"function Class:OnDisable() Record(self, \"OnDisable\") end\n"
			// The fixed step is kept aside rather than recorded in the log: 09
			// section 9.6.1's table gives OnFixedUpdate an argument and no other
			// callback one, and a binding that dropped it would otherwise look
			// identical in the order.
			"function Class:OnFixedUpdate(dt) Record(self, \"OnFixedUpdate\") Trace().FixedDelta = dt end\n"
			"function Class:OnUpdate(dt)\n"
			"\tRecord(self, \"OnUpdate\")\n" +
			updateBody +
			"\nend\n"
			"function Class:OnLateUpdate(dt) Record(self, \"OnLateUpdate\") end\n"
			// 07 section 7.4.4's four contact callbacks. The contact table is kept
			// beside the log as named fields rather than recorded in it, for the
			// reason `FixedDelta` is: `ReadScriptLog` walks the array part.
			"local function RecordContact(self, name, contact)\n"
			"	Record(self, name)\n"
			"	local trace = Trace()\n"
			"	if contact ~= nil then\n"
			"		trace.Contact = contact\n"
			"	end\n"
			"end\n"
			"function Class:OnCollisionEnter(other, contact) RecordContact(self, \"OnCollisionEnter\", contact) end\n"
			"function Class:OnCollisionExit(other) Record(self, \"OnCollisionExit\") end\n"
			"function Class:OnTriggerEnter(other, contact) RecordContact(self, \"OnTriggerEnter\", contact) end\n"
			"function Class:OnTriggerExit(other) Record(self, \"OnTriggerExit\") end\n"
			"function Class:OnDestroy() Record(self, \"OnDestroy\") end\n"
			"return Class\n";

		// The importer is what parses a schema in a real project, so a test goes
		// through the same entry point rather than hand-writing descriptors.
		const ScriptSchemaResult parsed = ParseScriptSchema(source, "@" + path);

		auto asset = CreateRef<ScriptAsset>();
		asset->SetData(source, "@" + path, parsed.Properties, parsed.Errors);

		AssetMetadata metadata;
		metadata.Handle = handle;
		metadata.Type = AssetType::Script;
		metadata.Path = path;
		assets.Add(asset, std::move(metadata));
		return handle;
	}

	// The recording of one class, read out with the C API rather than through
	// sol2's proxies, whose conversion of a table index to an object is ambiguous
	// for some compilers. The table is held by reference, so it can be read after
	// the instances that wrote to it are gone.
	inline std::vector<std::string> ReadScriptLog(const sol::table& log)
	{
		std::vector<std::string> order;
		if (!log.valid()) return order;

		lua_State* const state = log.lua_state();
		const int base = lua_gettop(state);
		sol::stack::push(state, log);
		const lua_Integer count = lua_rawlen(state, -1);
		for (lua_Integer index = 1; index <= count; ++index)
		{
			lua_rawgeti(state, -1, index);
			order.emplace_back(lua_tostring(state, -1) != nullptr ? lua_tostring(state, -1) : "");
			lua_pop(state, 1);
		}
		lua_settop(state, base);
		BS_CORE_ASSERT(lua_gettop(state) == base, "reading a recording left the stack behind");
		return order;
	}

	// The recording table of a live instance. `self` finds it through the class
	// table its metatable points at (section 9.3.5 step 2).
	inline sol::table ScriptLogOf(const Scripting::ScriptEngine& engine, const Entity& entity)
	{
		Scripting::ScriptInstance* const instance = engine.GetInstance(entity);
		if (instance == nullptr) return sol::table{};
		return instance->GetSelf()["Log"].get<sol::table>();
	}

	// The `dt` of the last OnFixedUpdate this instance saw, or a NaN when it has seen
	// none. 09 section 9.6.1's table gives that one callback an argument and no other
	// one an argument, and a binding that dropped it would look identical in the
	// recorded order. It lives beside the log rather than in it because `ReadScriptLog`
	// walks the array part, and a named key is not in it.
	//
	// Read with the C API for the same reason ReadScriptLog is: a sol2 index of a
	// table returns a proxy, and turning one into a value is ambiguous for some
	// compilers.
	// The dotted segments of a path like `"Contact.Normal.y"`.
	inline std::vector<std::string_view> SplitPath(std::string_view path)
	{
		std::vector<std::string_view> keys;
		size_t start = 0;
		while (true)
		{
			const size_t dot = path.find('.', start);
			keys.push_back(path.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start));
			if (dot == std::string_view::npos) break;
			start = dot + 1;
		}
		return keys;
	}

	inline double LogNumberOf(const Scripting::ScriptEngine& engine, const Entity& entity, std::string_view key)
	{
		const sol::table log = ScriptLogOf(engine, entity);
		if (!log.valid()) return std::numeric_limits<double>::quiet_NaN();

		lua_State* const state = log.lua_state();
		const int base = lua_gettop(state);
		sol::stack::push(state, log);
		lua_pushlstring(state, key.data(), key.size());
		lua_gettable(state, -2);
		const double value = lua_tonumber(state, -1);
		const bool present = !lua_isnoneornil(state, -1);
		lua_settop(state, base);
		BS_CORE_ASSERT(lua_gettop(state) == base, "reading a recording left the stack behind");
		return present ? value : std::numeric_limits<double>::quiet_NaN();
	}

	// A number in the last table an instance received, by dotted path:
	// `"Contact.Impulse"`, `"Contact.Normal.y"` and so on. A NaN when the instance
	// has no such number. The contact tables of 07 section 7.2 are the only place a
	// script sees the point, the normal and the impulse of a contact.
	inline double ContactFieldOf(const Scripting::ScriptEngine& engine, const Entity& entity, std::string_view path)
	{
		const sol::table log = ScriptLogOf(engine, entity);
		if (!log.valid()) return std::numeric_limits<double>::quiet_NaN();

		lua_State* const state = log.lua_state();
		const int base = lua_gettop(state);
		sol::stack::push(state, log);

		// Every segment but the last has to be a table; the last one names the value
		// itself, which is the number this returns.
		const std::vector<std::string_view> keys = SplitPath(path);
		bool reached = !keys.empty();
		for (size_t index = 0; reached && index < keys.size(); ++index)
		{
			// With an explicit length rather than `key.data()`: a segment of a path is
			// a window into the caller's string and is not terminated where the segment
			// ends, so a C API call that reads it as a C string would read on past it.
			lua_pushlstring(state, keys[index].data(), keys[index].size());
			lua_gettable(state, -2);
			if (index + 1 < keys.size() && !lua_istable(state, -1))
			{
				reached = false;
				break;
			}
		}
		const double value = reached ? lua_tonumber(state, -1) : std::numeric_limits<double>::quiet_NaN();
		const bool present = reached && !lua_isnoneornil(state, -1);
		lua_settop(state, base);
		BS_CORE_ASSERT(lua_gettop(state) == base, "reading a recording left the stack behind");
		return present ? value : std::numeric_limits<double>::quiet_NaN();
	}

	inline double FixedDeltaOf(const Scripting::ScriptEngine& engine, const Entity& entity)
	{
		const sol::table log = ScriptLogOf(engine, entity);
		if (!log.valid()) return std::numeric_limits<double>::quiet_NaN();

		lua_State* const state = log.lua_state();
		const int base = lua_gettop(state);
		sol::stack::push(state, log);
		lua_getfield(state, -1, "FixedDelta");
		const double delta = lua_tonumber(state, -1);
		const bool present = !lua_isnoneornil(state, -1);
		lua_settop(state, base);
		BS_CORE_ASSERT(lua_gettop(state) == base, "reading a recording left the stack behind");
		return present ? delta : std::numeric_limits<double>::quiet_NaN();
	}
} // namespace Basalt::Testing
