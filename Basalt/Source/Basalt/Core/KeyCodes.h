// Input enumerations, docs/design/03-CoreSystems.md section 3.6.2.
//
// The values equal GLFW's, so conversion is a cast. String names (used in
// JSON, Lua and RPC) are the enumerator names; the name conversions land
// with the input system in M1.7. KeyModifiers comes from 03 section 3.5.3
// (the event classes need it) and mirrors GLFW's GLFW_MOD_* values.

#pragma once

#include "Basalt/Core/Base.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace Basalt
{
	// The key codes (03 section 3.6.2).
	enum class KeyCode : uint16_t
	{
		Space = 32,
		Apostrophe = 39,
		Comma = 44,
		Minus = 45,
		Period = 46,
		Slash = 47,
		Semicolon = 59,
		Equal = 61,
		D0 = 48,
		D1 = 49,
		D2 = 50,
		D3 = 51,
		D4 = 52,
		D5 = 53,
		D6 = 54,
		D7 = 55,
		D8 = 56,
		D9 = 57,
		A = 65,
		B = 66,
		C = 67,
		D = 68,
		E = 69,
		F = 70,
		G = 71,
		H = 72,
		I = 73,
		J = 74,
		K = 75,
		L = 76,
		M = 77,
		N = 78,
		O = 79,
		P = 80,
		Q = 81,
		R = 82,
		S = 83,
		T = 84,
		U = 85,
		V = 86,
		W = 87,
		X = 88,
		Y = 89,
		Z = 90,
		LeftBracket = 91,
		Backslash = 92,
		RightBracket = 93,
		GraveAccent = 96,
		World1 = 161,
		World2 = 162,
		Escape = 256,
		Enter = 257,
		Tab = 258,
		Backspace = 259,
		Insert = 260,
		Delete = 261,
		Right = 262,
		Left = 263,
		Down = 264,
		Up = 265,
		PageUp = 266,
		PageDown = 267,
		Home = 268,
		End = 269,
		CapsLock = 280,
		ScrollLock = 281,
		NumLock = 282,
		PrintScreen = 283,
		Pause = 284,
		F1 = 290,
		F2 = 291,
		F3 = 292,
		F4 = 293,
		F5 = 294,
		F6 = 295,
		F7 = 296,
		F8 = 297,
		F9 = 298,
		F10 = 299,
		F11 = 300,
		F12 = 301,
		F13 = 302,
		F14 = 303,
		F15 = 304,
		F16 = 305,
		F17 = 306,
		F18 = 307,
		F19 = 308,
		F20 = 309,
		F21 = 310,
		F22 = 311,
		F23 = 312,
		F24 = 313,
		F25 = 314,
		KP0 = 320,
		KP1 = 321,
		KP2 = 322,
		KP3 = 323,
		KP4 = 324,
		KP5 = 325,
		KP6 = 326,
		KP7 = 327,
		KP8 = 328,
		KP9 = 329,
		KPDecimal = 330,
		KPDivide = 331,
		KPMultiply = 332,
		KPSubtract = 333,
		KPAdd = 334,
		KPEnter = 335,
		KPEqual = 336,
		LeftShift = 340,
		LeftControl = 341,
		LeftAlt = 342,
		LeftSuper = 343,
		RightShift = 344,
		RightControl = 345,
		RightAlt = 346,
		RightSuper = 347,
		Menu = 348,
	};
	// Array size for indexing by value (03 section 3.6.2).
	constexpr uint32_t KeyCodeCount = 349;

	// The mouse buttons (03 section 3.6.2).
	enum class MouseButton : uint8_t
	{
		Left = 0,
		Right = 1,
		Middle = 2,
		Button4 = 3,
		Button5 = 4,
		Button6 = 5,
		Button7 = 6,
		Button8 = 7,
	};
	constexpr uint32_t MouseButtonCount = 8;

	// The gamepad buttons (03 section 3.6.2). Button A is the bottom face
	// button (Xbox layout naming).
	enum class GamepadButton : uint8_t
	{
		A = 0,
		B = 1,
		X = 2,
		Y = 3,
		LeftBumper = 4,
		RightBumper = 5,
		Back = 6,
		Start = 7,
		Guide = 8,
		LeftThumb = 9,
		RightThumb = 10,
		DpadUp = 11,
		DpadRight = 12,
		DpadDown = 13,
		DpadLeft = 14,
	};
	constexpr uint32_t GamepadButtonCount = 15;

	// The gamepad axes (03 section 3.6.2). Sticks are [-1, 1] with +Y = up.
	enum class GamepadAxis : uint8_t
	{
		LeftX = 0,
		LeftY = 1,
		RightX = 2,
		RightY = 3,
		LeftTrigger = 4,
		RightTrigger = 5,
	};
	constexpr uint32_t GamepadAxisCount = 6;

	// Only joysticks where glfwJoystickIsGamepad() is true are used; they
	// occupy engine slots 0..MaxGamepads-1 in connection order
	// (03 section 3.6.2).
	constexpr uint32_t MaxGamepads = 4;

	// The keyboard modifiers carried by input events (03 section 3.5.3);
	// the values are GLFW's GLFW_MOD_* values.
	enum class KeyModifiers : uint8_t
	{
		None = 0,
		Shift = BIT(0),
		Control = BIT(1),
		Alt = BIT(2),
		Super = BIT(3),
		CapsLock = BIT(4),
		NumLock = BIT(5),
	};
	BS_DEFINE_ENUM_FLAG_OPERATORS(KeyModifiers)

	// The name conversions (03 section 3.6.2): the names used in JSON, Lua
	// and RPC are the enumerator names; FromString is a case-sensitive exact
	// match.
	// Every name the conversions below accept, in table order. Section 10.3.7's input
	// action editor builds its combos from these, so a binding the editor can write is a
	// binding section 3.6.4's decoder reads.
	[[nodiscard]] std::span<const std::string_view> AllKeyCodeNames();
	[[nodiscard]] std::span<const std::string_view> AllMouseButtonNames();
	[[nodiscard]] std::span<const std::string_view> AllGamepadButtonNames();
	[[nodiscard]] std::span<const std::string_view> AllGamepadAxisNames();

	std::string_view KeyCodeToString(KeyCode key);
	std::optional<KeyCode> KeyCodeFromString(std::string_view name);

	std::string_view MouseButtonToString(MouseButton button);
	std::optional<MouseButton> MouseButtonFromString(std::string_view name);

	std::string_view GamepadButtonToString(GamepadButton button);
	std::optional<GamepadButton> GamepadButtonFromString(std::string_view name);

	std::string_view GamepadAxisToString(GamepadAxis axis);
	std::optional<GamepadAxis> GamepadAxisFromString(std::string_view name);
}
