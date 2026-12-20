// The `Input` module tests, docs/design/13-Testing.md section 13.3.3:
// 'Scripting: input'.
//
// Everything here reaches `Basalt::Input`, which is process-global and has no
// subcase isolation, so this is one flat sequence in the shape of
// Tests/Basalt/Core/InputTests.cpp rather than a set of SUBCASEs: each section
// leaves the input system as the next one expects, and the keys used are ones
// no other Core case relies on.

#include "Basalt/Core/Input.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <cstdint>
#include <string>
#include <vector>

namespace
{
	using Basalt::Input;
	using Basalt::Scripting::ScriptEngine;

	std::string Run(ScriptEngine& engine, const char* source)
	{
		const Basalt::Result<Basalt::Json::Document> result = engine.Evaluate(source);
		if (!result.IsOk()) return std::string("<raised> ") + result.GetError().Message;
		const Basalt::Json::Document& value = result.GetValue();
		if (value.is_string()) return value.get<std::string>();
		return "<not a string>";
	}

	// The names in `names` whose `Input` entry was not counted exactly once, joined
	// into one line. Empty when every one of them was.
	std::string Uncounted(ScriptEngine& engine, const std::vector<const char*>& names)
	{
		Basalt::Scripting::ScriptApiRegistry& api = engine.GetApiRegistry();
		std::string offenders;
		for (const char* name : names)
		{
			const auto id = api.FindID("Input", name, Basalt::Scripting::ScriptApiKind::Function);
			const std::uint64_t count = api.GetEntries()[id].CallCount;
			if (count == 1) continue;
			offenders.append(name).append(" was counted ").append(std::to_string(count)).append(" times; ");
		}
		return offenders;
	}

	Basalt::InjectedEvent Injected(Basalt::InjectedEvent::Kind kind)
	{
		Basalt::InjectedEvent event;
		event.Type = kind;
		return event;
	}

	void PressKey(Basalt::KeyCode key)
	{
		Basalt::InjectedEvent down = Injected(Basalt::InjectedEvent::Kind::KeyDown);
		down.Key = key;
		Input::Inject(down);
	}

	void ReleaseKey(Basalt::KeyCode key)
	{
		Basalt::InjectedEvent up = Injected(Basalt::InjectedEvent::Kind::KeyUp);
		up.Key = key;
		Input::Inject(up);
	}

	void ClickMouseButton(Basalt::MouseButton button, bool down)
	{
		Basalt::InjectedEvent event = Injected(down ? Basalt::InjectedEvent::Kind::MouseDown : Basalt::InjectedEvent::Kind::MouseUp);
		event.Mouse = button;
		Input::Inject(event);
	}

	Basalt::InputAction Action(const char* name, Basalt::KeyCode key)
	{
		Basalt::InputAction action;
		action.Name = name;
		action.Bindings.push_back(Basalt::InputBinding{ .Type = Basalt::InputBindingType::Key, .Key = key });
		return action;
	}

	// Leaves the input system as a case that only reads it would have found it.
	void ResetInput()
	{
		Input::ClearInjected();
		Input::SetActions({});
		Input::SetContentScale(glm::vec2(1.0f, 1.0f));
		Input::SetCursorMode(Basalt::CursorMode::Normal);
		Input::BeginFrame();
	}

