// The `Input`, `Key`, `Mouse` and `Gamepad` modules, docs/design/09-Scripting.md
// section 9.6.12.

#include "ScriptInput.h"

#include "Basalt/Core/Input.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Core/Window.h"
#include "Basalt/Scripting/ScriptApiBinding.h"
#include "Basalt/Scripting/ScriptValueTypes.h"

#include <glm/glm.hpp>
#include <lauxlib.h>
#include <lua.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace Basalt::Scripting
{
	namespace
	{
		const ScriptApiRegistry* g_Registry = nullptr;

		// One function of the module: the name it is installed and described under,
		// and what the reference says about it.
		struct Function
		{
			std::string_view Name;
			ScriptFunction Callable;
			std::string_view Signature;
			std::string_view Description;
			std::string_view Example;
		};

		// Beyond this a double is not exactly an integer, and casting one to
		// std::int64_t is undefined.
		constexpr double WholeLimit = 9.0e18;

		// Resolves one name of one of the four enumerations of 03 section 3.6.2.
		using NameLookup = std::optional<std::int64_t> (*)(std::string_view);

		// One of those enumerations as an argument: what a script calls it, how a
		// name is resolved, which other namespace a name might belong to instead,
		// and the range an integer must fall inside.
		struct EnumNames
		{
			std::string_view Kind;
			// What the neighbouring namespace is called, for the message a name from
			// it produces. Empty where there is no neighbour to confuse it with.
			std::string_view OtherKind;
			NameLookup Lookup;
			NameLookup Other;
			std::int64_t Max; // exclusive
			// The smallest value the enumeration has. A raise never returns, and the
			// value it does return must still be one the enumeration contains, since
			// `KeyCode` starts at 32 and casting 0 into it is out of range.
			std::int64_t First;
		};

		std::optional<std::int64_t> KeyByName(std::string_view name)
		{
			const std::optional<KeyCode> key = KeyCodeFromString(name);
			if (!key.has_value()) return std::nullopt;
			return std::optional<std::int64_t>{ static_cast<std::int64_t>(*key) };
		}

		std::optional<std::int64_t> MouseButtonByName(std::string_view name)
		{
			const std::optional<MouseButton> button = MouseButtonFromString(name);
			if (!button.has_value()) return std::nullopt;
			return std::optional<std::int64_t>{ static_cast<std::int64_t>(*button) };
		}

		std::optional<std::int64_t> GamepadButtonByName(std::string_view name)
		{
			const std::optional<GamepadButton> button = GamepadButtonFromString(name);
			if (!button.has_value()) return std::nullopt;
			return std::optional<std::int64_t>{ static_cast<std::int64_t>(*button) };
		}

		std::optional<std::int64_t> GamepadAxisByName(std::string_view name)
		{
			const std::optional<GamepadAxis> axis = GamepadAxisFromString(name);
			if (!axis.has_value()) return std::nullopt;
			return std::optional<std::int64_t>{ static_cast<std::int64_t>(*axis) };
		}

		constexpr EnumNames KeyNames{ "key", "", &KeyByName, nullptr, static_cast<std::int64_t>(KeyCodeCount),
			static_cast<std::int64_t>(KeyCode::Space) };
		constexpr EnumNames MouseButtonNames{ "mouse button", "", &MouseButtonByName, nullptr, static_cast<std::int64_t>(MouseButtonCount),
			static_cast<std::int64_t>(MouseButton::Left) };
		constexpr EnumNames GamepadButtonNames{ "gamepad button", "gamepad axis", &GamepadButtonByName, &GamepadAxisByName,
			static_cast<std::int64_t>(GamepadButtonCount), static_cast<std::int64_t>(GamepadButton::A) };
		constexpr EnumNames GamepadAxisNames{ "gamepad axis", "gamepad button", &GamepadAxisByName, &GamepadButtonByName,
			static_cast<std::int64_t>(GamepadAxisCount), static_cast<std::int64_t>(GamepadAxis::LeftX) };

		// One enum value, as section 9.6.12 gives it: `Key.Space` or `"Space"`.
		//
		// A name the namespace does not have raises, and one that belongs to the
		// namespace next door says so -- `Gamepad.LeftX` and `Gamepad.A` are both
		// 0, so an integer cannot tell a button from an axis and only a name can.
		// An integer is read as the namespace the function asked for, which is the
		// only reading available once the name is gone.
		//
		// The range is checked here rather than left to the engine because two of
		// the queries assert on an index outside theirs, and a script's typo is not
		// a programmer error in this engine's sense.
		[[nodiscard]] std::int64_t ReadEnum(lua_State* state, int index, std::string_view function, EnumNames names)
		{
			if (lua_isnumber(state, index))
			{
				const double value = lua_tonumber(state, index);
				// The cast to an integer is only defined inside the range of one, and
				// `1e300` is a number Lua will happily pass.
				if (!(value >= -WholeLimit && value <= WholeLimit) || value != std::floor(value))
				{
					ScriptRaise(state, "%s: a %s is a whole number, got %.6g", function.data(), names.Kind.data(), value);
					return names.First;
				}
				const auto integer = static_cast<std::int64_t>(value);
				if (integer < 0 || integer >= names.Max)
				{
					ScriptRaise(state, "%s: %s %lld is out of range", function.data(), names.Kind.data(), integer);
					return names.First;
				}
				return integer;
			}

			std::string_view name;
			if (lua_isstring(state, index))
			{
				std::size_t length = 0;
				const char* const text = lua_tolstring(state, index, &length);
				name = std::string_view(text, length);
				if (const std::optional<std::int64_t> value = names.Lookup(name); value.has_value()) return *value;
				if (names.Other != nullptr && names.Other(name).has_value())
				{
					ScriptRaise(state, "%s: '%.*s' is a %s, not a %s", function.data(), static_cast<int>(name.size()), name.data(),
						names.OtherKind.data(), names.Kind.data());
					return names.First;
				}
				ScriptRaise(state, "%s: unknown %s '%.*s'", function.data(), names.Kind.data(), static_cast<int>(name.size()), name.data());
				return names.First;
			}

			ScriptRaise(state, "%s: expects a %s, got %s", function.data(), names.Kind.data(), ScriptTypeName(state, index).c_str());
			return names.First;
		}

		[[nodiscard]] KeyCode ReadKey(lua_State* state, int index, std::string_view function)
		{
			return static_cast<KeyCode>(static_cast<std::uint16_t>(ReadEnum(state, index, function, KeyNames)));
		}

		[[nodiscard]] MouseButton ReadMouseButton(lua_State* state, int index, std::string_view function)
		{
			return static_cast<MouseButton>(static_cast<std::uint8_t>(ReadEnum(state, index, function, MouseButtonNames)));
		}

		[[nodiscard]] GamepadButton ReadGamepadButton(lua_State* state, int index, std::string_view function)
		{
			return static_cast<GamepadButton>(static_cast<std::uint8_t>(ReadEnum(state, index, function, GamepadButtonNames)));
		}

		[[nodiscard]] GamepadAxis ReadGamepadAxis(lua_State* state, int index, std::string_view function)
		{
			return static_cast<GamepadAxis>(static_cast<std::uint8_t>(ReadEnum(state, index, function, GamepadAxisNames)));
		}

		// A gamepad, numbered 1-4 as section 9.6.12 numbers them and stored as the
		// slot 0-3 the engine counts in.
		[[nodiscard]] std::uint32_t ReadGamepad(lua_State* state, int index, std::string_view function)
		{
			if (!lua_isnumber(state, index))
			{
				ScriptRaise(state, "%s: expects a gamepad number, got %s", function.data(), ScriptTypeName(state, index).c_str());
				return 0;
			}
			const double value = lua_tonumber(state, index);
			if (!(value >= -WholeLimit && value <= WholeLimit) || value != std::floor(value))
			{
				ScriptRaise(state, "%s: a gamepad number is a whole number, got %.6g", function.data(), value);
				return 0;
			}
			const auto slot = static_cast<std::int64_t>(value);
			if (slot < 1 || slot > static_cast<std::int64_t>(MaxGamepads))
			{
				ScriptRaise(state, "%s: gamepads are numbered 1-%u, got %lld", function.data(), static_cast<unsigned>(MaxGamepads),
					static_cast<long long>(value));
				return 0;
			}
			return static_cast<std::uint32_t>(slot - 1);
		}

		// An action name. Whether the action exists is the caller's question and its
		// error message, because only it knows which of the three queries it is.
		// `lua_isstring` answers yes for a number, which would turn a mistyped
		// argument into an action nobody has named.
		[[nodiscard]] std::string_view ReadAction(lua_State* state, int index, std::string_view function)
		{
			if (lua_type(state, index) != LUA_TSTRING)
			{
				ScriptRaise(state, "%s: expects an action name, got %s", function.data(), ScriptTypeName(state, index).c_str());
				return {};
			}
			std::size_t length = 0;
			const char* const text = lua_tolstring(state, index, &length);
			return std::string_view(text, length);
		}

		[[nodiscard]] std::string_view RequireAction(lua_State* state, int index, std::string_view function)
		{
			const std::string_view action = ReadAction(state, index, function);
			if (Input::HasAction(action)) return action;
			ScriptRaise(state, "%s: unknown action '%.*s'", function.data(), static_cast<int>(action.size()), action.data());
			return {};
		}

		// One of `"Normal"`, `"Hidden"` and `"Locked"` (03 section 3.6.1).
		enum class ModeName : std::uint8_t
		{
			Normal = 0,
			Hidden,
			Locked,
			Count
		};

		struct ModeInfo
		{
			std::string_view Name;
			CursorMode Mode;
		};

		constexpr std::array<ModeInfo, 3> CursorModes{
			ModeInfo{ "Normal", CursorMode::Normal },
            ModeInfo{ "Hidden", CursorMode::Hidden },
            ModeInfo{ "Locked", CursorMode::Locked }
		};

		[[nodiscard]] ModeName ReadModeName(std::string_view name)
		{
			for (std::size_t index = 0; index < CursorModes.size(); ++index)
				if (CursorModes[index].Name == name) return static_cast<ModeName>(index);
			return ModeName::Count;
		}

		[[nodiscard]] CursorMode ReadCursorMode(lua_State* state, int index, std::string_view function)
		{
			if (lua_type(state, index) != LUA_TSTRING)
			{
				ScriptRaise(state, "%s: expects a cursor mode, got %s", function.data(), ScriptTypeName(state, index).c_str());
				return CursorMode::Normal;
			}
			std::size_t length = 0;
			const char* const text = lua_tolstring(state, index, &length);
			const std::string_view name(text, length);
			const ModeName mode = ReadModeName(name);
			if (mode == ModeName::Count)
			{
				ScriptRaise(state, "%s: unknown cursor mode '%.*s'", function.data(), static_cast<int>(name.size()), name.data());
				return CursorMode::Normal;
			}
			return CursorModes[static_cast<std::size_t>(mode)].Mode;
		}

		// The window's content scale, guarded: a scale of zero would divide by
		// nothing and a negative one would mirror the screen.
		[[nodiscard]] glm::vec2 LogicalPixels(glm::vec2 framebuffer)
		{
			const glm::vec2 scale = Input::GetContentScale();
			const glm::vec2 safe{ scale.x > 0.0f ? scale.x : 1.0f, scale.y > 0.0f ? scale.y : 1.0f };
			return framebuffer / safe;
		}

		void PushVec2(lua_State* state, glm::vec2 value)
		{
			const std::array<float, 2> components{ value.x, value.y };
			PushScriptValue(state, "Vec2", components);
		}

		int LuaIsKeyDown(lua_State* state)
		{
			lua_pushboolean(state, Input::IsKeyDown(ReadKey(state, 1, "Input.IsKeyDown")));
			return 1;
		}

		int LuaIsKeyPressed(lua_State* state)
		{
			lua_pushboolean(state, Input::IsKeyPressed(ReadKey(state, 1, "Input.IsKeyPressed")));
			return 1;
		}

		int LuaIsKeyReleased(lua_State* state)
		{
			lua_pushboolean(state, Input::IsKeyReleased(ReadKey(state, 1, "Input.IsKeyReleased")));
			return 1;
		}

		int LuaIsMouseButtonDown(lua_State* state)
		{
			lua_pushboolean(state, Input::IsMouseButtonDown(ReadMouseButton(state, 1, "Input.IsMouseButtonDown")));
			return 1;
		}

		int LuaIsMouseButtonPressed(lua_State* state)
		{
			lua_pushboolean(state, Input::IsMouseButtonPressed(ReadMouseButton(state, 1, "Input.IsMouseButtonPressed")));
			return 1;
		}

		int LuaIsMouseButtonReleased(lua_State* state)
		{
			lua_pushboolean(state, Input::IsMouseButtonReleased(ReadMouseButton(state, 1, "Input.IsMouseButtonReleased")));
			return 1;
		}

		// Logical pixels, section 9.6.12: the snapshot is in framebuffer pixels and
		// a script draws and hit-tests in logical ones.
		int LuaGetMousePosition(lua_State* state)
		{
			PushVec2(state, LogicalPixels(Input::GetMousePosition()));
			return 1;
		}

		int LuaGetMouseDelta(lua_State* state)
		{
			PushVec2(state, LogicalPixels(Input::GetMouseDelta()));
			return 1;
		}

		// Wheel lines rather than pixels, so no content scale: a scroll tick is a
		// tick on every display.
		int LuaGetScrollDelta(lua_State* state)
		{
			PushVec2(state, Input::GetScrollDelta());
			return 1;
		}

		int LuaIsGamepadConnected(lua_State* state)
		{
			lua_pushboolean(state, Input::IsGamepadConnected(ReadGamepad(state, 1, "Input.IsGamepadConnected")));
			return 1;
		}

		int LuaIsGamepadButtonDown(lua_State* state)
		{
			const std::uint32_t gamepad = ReadGamepad(state, 1, "Input.IsGamepadButtonDown");
			const GamepadButton button = ReadGamepadButton(state, 2, "Input.IsGamepadButtonDown");
			lua_pushboolean(state, Input::IsGamepadButtonDown(gamepad, button));
			return 1;
		}

		int LuaIsGamepadButtonPressed(lua_State* state)
		{
			const std::uint32_t gamepad = ReadGamepad(state, 1, "Input.IsGamepadButtonPressed");
			const GamepadButton button = ReadGamepadButton(state, 2, "Input.IsGamepadButtonPressed");
			lua_pushboolean(state, Input::IsGamepadButtonPressed(gamepad, button));
			return 1;
		}

		int LuaIsGamepadButtonReleased(lua_State* state)
		{
			const std::uint32_t gamepad = ReadGamepad(state, 1, "Input.IsGamepadButtonReleased");
			const GamepadButton button = ReadGamepadButton(state, 2, "Input.IsGamepadButtonReleased");
			lua_pushboolean(state, Input::IsGamepadButtonReleased(gamepad, button));
			return 1;
		}

		int LuaGetGamepadAxis(lua_State* state)
		{
			const std::uint32_t gamepad = ReadGamepad(state, 1, "Input.GetGamepadAxis");
			const GamepadAxis axis = ReadGamepadAxis(state, 2, "Input.GetGamepadAxis");
			lua_pushnumber(state, Input::GetGamepadAxis(gamepad, axis));
			return 1;
		}

		int LuaIsActionDown(lua_State* state)
		{
			lua_pushboolean(state, Input::IsActionDown(RequireAction(state, 1, "Input.IsActionDown")));
			return 1;
		}

		int LuaIsActionPressed(lua_State* state)
		{
			lua_pushboolean(state, Input::IsActionPressed(RequireAction(state, 1, "Input.IsActionPressed")));
			return 1;
		}

		int LuaIsActionReleased(lua_State* state)
		{
			lua_pushboolean(state, Input::IsActionReleased(RequireAction(state, 1, "Input.IsActionReleased")));
			return 1;
		}

		int LuaGetActionValue(lua_State* state)
		{
			lua_pushnumber(state, Input::GetActionValue(RequireAction(state, 1, "Input.GetActionValue")));
			return 1;
		}

		// Section 9.6.12's one writable thing. Without a window the request is
		// remembered and answered rather than raised: a headless run and an
		// injected one have no cursor to hide (13-Testing.md, `Input.test.lua`).
		int LuaSetCursorMode(lua_State* state)
		{
			Input::SetCursorMode(ReadCursorMode(state, 1, "Input.SetCursorMode"));
			return 0;
		}

		int LuaGetCursorMode(lua_State* state)
		{
			for (const ModeInfo& mode : CursorModes)
			{
				if (mode.Mode != Input::GetCursorMode()) continue;
				lua_pushstring(state, mode.Name.data());
				return 1;
			}
			// Unreachable while CursorMode has the three enumerators CursorModes
			// lists; a fourth one is a compile error there, not a surprise here.
			ScriptRaise(state, "Input.GetCursorMode: the engine has no name for the current cursor mode");
			return 1;
		}

		// `Key.Space`, `Mouse.Left` and `Gamepad.A`. The three tables are installed
		// empty and answer every key from the engine's own name tables, so the
		// values a script reads and the names it may pass to `Input` are one list
		// and cannot drift. A constant is a read and not a call (section 9.5.3), so
		// nothing here is counted.
		[[nodiscard]] bool FindConstant(lua_State* state, NameLookup lookup, std::int64_t& value)
		{
			if (!lua_isstring(state, 2)) return false;
			std::size_t length = 0;
			const char* const text = lua_tolstring(state, 2, &length);
			const std::optional<std::int64_t> found = lookup(std::string_view(text, length));
			if (!found.has_value()) return false;
			value = *found;
			return true;
		}

		[[nodiscard]] int PushConstant(lua_State* state, NameLookup lookup)
		{
			std::int64_t value = 0;
			if (!FindConstant(state, lookup, value))
			{
				lua_pushnil(state);
				return 1;
			}
			lua_pushinteger(state, value);
			return 1;
		}

		int IndexKey(lua_State* state)
		{
			return PushConstant(state, &KeyByName);
		}

		int IndexMouseButton(lua_State* state)
		{
			return PushConstant(state, &MouseButtonByName);
		}

		// `Gamepad` holds both enumerations, because section 9.6.12 documents one
		// `Gamepad` table with buttons and axes in it. Their values overlap -- `A`
		// and `LeftX` are both 0 -- which is why a function reads an integer as its
		// own namespace and a name as the namespace it was written in.
		int IndexGamepad(lua_State* state)
		{
			std::int64_t value = 0;
			if (FindConstant(state, &GamepadButtonByName, value))
			{
				lua_pushinteger(state, value);
				return 1;
			}
			return PushConstant(state, &GamepadAxisByName);
		}

		// A fresh table rather than `luaL_newmetatable`: nothing looks these three up
		// by name, and one name shared between them would give all three whichever
		// `__index` was installed first.
		void InstallIndex(lua_State* state, ScriptFunction index)
		{
			lua_newtable(state);
			const int metatable = lua_absindex(state, -1);
			lua_pushcfunction(state, index);
			lua_setfield(state, metatable, "__index");
			lua_setmetatable(state, -2);
		}

		void InstallTable(lua_State* state, const char* name, ScriptFunction index, int hints)
		{
			lua_createtable(state, 0, hints);
			InstallIndex(state, index);
			lua_setglobal(state, name);
		}

		const Function InputFunctions[] = {
			{ "IsKeyDown",               &LuaIsKeyDown,               "Input.IsKeyDown(key) -> boolean",
             "Whether the key is held this frame. `key` is a `Key` value or its name; an unknown name raises.",														 "if Input.IsKeyDown(Key.Space) then jump() end"                       },
			{ "IsKeyPressed",            &LuaIsKeyPressed,            "Input.IsKeyPressed(key) -> boolean",
             "Whether the key went down this frame. A press and release inside one frame is pressed and released and is not down.",									 "if Input.IsKeyPressed(\"Escape\") then pause() end"                  },
			{ "IsKeyReleased",           &LuaIsKeyReleased,           "Input.IsKeyReleased(key) -> boolean",                     "Whether the key came up this frame.",
             "if Input.IsKeyReleased(Key.E) then drop() end"																																												  },
			{ "IsMouseButtonDown",       &LuaIsMouseButtonDown,       "Input.IsMouseButtonDown(button) -> boolean",
             "Whether the mouse button is held this frame. `button` is a `Mouse` value or its name.",																   "if Input.IsMouseButtonDown(Mouse.Left) then fire() end"              },
			{ "IsMouseButtonPressed",    &LuaIsMouseButtonPressed,    "Input.IsMouseButtonPressed(button) -> boolean",
             "Whether the mouse button went down this frame.",																										  "if Input.IsMouseButtonPressed(Mouse.Right) then aim() end"           },
			{ "IsMouseButtonReleased",   &LuaIsMouseButtonReleased,   "Input.IsMouseButtonReleased(button) -> boolean",
             "Whether the mouse button came up this frame.",																											"if Input.IsMouseButtonReleased(Mouse.Left) then stop() end"          },
			{ "GetMousePosition",        &LuaGetMousePosition,        "Input.GetMousePosition() -> Vec2",
             "The cursor in logical pixels, from the top-left of the game view. Divided by the window content scale, so it "
				"matches what an agent sends.",																														 "local x, y = Input.GetMousePosition().x, Input.GetMousePosition().y" },
			{ "GetMouseDelta",           &LuaGetMouseDelta,           "Input.GetMouseDelta() -> Vec2",
             "How far the cursor moved since the last frame, in logical pixels. Valid in `Locked` mode too, where the cursor "
				"itself is not moved.",																																 "local look = Input.GetMouseDelta() * sensitivity"                    },
			{ "GetScrollDelta",          &LuaGetScrollDelta,          "Input.GetScrollDelta() -> Vec2",
             "Wheel ticks this frame; y is the vertical axis. Wheel lines rather than pixels, so it carries no content scale.",										 "zoom = zoom * (1 + Input.GetScrollDelta().y * 0.1)"                  },
			{ "IsGamepadConnected",      &LuaIsGamepadConnected,      "Input.IsGamepadConnected(index) -> boolean",
             "Whether a gamepad is connected. `index` is 1-4.",																										 "if Input.IsGamepadConnected(1) then"                                 },
			{ "IsGamepadButtonDown",     &LuaIsGamepadButtonDown,     "Input.IsGamepadButtonDown(index, button) -> boolean",
             "Whether the gamepad button is held this frame. `button` is a `Gamepad` button value or its name.",														"if Input.IsGamepadButtonDown(1, Gamepad.A) then"                     },
			{ "IsGamepadButtonPressed",  &LuaIsGamepadButtonPressed,  "Input.IsGamepadButtonPressed(index, button) -> boolean",
             "Whether the gamepad button went down this frame.",																										"if Input.IsGamepadButtonPressed(1, Gamepad.Start) then"              },
			{ "IsGamepadButtonReleased", &LuaIsGamepadButtonReleased, "Input.IsGamepadButtonReleased(index, button) -> boolean",
             "Whether the gamepad button came up this frame.",																										  "if Input.IsGamepadButtonReleased(1, \"Back\") then"                  },
			{ "GetGamepadAxis",          &LuaGetGamepadAxis,          "Input.GetGamepadAxis(index, axis) -> number",
             "A stick in [-1, 1] with +Y up and the radial dead zone rescaled, or a trigger in [0, 1].",																"local move = Input.GetGamepadAxis(1, Gamepad.LeftY)"                 },
			{ "IsActionDown",            &LuaIsActionDown,            "Input.IsActionDown(action) -> boolean",
             "Whether the action named by the project's input settings is held this frame. An unknown name raises.",													"if Input.IsActionDown(\"Jump\") then jump() end"                     },
			{ "IsActionPressed",         &LuaIsActionPressed,         "Input.IsActionPressed(action) -> boolean",
             "Whether the action went down this frame, from any of its bindings.",																					  "if Input.IsActionPressed(\"Fire\") then shoot() end"                 },
			{ "IsActionReleased",        &LuaIsActionReleased,        "Input.IsActionReleased(action) -> boolean",
             "Whether the action came up this frame.",																												  "if Input.IsActionReleased(\"Sprint\") then stopSprinting() end"      },
			{ "GetActionValue",          &LuaGetActionValue,          "Input.GetActionValue(action) -> number",
             "The action's value in [-1, 1]: 0 or 1 for a button binding, the axis value for an axis one.",															 "local throttle = Input.GetActionValue(\"Throttle\")"                 },
			{ "SetCursorMode",           &LuaSetCursorMode,           "Input.SetCursorMode(mode)",
             "`\"Normal\"`, `\"Hidden\"` or `\"Locked\"` (hidden and unlimited relative movement, for FPS look). Remembers the "
				"request where there is no window.",																													"Input.SetCursorMode(\"Locked\")"                                     },
			{ "GetCursorMode",           &LuaGetCursorMode,           "Input.GetCursorMode() -> string",
             "The cursor mode as `\"Normal\"`, `\"Hidden\"` or `\"Locked\"`.",																						  "if Input.GetCursorMode() == \"Locked\" then"                         },
		};

		// Installs one function on the module table, counted when there is a
		// registry to count against.
		void Install(lua_State* state, int tableIndex, const Function& function)
		{
			const std::string key{ function.Name };
			if (g_Registry == nullptr)
			{
				lua_pushcfunction(state, function.Callable);
			}
			else
			{
				const auto id = g_Registry->FindID("Input", function.Name, ScriptApiKind::Function);
				ScriptPushFunction(state, function.Callable, id, *g_Registry);
			}
			lua_setfield(state, tableIndex, key.c_str());
		}
	} // namespace

	void DescribeScriptInput(ScriptApiRegistry& registry)
	{
		for (const Function& function : InputFunctions)
		{
			registry.Register({ .ID = 0,
				.Module = "Input",
				.Name = std::string(function.Name),
				.Kind = ScriptApiKind::Function,
				.Signature = std::string(function.Signature),
				.Description = std::string(function.Description),
				.Example = std::string(function.Example),
				.CallCount = 0 });
		}
	}

	void BindScriptInput(lua_State* state, const ScriptApiRegistry* registry)
	{
		g_Registry = registry;

		lua_createtable(state, 0, static_cast<int>(sizeof(InputFunctions) / sizeof(InputFunctions[0])));
		// The table's absolute index: Install pushes a function first, which moves
		// the table down one.
		const int table = lua_absindex(state, -1);
		for (const Function& function : InputFunctions)
			Install(state, table, function);
		lua_setglobal(state, "Input");

		InstallTable(state, "Key", &IndexKey, static_cast<int>(KeyCodeCount / 2));
		InstallTable(state, "Mouse", &IndexMouseButton, static_cast<int>(MouseButtonCount));
		InstallTable(state, "Gamepad", &IndexGamepad, static_cast<int>(GamepadButtonCount + GamepadAxisCount));
	}

	KeyCode ReadScriptKey(lua_State* state, const int index, const std::string_view function)
	{
		return ReadKey(state, index, function);
	}

	MouseButton ReadScriptMouseButton(lua_State* state, const int index, const std::string_view function)
	{
		return ReadMouseButton(state, index, function);
	}
} // namespace Basalt::Scripting
