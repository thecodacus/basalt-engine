// The `Time` module, docs/design/09-Scripting.md section 9.6.13.

#include "ScriptTime.h"

#include "Basalt/Core/Time.h"
#include "Basalt/Scripting/ScriptApiBinding.h"
#include "Basalt/Scripting/ScriptEngine.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

extern "C"
{
#include <lauxlib.h>
#include <lua.h>
}

namespace Basalt::Scripting
{
	namespace
	{
		// The engine of the session these bindings were installed for. One VM is
		// bound at a time, which is the shape ScriptEntity.cpp and ScriptLog.cpp
		// already use; the engine is a pointer and not a TimeState because the scene
		// comes and goes under a session that outlives it.
		ScriptEngine* g_Engine = nullptr;
		const ScriptApiRegistry* g_Registry = nullptr;

		// The six fields of section 9.6.13. Only the last is writable.
		enum class Field : std::uint8_t
		{
			DeltaTime = 0,
			UnscaledDeltaTime,
			FixedDeltaTime,
			TimeSinceStart,
			FrameCount,
			TimeScale,
			Count
		};

		struct FieldInfo
		{
			std::string_view Name;
			bool Writable;
			std::string_view Description;
			std::string_view Example;
		};

		constexpr std::array<FieldInfo, static_cast<std::size_t>(Field::Count)> Fields = {
			FieldInfo{ "DeltaTime",         false,
					  "The scaled frame delta in seconds, which is 0 while the scene is paused. In "
				"deterministic mode it equals `FixedDeltaTime`.",																   "local dt = Time.DeltaTime"           },
			FieldInfo{ "UnscaledDeltaTime", false,
					  "The real frame delta in seconds, clamped to 0.1 so that a stall "
				"cannot step physics into a spiral. Never scaled.",																 "local real = Time.UnscaledDeltaTime" },
			FieldInfo{ "FixedDeltaTime",    false,
					  "The fixed step physics runs at, `1 / Settings.Physics.FixedRate`. A script that accumulates for "
				"`OnFixedUpdate` should use this rather than assume 1/60.",														 "local step = Time.FixedDeltaTime"    },
			FieldInfo{ "TimeSinceStart",    false, "Scaled seconds since the scene started, the sum of every frame's `DeltaTime`.",
					  "local age = Time.TimeSinceStart"																												   },
			FieldInfo{ "FrameCount",        false, "Frames simulated since the scene started. The first update makes it 1, not 0.",
					  "if Time.FrameCount % 60 == 0 then"																												 },
			FieldInfo{ "TimeScale",         true,
					  "Scales `DeltaTime`, in [0, 100] and default 1. 0 freezes the scaled clock and the fixed "
				"step; `UnscaledDeltaTime` and `TimeSinceStart`'s unscaled sibling keep going.",									"Time.TimeScale = 0.5 -- half speed"  }
		};

		static_assert(Fields.size() == static_cast<std::size_t>(Field::Count));

		// The scene's clock, or a zeroed one before the scene starts and after it
		// stops. A zeroed TimeState is what a scene that has not begun reads, and it
		// is the honest answer to "how long has this been running" when nothing has.
		TimeState CurrentTime()
		{
			TimeState* const live = g_Engine == nullptr ? nullptr : g_Engine->GetTimeState();
			return live == nullptr ? TimeState{} : *live;
		}

		[[nodiscard]] Field FieldOf(std::string_view name)
		{
			for (std::size_t index = 0; index < Fields.size(); ++index)
			{
				if (Fields[index].Name == name) return static_cast<Field>(index);
			}
			return Field::Count;
		}