	// Every function of 09-Scripting.md section 9.6.12, for the counting check.
	const std::vector<const char*> InputFunctions = { "IsKeyDown", "IsKeyPressed", "IsKeyReleased", "IsMouseButtonDown",
		"IsMouseButtonPressed", "IsMouseButtonReleased", "GetMousePosition", "GetMouseDelta", "GetScrollDelta", "IsGamepadConnected",
		"IsGamepadButtonDown", "IsGamepadButtonPressed", "IsGamepadButtonReleased", "GetGamepadAxis", "IsActionDown", "IsActionPressed",
		"IsActionReleased", "GetActionValue", "SetCursorMode", "GetCursorMode" };
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: input")
	{
		Basalt::Testing::TestEnvironment env;
		ScriptEngine engine;
		REQUIRE_MESSAGE(engine.BeginSession({}).IsOk(), "the session starts");

		// The four tables answer from the engine's own name tables, so a value read
		// here and a name passed there are one list.
		CHECK(Run(engine, "return tostring(Key.Space)") == "32");
		CHECK(Run(engine, "return tostring(Key.A)") == "65");
		// The two non-US keys 03-CoreSystems.md section 3.6.2 has and
		// 09-Scripting.md section 9.6.12 left out, which the spec now lists.
		CHECK(Run(engine, "return tostring(Key.World1)") == "161");
		CHECK(Run(engine, "return tostring(Key.World2)") == "162");
		CHECK(Run(engine, "return tostring(Key.Menu)") == "348");
		CHECK(Run(engine, "return tostring(Mouse.Left)") == "0");
		CHECK(Run(engine, "return tostring(Mouse.Button8)") == "7");
		// `Gamepad` holds both enumerations, and their values overlap: `A` and
		// `LeftX` are both 0.
		CHECK(Run(engine, "return tostring(Gamepad.A)") == "0");
		CHECK(Run(engine, "return tostring(Gamepad.DpadLeft)") == "14");
		CHECK(Run(engine, "return tostring(Gamepad.LeftX)") == "0");
		CHECK(Run(engine, "return tostring(Gamepad.RightTrigger)") == "5");
		// A name the engine does not have is nil, the way a value type answers a
		// constant it does not have.
		CHECK(Run(engine, "return tostring(Key.Nope)") == "nil");
		CHECK(Run(engine, "return tostring(Mouse.Nope)") == "nil");
		CHECK(Run(engine, "return tostring(Gamepad.Nope)") == "nil");
		CHECK(Run(engine, "return tostring(Key[1])") == "nil");

		// A key is a value, its name or its code, and the three edges of a frame.
		PressKey(Basalt::KeyCode::A);
		Input::BeginFrame();
		CHECK(Run(engine, "return tostring(Input.IsKeyDown(Key.A))") == "true");
		CHECK(Run(engine, "return tostring(Input.IsKeyDown(\"A\"))") == "true");
		CHECK(Run(engine, "return tostring(Input.IsKeyDown(65))") == "true");
		CHECK(Run(engine, "return tostring(Input.IsKeyPressed(Key.A))") == "true");
		CHECK(Run(engine, "return tostring(Input.IsKeyReleased(Key.A))") == "false");
		Input::BeginFrame();
		CHECK(Run(engine, "return tostring(Input.IsKeyDown(Key.A))") == "true");
		CHECK(Run(engine, "return tostring(Input.IsKeyPressed(Key.A))") == "false");
		ReleaseKey(Basalt::KeyCode::A);
		Input::BeginFrame();
		CHECK(Run(engine, "return tostring(Input.IsKeyDown(Key.A))") == "false");
		CHECK(Run(engine, "return tostring(Input.IsKeyReleased(Key.A))") == "true");
		// A press and a release inside one frame are both, and not down.
		PressKey(Basalt::KeyCode::B);
		ReleaseKey(Basalt::KeyCode::B);
		Input::BeginFrame();
		CHECK(Run(engine, "return tostring(Input.IsKeyPressed(Key.B))") == "true");
		CHECK(Run(engine, "return tostring(Input.IsKeyReleased(Key.B))") == "true");
		CHECK(Run(engine, "return tostring(Input.IsKeyDown(Key.B))") == "false");

		// The same three queries for a mouse button.
		ClickMouseButton(Basalt::MouseButton::Left, true);
		Input::BeginFrame();
		CHECK(Run(engine, "return tostring(Input.IsMouseButtonDown(Mouse.Left))") == "true");
		CHECK(Run(engine, "return tostring(Input.IsMouseButtonDown(\"Left\"))") == "true");
		CHECK(Run(engine, "return tostring(Input.IsMouseButtonPressed(Mouse.Left))") == "true");
		ClickMouseButton(Basalt::MouseButton::Left, false);
		Input::BeginFrame();
		CHECK(Run(engine, "return tostring(Input.IsMouseButtonReleased(Mouse.Left))") == "true");

		// Logical pixels: the snapshot is in framebuffer pixels and section 9.6.12
		// divides by the window content scale.
		Input::SetContentScale(glm::vec2(2.0f, 2.0f));
		Basalt::InjectedEvent move = Injected(Basalt::InjectedEvent::Kind::MouseMove);
		move.Vector = glm::vec2(200.0f, 100.0f);
		Input::Inject(move);
		Input::BeginFrame();
		// Lua 5.4 prints a float with a fractional part even when it is whole.
		CHECK(Run(engine, "return tostring(Input.GetMousePosition().x)") == "100.0");
		CHECK(Run(engine, "return tostring(Input.GetMousePosition().y)") == "50.0");
		// The delta is in the same units, and the second move of a session is the
		// first one with a delta (03-CoreSystems.md section 3.6.3).
		Basalt::InjectedEvent again = Injected(Basalt::InjectedEvent::Kind::MouseMove);
		again.Vector = glm::vec2(300.0f, 150.0f);
		Input::Inject(again);
		Input::BeginFrame();
		CHECK(Run(engine, "return tostring(Input.GetMouseDelta().x)") == "50.0");
		CHECK(Run(engine, "return tostring(Input.GetMouseDelta().y)") == "25.0");
		// A wheel tick is a tick on every display, so it carries no scale.
		Basalt::InjectedEvent scroll = Injected(Basalt::InjectedEvent::Kind::Scroll);
		scroll.Vector = glm::vec2(0.0f, 3.0f);
		Input::Inject(scroll);
		Input::BeginFrame();
		CHECK(Run(engine, "return tostring(Input.GetScrollDelta().y)") == "3.0");
		Input::SetContentScale(glm::vec2(1.0f, 1.0f));

		// A gamepad is numbered from one and stored as the slot 0-3 the engine
		// counts in.
		Basalt::InjectedEvent connect = Injected(Basalt::InjectedEvent::Kind::GamepadConnect);
		connect.Gamepad = 0;
		Input::Inject(connect);
		Basalt::InjectedEvent button = Injected(Basalt::InjectedEvent::Kind::GamepadButtonDown);
		button.Gamepad = 0;
		button.Button = Basalt::GamepadButton::A;
		Input::Inject(button);
		Basalt::InjectedEvent axis = Injected(Basalt::InjectedEvent::Kind::GamepadAxis);
		axis.Gamepad = 0;
		axis.Axis = Basalt::GamepadAxis::LeftY;
		axis.Value = 0.8f;
		Input::Inject(axis);
		Input::BeginFrame();
		CHECK(Run(engine, "return tostring(Input.IsGamepadConnected(1))") == "true");
		CHECK(Run(engine, "return tostring(Input.IsGamepadConnected(2))") == "false");
		CHECK(Run(engine, "return tostring(Input.IsGamepadButtonDown(1, Gamepad.A))") == "true");
		CHECK(Run(engine, "return tostring(Input.IsGamepadButtonPressed(1, \"A\"))") == "true");
		CHECK(Run(engine, "return tostring(Input.IsGamepadButtonDown(1, Gamepad.B))") == "false");
		// A float reaches Lua as a double, so 0.8 is 0.80000001192093 here.
		CHECK(Run(engine, "return tostring(math.abs(Input.GetGamepadAxis(1, Gamepad.LeftY) - 0.8) < 1e-6)") == "true");
		Basalt::InjectedEvent disconnect = Injected(Basalt::InjectedEvent::Kind::GamepadDisconnect);
		disconnect.Gamepad = 0;
		Input::Inject(disconnect);
		Input::BeginFrame();

		// An action is whatever the project's input settings bound.
		Input::SetActions({ Action("Jump", Basalt::KeyCode::Space) });
		PressKey(Basalt::KeyCode::Space);
		Input::BeginFrame();
		CHECK(Run(engine, "return tostring(Input.IsActionDown(\"Jump\"))") == "true");
		CHECK(Run(engine, "return tostring(Input.IsActionPressed(\"Jump\"))") == "true");
		// A button binding gives 0 or 1 (section 9.6.12).
		CHECK(Run(engine, "return tostring(Input.GetActionValue(\"Jump\"))") == "1.0");
		ReleaseKey(Basalt::KeyCode::Space);
		Input::BeginFrame();
		CHECK(Run(engine, "return tostring(Input.IsActionReleased(\"Jump\"))") == "true");
		CHECK(Run(engine, "return tostring(Input.GetActionValue(\"Jump\"))") == "0.0");

		// The cursor mode. There is no window in a unit test, so the request is
		// remembered and answered rather than raised (13-Testing.md, `Input.test.lua`).
		CHECK(Run(engine, "return Input.GetCursorMode()") == "Normal");
		CHECK(Run(engine, "Input.SetCursorMode(\"Locked\")\nreturn Input.GetCursorMode()") == "Locked");
		CHECK_MESSAGE(Input::GetCursorMode() == Basalt::CursorMode::Locked, "the mode reached the input system");
		CHECK(Run(engine, "Input.SetCursorMode(\"Hidden\")\nreturn Input.GetCursorMode()") == "Hidden");

		// Section 9.6.12's raises: an unknown name, an argument of the wrong kind, a
		// name from the neighbouring namespace and a gamepad that is not there.
		CHECK(Run(engine, "Input.IsKeyDown(\"Foo\")") == "<raised> Input.IsKeyDown: unknown key 'Foo'");
		CHECK(Run(engine, "Input.IsKeyDown({})") == "<raised> Input.IsKeyDown: expects a key, got table");
		CHECK(Run(engine, "Input.IsKeyDown(1.5)") == "<raised> Input.IsKeyDown: a key is a whole number, got 1.5");
		CHECK(Run(engine, "Input.IsGamepadButtonDown(1, \"LeftX\")") ==
			"<raised> Input.IsGamepadButtonDown: 'LeftX' is a gamepad axis, not a gamepad button");
		CHECK(
			Run(engine, "Input.GetGamepadAxis(1, \"A\")") == "<raised> Input.GetGamepadAxis: 'A' is a gamepad button, not a gamepad axis");
		CHECK(Run(engine, "Input.IsGamepadConnected(0)") == "<raised> Input.IsGamepadConnected: gamepads are numbered 1-4, got 0");
		CHECK(Run(engine, "Input.IsGamepadConnected(5)") == "<raised> Input.IsGamepadConnected: gamepads are numbered 1-4, got 5");
		CHECK(Run(engine, "Input.IsActionDown(\"Nope\")") == "<raised> Input.IsActionDown: unknown action 'Nope'");
		CHECK(Run(engine, "Input.IsActionDown(1)") == "<raised> Input.IsActionDown: expects an action name, got number");
		CHECK(Run(engine, "Input.SetCursorMode(\"Sideways\")") == "<raised> Input.SetCursorMode: unknown cursor mode 'Sideways'");
		ResetInput();

		// One call of every function, counted through the instrumented closure.
		Basalt::Scripting::ScriptApiRegistry& api = engine.GetApiRegistry();
		const bool wasCounting = api.IsCoverageEnabled();
		api.SetCoverageEnabled(true);
		api.ResetCounts();
		Input::SetActions({ Action("Sprint", Basalt::KeyCode::LeftShift) });
		PressKey(Basalt::KeyCode::C);
		Input::BeginFrame();
		CHECK(Run(engine, "Input.IsKeyDown(Key.C)\nInput.IsKeyPressed(Key.C)\nInput.IsKeyReleased(Key.C)\nreturn 'ok'") == "ok");
		ClickMouseButton(Basalt::MouseButton::Middle, true);
		Input::BeginFrame();
		CHECK(Run(engine,
				  "Input.IsMouseButtonDown(Mouse.Middle)\nInput.IsMouseButtonPressed(Mouse.Middle)\n"
				  "Input.IsMouseButtonReleased(Mouse.Middle)\nreturn 'ok'") == "ok");
		CHECK(Run(engine, "Input.GetMousePosition()\nInput.GetMouseDelta()\nInput.GetScrollDelta()\nreturn 'ok'") == "ok");
		CHECK(Run(engine,
				  "Input.IsGamepadConnected(1)\nInput.IsGamepadButtonDown(1, Gamepad.A)\n"
				  "Input.IsGamepadButtonPressed(1, Gamepad.A)\nInput.IsGamepadButtonReleased(1, Gamepad.A)\n"
				  "Input.GetGamepadAxis(1, Gamepad.LeftX)\nreturn 'ok'") == "ok");
		CHECK(Run(engine,
				  "Input.IsActionDown(\"Sprint\")\nInput.IsActionPressed(\"Sprint\")\n"
				  "Input.IsActionReleased(\"Sprint\")\nInput.GetActionValue(\"Sprint\")\nreturn 'ok'") == "ok");
		CHECK(Run(engine, "Input.SetCursorMode(\"Normal\")\nInput.GetCursorMode()\nreturn 'ok'") == "ok");
		{
			std::string offenders = Uncounted(engine, InputFunctions);
			CHECK_MESSAGE(offenders == std::string(), offenders);
		}
		api.SetCoverageEnabled(wasCounting);
		ResetInput();
	}
}