		// `Time.DeltaTime` and its siblings. The table holds nothing, so every read
		// arrives here; a field the section does not list is nil rather than a raise,
		// which is how a value type answers a constant it does not have and lets a
		// script test for a feature the way it tests for any other key.
		int Index(lua_State* state)
		{
			const std::string_view key = luaL_checkstring(state, 2);
			const Field field = FieldOf(key);
			if (field == Field::Count)
			{
				lua_pushnil(state);
				return 1;
			}

			if (g_Registry != nullptr)
			{
				const auto id = g_Registry->FindID("Time", Fields[static_cast<std::size_t>(field)].Name, ScriptApiKind::PropertyRead);
				g_Registry->Hit(id);
			}

			const TimeState time = CurrentTime();
			switch (field)
			{
				case Field::DeltaTime:
					lua_pushnumber(state, time.DeltaTime);
					break;
				case Field::UnscaledDeltaTime:
					lua_pushnumber(state, time.UnscaledDeltaTime);
					break;
				case Field::FixedDeltaTime:
					lua_pushnumber(state, time.FixedDeltaTime);
					break;
				case Field::TimeSinceStart:
					lua_pushnumber(state, time.TimeSinceStart);
					break;
				case Field::FrameCount:
					lua_pushinteger(state, static_cast<std::int64_t>(time.FrameCount));
					break;
				case Field::TimeScale:
					lua_pushnumber(state, time.TimeScale);
					break;
				case Field::Count:
					break;
			}
			return 1;
		}

		// `Time.TimeScale = 0.5`. A field the section calls read-only raises rather
		// than being ignored: a script that thinks it has paused the game and has not
		// is the worse of the two outcomes.
		int NewIndex(lua_State* state)
		{
			const std::string_view key = luaL_checkstring(state, 2);
			const Field field = FieldOf(key);
			if (field == Field::Count)
			{
				ScriptRaise(state, "Time: unknown property '%.*s'", static_cast<int>(key.size()), key.data());
				return 0;
			}
			const FieldInfo& info = Fields[static_cast<std::size_t>(field)];
			if (!info.Writable)
			{
				ScriptRaise(state, "Time: %.*s is read-only", static_cast<int>(info.Name.size()), info.Name.data());
				return 0;
			}
			if (!lua_isnumber(state, 3))
			{
				ScriptRaise(state, "Time.TimeScale expects a number, got %s", ScriptTypeName(state, 3).c_str());
				return 0;
			}

			TimeState* const live = g_Engine == nullptr ? nullptr : g_Engine->GetTimeState();
			if (live == nullptr)
			{
				ScriptRaise(state, "Time.TimeScale: there is no scene running");
				return 0;
			}

			if (g_Registry != nullptr)
			{
				const auto id = g_Registry->FindID("Time", info.Name, ScriptApiKind::PropertyWrite);
				g_Registry->Hit(id);
			}
			live->TimeScale = static_cast<float>(std::clamp(lua_tonumber(state, 3), 0.0, 100.0));
			return 0;
		}

		// The table is installed empty and its __index and __newindex answer every
		// key. That is what keeps the described list, the readable list and the
		// writable list one table rather than three that can drift: adding a field to
		// `Fields` is the whole of adding it to `Time`.
		void InstallMetatable(lua_State* state)
		{
			luaL_newmetatable(state, "Basalt.Time");
			const int metatable = lua_absindex(state, -1);
			lua_pushcfunction(state, &Index);
			lua_setfield(state, metatable, "__index");
			lua_pushcfunction(state, &NewIndex);
			lua_setfield(state, metatable, "__newindex");
			// A field is read through the metatable, so the table's own keys must
			// never shadow one: `rawset` is the only way in and nothing uses it.
			lua_setmetatable(state, -2);
		}
	} // namespace

	void DescribeScriptTime(ScriptApiRegistry& registry)
	{
		for (const FieldInfo& info : Fields)
		{
			const std::string name{ info.Name };
			registry.Register({ .ID = 0,
				.Module = "Time",
				.Name = name,
				.Kind = ScriptApiKind::PropertyRead,
				.Signature = "Time." + name + " -> " + (info.Name == "FrameCount" ? "integer" : "number"),
				.Description = std::string(info.Description),
				.Example = std::string(info.Example),
				.CallCount = 0 });
			if (!info.Writable) continue;
			registry.Register({ .ID = 0,
				.Module = "Time",
				.Name = name,
				.Kind = ScriptApiKind::PropertyWrite,
				.Signature = "Time." + name + " = number",
				.Description = std::string(info.Description),
				.Example = std::string(info.Example),
				.CallCount = 0 });
		}
	}

	void BindScriptTime(lua_State* state, const ScriptApiRegistry* registry, ScriptEngine* engine)
	{
		g_Engine = engine;
		g_Registry = registry;

		lua_createtable(state, 0, static_cast<int>(Fields.size()));
		InstallMetatable(state);
		lua_setglobal(state, "Time");
	}
} // namespace Basalt::Scripting
