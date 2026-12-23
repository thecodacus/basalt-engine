// Input tests, docs/design/13-Testing.md section 13.3.2 (Core table):
// 'Core: input pressed and released edges', 'Core: injected input equals
// real input' and 'Core: input actions map keys buttons and axes'. The
// input enumeration name conversions of 03 section 3.6.2 are covered at
// the bottom of this file.
//
// The input system is process-global, so every test case leaves the state
// it touched clean (keys released, injected gamepads disconnected, no
// pending injection) and uses keys no other case relies on.

#include "Basalt/Core/Input.h"

#include "Basalt/Core/Events/InputEvents.h"

#include <doctest.h>

#include <functional>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using Basalt::Input;

// Builds one injected event of the given kind.
static Basalt::InjectedEvent MakeInjected(Basalt::InjectedEvent::Kind kind)
{
	Basalt::InjectedEvent event;
	event.Type = kind;
	return event;
}

// The event sequences of 'Core: injected input equals real input'. One
// mouse-move position keeps the movement-sum baseline of the second run
// identical to the first (the first move of a session reports no delta,
// 03 section 3.6.3).
static void FeedRunAsWindowEvents()
{
	const Basalt::KeyPressedEvent keyPressed(Basalt::KeyCode::W, false, Basalt::KeyModifiers::None);
	Input::OnEvent(keyPressed);
	const Basalt::KeyReleasedEvent keyReleased(Basalt::KeyCode::W, Basalt::KeyModifiers::None);
	Input::OnEvent(keyReleased);

	const Basalt::MouseButtonPressedEvent mousePressed(Basalt::MouseButton::Left, Basalt::KeyModifiers::None);
	Input::OnEvent(mousePressed);
	const Basalt::MouseMovedEvent mouseMoved(100.0f, 200.0f);
	Input::OnEvent(mouseMoved);
	const Basalt::MouseButtonReleasedEvent mouseReleased(Basalt::MouseButton::Left, Basalt::KeyModifiers::None);
	Input::OnEvent(mouseReleased);

	const Basalt::MouseScrolledEvent scrolled(0.0f, 1.0f);
	Input::OnEvent(scrolled);
}

static void FeedGamepadEvents()
{
	Basalt::InjectedEvent connect = MakeInjected(Basalt::InjectedEvent::Kind::GamepadConnect);
	connect.Gamepad = 0;
	Input::Inject(connect);

	Basalt::InjectedEvent buttonDown = MakeInjected(Basalt::InjectedEvent::Kind::GamepadButtonDown);
	buttonDown.Gamepad = 0;
	buttonDown.Button = Basalt::GamepadButton::A;
	Input::Inject(buttonDown);

	Basalt::InjectedEvent axis = MakeInjected(Basalt::InjectedEvent::Kind::GamepadAxis);
	axis.Gamepad = 0;
	axis.Axis = Basalt::GamepadAxis::LeftX;
	axis.Value = -0.7f;
	Input::Inject(axis);

	// End everything released so both runs finish in the same state.
	Basalt::InjectedEvent buttonUp = MakeInjected(Basalt::InjectedEvent::Kind::GamepadButtonUp);
	buttonUp.Gamepad = 0;
	buttonUp.Button = Basalt::GamepadButton::A;
	Input::Inject(buttonUp);

	Basalt::InjectedEvent axisZero = MakeInjected(Basalt::InjectedEvent::Kind::GamepadAxis);
	axisZero.Gamepad = 0;
	axisZero.Axis = Basalt::GamepadAxis::LeftX;
	axisZero.Value = 0.0f;
	Input::Inject(axisZero);

	Basalt::InjectedEvent disconnect = MakeInjected(Basalt::InjectedEvent::Kind::GamepadDisconnect);
	disconnect.Gamepad = 0;
	Input::Inject(disconnect);
}

static void FeedRunFullyInjected()
{
	Basalt::InjectedEvent keyDown = MakeInjected(Basalt::InjectedEvent::Kind::KeyDown);
	keyDown.Key = Basalt::KeyCode::W;
	Input::Inject(keyDown);
	Basalt::InjectedEvent keyUp = MakeInjected(Basalt::InjectedEvent::Kind::KeyUp);
	keyUp.Key = Basalt::KeyCode::W;
	Input::Inject(keyUp);

	Basalt::InjectedEvent mouseDown = MakeInjected(Basalt::InjectedEvent::Kind::MouseDown);
	mouseDown.Mouse = Basalt::MouseButton::Left;
	Input::Inject(mouseDown);
	Basalt::InjectedEvent mouseMove = MakeInjected(Basalt::InjectedEvent::Kind::MouseMove);
	mouseMove.Vector = glm::vec2(100.0f, 200.0f);
	Input::Inject(mouseMove);
	Basalt::InjectedEvent mouseUp = MakeInjected(Basalt::InjectedEvent::Kind::MouseUp);
	mouseUp.Mouse = Basalt::MouseButton::Left;
	Input::Inject(mouseUp);

	Basalt::InjectedEvent scroll = MakeInjected(Basalt::InjectedEvent::Kind::Scroll);
	scroll.Vector = glm::vec2(0.0f, 1.0f);
	Input::Inject(scroll);

	FeedGamepadEvents();
}

TEST_SUITE("Unit")
{
	TEST_CASE("Core: input pressed and released edges")
	{
		// A key held during frames 1-3; input snapshots are taken for
		// frames 1-4. "pressed" is true only on frame 1; "down" on frames
		// 1-3; "released" only on frame 4 (13 section 13.3.2, Core table).
		Input::ClearInjected();

		Basalt::InjectedEvent keyDown = MakeInjected(Basalt::InjectedEvent::Kind::KeyDown);
		keyDown.Key = Basalt::KeyCode::A;
		Input::Inject(keyDown);

		Input::BeginFrame(); // frame 1
		CHECK(Basalt::Input::IsKeyPressed(Basalt::KeyCode::A));
		CHECK(Basalt::Input::IsKeyDown(Basalt::KeyCode::A));
		CHECK_FALSE(Basalt::Input::IsKeyReleased(Basalt::KeyCode::A));

		Input::BeginFrame(); // frame 2
		CHECK_FALSE(Basalt::Input::IsKeyPressed(Basalt::KeyCode::A));
		CHECK(Basalt::Input::IsKeyDown(Basalt::KeyCode::A));
		CHECK_FALSE(Basalt::Input::IsKeyReleased(Basalt::KeyCode::A));

		Input::BeginFrame(); // frame 3
		CHECK_FALSE(Basalt::Input::IsKeyPressed(Basalt::KeyCode::A));
		CHECK(Basalt::Input::IsKeyDown(Basalt::KeyCode::A));
		CHECK_FALSE(Basalt::Input::IsKeyReleased(Basalt::KeyCode::A));

		Basalt::InjectedEvent keyUp = MakeInjected(Basalt::InjectedEvent::Kind::KeyUp);
		keyUp.Key = Basalt::KeyCode::A;
		Input::Inject(keyUp);

		Input::BeginFrame(); // frame 4
		CHECK_FALSE(Basalt::Input::IsKeyPressed(Basalt::KeyCode::A));
		CHECK_FALSE(Basalt::Input::IsKeyDown(Basalt::KeyCode::A));
		CHECK(Basalt::Input::IsKeyReleased(Basalt::KeyCode::A));

		// A key pressed and released within one frame reports pressed and
		// released for that frame and is not down (03 section 3.6.3).
		Input::Inject(keyDown);
		Input::Inject(keyUp);
		Input::BeginFrame();
		CHECK(Basalt::Input::IsKeyPressed(Basalt::KeyCode::A));
		CHECK(Basalt::Input::IsKeyReleased(Basalt::KeyCode::A));
		CHECK_FALSE(Basalt::Input::IsKeyDown(Basalt::KeyCode::A));

		Input::ClearInjected();
		Input::BeginFrame();
	}

	TEST_CASE("Core: injected input equals real input")
	{
		// The same sequence of key, mouse and gamepad events, fed once as
		// window events and once through input injection; the resulting
		// input snapshots are identical (13 section 13.3.2, Core table).
		// Real gamepads do not exist in tests, so the gamepad part of the
		// sequence goes through injection in both runs; the key, mouse and
		// scroll parts differ (window events vs injection).
		Input::ClearInjected();

		// KeyTyped feeds the frame's typed text. Injection has no typed-text
		// kind (03 section 3.6.5), so this is checked on its own and kept
		// out of the two-run comparison below.
		const Basalt::KeyTypedEvent typed(static_cast<char32_t>(U'H'));
		Input::OnEvent(typed);
		Input::BeginFrame();
		CHECK(Basalt::Input::GetState().TypedText == std::u32string(U"H"));
		Input::BeginFrame(); // typed text is per-frame; the next frame clears it

		// Run 1: keys, mouse and scroll as window events; the gamepad
		// through injection (the only path for gamepads).
		FeedRunAsWindowEvents();
		FeedGamepadEvents();
		Input::BeginFrame();
		const Basalt::InputState windowRun = Basalt::Input::GetState();

		// Run 2: the same sequence fully injected.
		FeedRunFullyInjected();
		Input::BeginFrame();
		const Basalt::InputState injectedRun = Basalt::Input::GetState();

		// The snapshots are identical.
		CHECK(windowRun.KeysDown == injectedRun.KeysDown);
		CHECK(windowRun.KeysPressedThisFrame == injectedRun.KeysPressedThisFrame);
		CHECK(windowRun.KeysReleasedThisFrame == injectedRun.KeysReleasedThisFrame);
		CHECK(windowRun.MouseDown == injectedRun.MouseDown);
		CHECK(windowRun.MousePressedThisFrame == injectedRun.MousePressedThisFrame);
		CHECK(windowRun.MouseReleasedThisFrame == injectedRun.MouseReleasedThisFrame);
		CHECK(windowRun.MousePosition == injectedRun.MousePosition);
		CHECK(windowRun.MouseDelta == injectedRun.MouseDelta);
		CHECK(windowRun.ScrollDelta == injectedRun.ScrollDelta);
		CHECK(windowRun.TypedText == injectedRun.TypedText);
		CHECK(windowRun.GamepadPressedThisFrame == injectedRun.GamepadPressedThisFrame);
		CHECK(windowRun.GamepadReleasedThisFrame == injectedRun.GamepadReleasedThisFrame);
		for (size_t slot = 0; slot < Basalt::MaxGamepads; ++slot)
		{
			CHECK(windowRun.Gamepads[slot].Connected == injectedRun.Gamepads[slot].Connected);
			CHECK(windowRun.Gamepads[slot].Buttons == injectedRun.Gamepads[slot].Buttons);
			CHECK(windowRun.Gamepads[slot].Axes == injectedRun.Gamepads[slot].Axes);
		}

		// Sanity: the sequence really produced what it should.
		CHECK(windowRun.MousePosition == glm::vec2(100.0f, 200.0f));
		CHECK(windowRun.ScrollDelta == glm::vec2(0.0f, 1.0f));
		CHECK(windowRun.KeysPressedThisFrame.test(static_cast<size_t>(Basalt::KeyCode::W)));
		CHECK(windowRun.KeysReleasedThisFrame.test(static_cast<size_t>(Basalt::KeyCode::W)));
		CHECK_FALSE(windowRun.KeysDown.test(static_cast<size_t>(Basalt::KeyCode::W)));

		Input::ClearInjected();
		Input::BeginFrame();
	}

	TEST_CASE("Core: input actions map keys buttons and axes")
	{
		// An action bound to Left and to gamepad axis LeftX < -0.5; each
		// binding is triggered separately and the axis is moved inside and
		// outside the 0.15 dead zone. Either binding triggers the action;
		// the action value stays in [0, 1] and reads 0 when the axis does
		// not reach the threshold (13 section 13.3.2, Core table).
		Input::ClearInjected();

		Basalt::InputAction moveLeft;
		moveLeft.Name = "MoveLeft";
		Basalt::InputBinding keyBinding;
		keyBinding.Type = Basalt::InputBindingType::Key;
		keyBinding.Key = Basalt::KeyCode::Left;
		Basalt::InputBinding axisBinding;
		axisBinding.Type = Basalt::InputBindingType::GamepadAxis;
		axisBinding.Axis = Basalt::GamepadAxis::LeftX;
		axisBinding.Threshold = -0.5f;
		moveLeft.Bindings = { keyBinding, axisBinding };
		Input::SetActions({ moveLeft });

		CHECK(Basalt::Input::HasAction("MoveLeft"));
		CHECK_FALSE(Basalt::Input::HasAction("Nonexistent"));

		// The key binding triggers the action on its own.
		Basalt::InjectedEvent keyDown = MakeInjected(Basalt::InjectedEvent::Kind::KeyDown);
		keyDown.Key = Basalt::KeyCode::Left;
		Input::Inject(keyDown);
		Input::BeginFrame();
		CHECK(Basalt::Input::IsActionDown("MoveLeft"));
		CHECK(Basalt::Input::GetActionValue("MoveLeft") == doctest::Approx(1.0f));

		Basalt::InjectedEvent keyUp = MakeInjected(Basalt::InjectedEvent::Kind::KeyUp);
		keyUp.Key = Basalt::KeyCode::Left;
		Input::Inject(keyUp);
		Input::BeginFrame();
		CHECK_FALSE(Basalt::Input::IsActionDown("MoveLeft"));
		CHECK(Basalt::Input::GetActionValue("MoveLeft") == doctest::Approx(0.0f));

		// The axis binding triggers the action on its own. Injected axis
		// values are applied as is: they are treated as already dead-zoned
		// (03 section 3.6.5).
		Basalt::InjectedEvent connect = MakeInjected(Basalt::InjectedEvent::Kind::GamepadConnect);
		connect.Gamepad = 0;
		Input::Inject(connect);
		Basalt::InjectedEvent axisOutside = MakeInjected(Basalt::InjectedEvent::Kind::GamepadAxis);
		axisOutside.Gamepad = 0;
		axisOutside.Axis = Basalt::GamepadAxis::LeftX;
		axisOutside.Value = -0.7f;
		Input::Inject(axisOutside);
		Input::BeginFrame();

		CHECK(Basalt::Input::IsGamepadConnected(0));
		CHECK(Basalt::Input::GetGamepadAxis(0, Basalt::GamepadAxis::LeftX) == doctest::Approx(-0.7f));
		CHECK(Basalt::Input::IsActionDown("MoveLeft"));
		CHECK(Basalt::Input::GetActionValue("MoveLeft") == doctest::Approx(0.7f));
		CHECK(Basalt::Input::GetActionValue("MoveLeft") <= 1.0f);

		// Inside the dead zone: the injected value still reads as injected
		// (as is), but it does not reach the -0.5 threshold, so the action
		// is not down and its value reads 0.
		Basalt::InjectedEvent axisInside = MakeInjected(Basalt::InjectedEvent::Kind::GamepadAxis);
		axisInside.Gamepad = 0;
		axisInside.Axis = Basalt::GamepadAxis::LeftX;
		axisInside.Value = -0.1f; // inside the 0.15 stick dead zone
		Input::Inject(axisInside);
		Input::BeginFrame();

		CHECK_FALSE(Basalt::Input::IsActionDown("MoveLeft"));
		CHECK(Basalt::Input::GetActionValue("MoveLeft") == doctest::Approx(0.0f));

		// An injected action holds Down for its frames and then reports the
		// release (03 section 3.6.3).
		Input::InjectAction("MoveLeft", 0.5f, 2);
		Input::BeginFrame();
		CHECK(Basalt::Input::IsActionDown("MoveLeft"));
		CHECK(Basalt::Input::GetActionValue("MoveLeft") == doctest::Approx(0.5f));
		Input::BeginFrame();
		CHECK(Basalt::Input::IsActionDown("MoveLeft"));
		Input::BeginFrame();
		CHECK_FALSE(Basalt::Input::IsActionDown("MoveLeft"));
		CHECK(Basalt::Input::IsActionReleased("MoveLeft"));

		// Clean up: disconnect the injected gamepad and drop everything.
		Basalt::InjectedEvent disconnect = MakeInjected(Basalt::InjectedEvent::Kind::GamepadDisconnect);
		disconnect.Gamepad = 0;
		Input::Inject(disconnect);
		Input::BeginFrame(); // apply the disconnect before dropping injections
		Input::ClearInjected();
		Input::SetActions({});
		Input::BeginFrame();
	}

	TEST_CASE("Core: an injected action reports its press and its release")
	{
		// 03 section 3.6.3: an injected action is Down with its value for `frames`
		// frames and the frame after the last reports the release. The press is an
		// edge like any other, so a game that tests IsActionPressed sees it on the
		// first of those frames and not on the ones after.
		Basalt::Input::ClearInjected();
		// The game does not have focus: the injection must still apply, which is the
		// point of 03 section 3.6.3 (agent tests work regardless of focus).
		Basalt::Input::SetViewport(glm::vec2(0.0f), glm::vec2(1280.0f, 720.0f), false);

		Basalt::InputAction fire;
		fire.Name = "Fire";
		Basalt::InputBinding keyBinding;
		keyBinding.Type = Basalt::InputBindingType::Key;
		keyBinding.Key = Basalt::KeyCode::Space;
		fire.Bindings = { keyBinding };
		Basalt::Input::SetActions({ fire });

		// A frame with nothing injected, so the press below is an edge and not a
		// continuation of a previous frame.
		Basalt::Input::BeginFrame();
		CHECK_FALSE(Basalt::Input::IsActionDown("Fire"));
		CHECK_FALSE(Basalt::Input::IsActionPressed("Fire"));

		Basalt::Input::InjectAction("Fire", 1.0f, 3);
		Basalt::Input::BeginFrame();
		CHECK(Basalt::Input::IsActionDown("Fire"));
		CHECK_MESSAGE(Basalt::Input::IsActionPressed("Fire"), "the first frame of an injection is a press");
		CHECK(Basalt::Input::GetActionValue("Fire") == doctest::Approx(1.0f));

		// Held: still down, no longer a press.
		Basalt::Input::BeginFrame();
		CHECK(Basalt::Input::IsActionDown("Fire"));
		CHECK_FALSE(Basalt::Input::IsActionPressed("Fire"));
		Basalt::Input::BeginFrame();
		CHECK(Basalt::Input::IsActionDown("Fire"));

		// The frame after the last one reports the release, once.
		Basalt::Input::BeginFrame();
		CHECK_FALSE(Basalt::Input::IsActionDown("Fire"));
		CHECK_MESSAGE(Basalt::Input::IsActionReleased("Fire"), "the frame after the last is the release");
		CHECK(Basalt::Input::GetActionValue("Fire") == doctest::Approx(0.0f));

		Basalt::Input::ClearInjected();
		Basalt::Input::SetActions({});
		Basalt::Input::BeginFrame();
	}

	TEST_CASE("Core: input focus gating and injected gamepad edges")
	{
		// Focus gating (03 section 3.6.3): while the game has no focus the
		// queries hide input the user sent — the snapshot itself stays faithful —
		// and everything an agent injected still applies, so agent tests work
		// regardless of focus. Also covers the injected gamepad button edges and
		// the unknown-action and clamp rules.
		Input::ClearInjected();

		Basalt::InputAction jump;
		jump.Name = "Jump";
		Basalt::InputBinding jumpKey;
		jumpKey.Type = Basalt::InputBindingType::Key;
		jumpKey.Key = Basalt::KeyCode::Space;
		jump.Bindings = { jumpKey };
		Input::SetActions({ jump });

		// A key the user pressed arrives as an ordinary event, which is how the
		// window feeds it in.
		Input::OnEvent(Basalt::KeyPressedEvent(Basalt::KeyCode::W, false, {}));
		Basalt::InjectedEvent spaceDown = MakeInjected(Basalt::InjectedEvent::Kind::KeyDown);
		spaceDown.Key = Basalt::KeyCode::Space;
		Input::Inject(spaceDown);
		Input::SetViewport(glm::vec2(0.0f), glm::vec2(1280.0f, 720.0f), false);
		Input::BeginFrame();

		// The snapshot is faithful...
		CHECK(Basalt::Input::GetState().KeysDown.test(static_cast<size_t>(Basalt::KeyCode::Space)));
		// ...the user's key is hidden while unfocused...
		CHECK_FALSE(Input::IsKeyDown(Basalt::KeyCode::W));
		CHECK_FALSE(Input::IsKeyPressed(Basalt::KeyCode::W));
		CHECK(Input::GetMousePosition() == glm::vec2(0.0f));
		CHECK(Input::GetMouseDelta() == glm::vec2(0.0f));
		// ...and the agent's key is not: an agent test has no window to focus.
		CHECK(Input::IsKeyDown(Basalt::KeyCode::Space));
		CHECK(Input::IsKeyPressed(Basalt::KeyCode::Space));
		CHECK(Input::IsActionDown("Jump"));

		// Injected actions still apply; the value is clamped to [0, 1].
		Input::InjectAction("Jump", 2.0f, 1);
		Input::BeginFrame();
		CHECK(Input::IsActionDown("Jump"));
		CHECK(Input::GetActionValue("Jump") == doctest::Approx(1.0f));

		// Focused again: the user's key reads now, and so does the injected
		// action, whose key binding holds it.
		Input::SetViewport(glm::vec2(0.0f), glm::vec2(1280.0f, 720.0f), true);
		Input::BeginFrame();
		CHECK(Input::IsKeyDown(Basalt::KeyCode::W));
		CHECK(Input::IsKeyDown(Basalt::KeyCode::Space));
		CHECK(Input::IsActionDown("Jump"));
		CHECK(Input::GetActionValue("Jump") == doctest::Approx(1.0f));

		// Injected gamepad button edges are against the previous snapshot.
		Basalt::InjectedEvent connect = MakeInjected(Basalt::InjectedEvent::Kind::GamepadConnect);
		connect.Gamepad = 1;
		Input::Inject(connect);
		Basalt::InjectedEvent buttonDown = MakeInjected(Basalt::InjectedEvent::Kind::GamepadButtonDown);
		buttonDown.Gamepad = 1;
		buttonDown.Button = Basalt::GamepadButton::A;
		Input::Inject(buttonDown);
		Input::BeginFrame();
		CHECK(Input::IsGamepadConnected(1));
		CHECK(Input::IsGamepadButtonDown(1, Basalt::GamepadButton::A));
		CHECK(Input::IsGamepadButtonPressed(1, Basalt::GamepadButton::A));
		Input::BeginFrame();
		CHECK_FALSE(Input::IsGamepadButtonPressed(1, Basalt::GamepadButton::A));
		CHECK(Input::IsGamepadButtonDown(1, Basalt::GamepadButton::A));
		Basalt::InjectedEvent buttonUp = MakeInjected(Basalt::InjectedEvent::Kind::GamepadButtonUp);
		buttonUp.Gamepad = 1;
		buttonUp.Button = Basalt::GamepadButton::A;
		Input::Inject(buttonUp);
		Input::BeginFrame();
		CHECK_FALSE(Input::IsGamepadButtonDown(1, Basalt::GamepadButton::A));
		CHECK(Input::IsGamepadButtonReleased(1, Basalt::GamepadButton::A));

		// An unknown action: HasAction never logs; the other queries return
		// false/0 (and warn once per name per session).
		CHECK_FALSE(Input::HasAction("NonexistentAction"));
		CHECK_FALSE(Input::IsActionDown("NonexistentAction"));
		CHECK(Input::GetActionValue("NonexistentAction") == doctest::Approx(0.0f));

		// Clean up: release the keys, disconnect the gamepad, drop everything.
		Input::OnEvent(Basalt::KeyReleasedEvent(Basalt::KeyCode::W, {}));
		Basalt::InjectedEvent spaceUp = MakeInjected(Basalt::InjectedEvent::Kind::KeyUp);
		spaceUp.Key = Basalt::KeyCode::Space;
		Input::Inject(spaceUp);
		Basalt::InjectedEvent disconnect = MakeInjected(Basalt::InjectedEvent::Kind::GamepadDisconnect);
		disconnect.Gamepad = 1;
		Input::Inject(disconnect);
		Input::BeginFrame();
		Input::ClearInjected();
		Input::SetActions({});
		Input::BeginFrame();
	}
}

TEST_SUITE("Unit")
{
	TEST_CASE("Core: input enumeration names round-trip")
	{
		// KeyCode (03 section 3.6.2): a representative set across the
		// groups, plus case sensitivity.
		CHECK(Basalt::KeyCodeToString(Basalt::KeyCode::Space) == "Space");
		CHECK(Basalt::KeyCodeToString(Basalt::KeyCode::A) == "A");
		CHECK(Basalt::KeyCodeToString(Basalt::KeyCode::Z) == "Z");
		CHECK(Basalt::KeyCodeToString(Basalt::KeyCode::D0) == "D0");
		CHECK(Basalt::KeyCodeToString(Basalt::KeyCode::D9) == "D9");
		CHECK(Basalt::KeyCodeToString(Basalt::KeyCode::F1) == "F1");
		CHECK(Basalt::KeyCodeToString(Basalt::KeyCode::F25) == "F25");
		CHECK(Basalt::KeyCodeToString(Basalt::KeyCode::KP0) == "KP0");
		CHECK(Basalt::KeyCodeToString(Basalt::KeyCode::KPEnter) == "KPEnter");
		CHECK(Basalt::KeyCodeToString(Basalt::KeyCode::LeftShift) == "LeftShift");
		CHECK(Basalt::KeyCodeToString(Basalt::KeyCode::Menu) == "Menu");
		CHECK(Basalt::KeyCodeToString(Basalt::KeyCode::GraveAccent) == "GraveAccent");

		CHECK(Basalt::KeyCodeFromString("Space") == Basalt::KeyCode::Space);
		CHECK(Basalt::KeyCodeFromString("A") == Basalt::KeyCode::A);
		CHECK(Basalt::KeyCodeFromString("D0") == Basalt::KeyCode::D0);
		CHECK(Basalt::KeyCodeFromString("F25") == Basalt::KeyCode::F25);
		CHECK(Basalt::KeyCodeFromString("KPEnter") == Basalt::KeyCode::KPEnter);
		CHECK(Basalt::KeyCodeFromString("Menu") == Basalt::KeyCode::Menu);

		// Case-sensitive exact match: "a" and unknown names fail.
		CHECK_FALSE(Basalt::KeyCodeFromString("a").has_value());
		CHECK_FALSE(Basalt::KeyCodeFromString("Nope").has_value());

		// MouseButton, GamepadButton and GamepadAxis: every enumerator
		// round-trips (03 section 3.6.2).
		for (uint32_t value = 0; value < Basalt::MouseButtonCount; ++value)
		{
			const auto button = static_cast<Basalt::MouseButton>(value);
			const std::string name(Basalt::MouseButtonToString(button));
			CHECK(Basalt::MouseButtonFromString(name) == button);
		}
		for (uint32_t value = 0; value < Basalt::GamepadButtonCount; ++value)
		{
			const auto button = static_cast<Basalt::GamepadButton>(value);
			const std::string name(Basalt::GamepadButtonToString(button));
			CHECK(Basalt::GamepadButtonFromString(name) == button);
		}
		for (uint32_t value = 0; value < Basalt::GamepadAxisCount; ++value)
		{
			const auto axis = static_cast<Basalt::GamepadAxis>(value);
			const std::string name(Basalt::GamepadAxisToString(axis));
			CHECK(Basalt::GamepadAxisFromString(name) == axis);
		}
		CHECK_FALSE(Basalt::MouseButtonFromString("Nope").has_value());
		CHECK_FALSE(Basalt::GamepadButtonFromString("nope").has_value());
		CHECK_FALSE(Basalt::GamepadAxisFromString("Nope").has_value());
	}

	TEST_CASE("Core: the input name lists are the conversions' own names")
	{
		// Section 10.3.7's binding editor offers these names in its combos, so a name it
		// can write has to be one section 3.6.4's decoder reads -- and a list that repeated
		// a name would offer the same binding twice.
		struct Case
		{
			const char* What;
			std::span<const std::string_view> Names;
			std::function<bool(std::string_view)> Decodes;
			std::function<std::string(std::string_view)> ToName;
		};

		const std::vector<Case> cases = {
			{ "KeyCode",       Basalt::AllKeyCodeNames(),       [](const std::string_view name) { return Basalt::KeyCodeFromString(name).has_value(); },
             [](const std::string_view name)
				{
					const std::optional key = Basalt::KeyCodeFromString(name);
					return key.has_value() ? std::string(Basalt::KeyCodeToString(*key)) : std::string{};
				} },
			{ "MouseButton",   Basalt::AllMouseButtonNames(),
             [](const std::string_view name) { return Basalt::MouseButtonFromString(name).has_value(); },
             [](const std::string_view name)
				{
					const std::optional button = Basalt::MouseButtonFromString(name);
					return button.has_value() ? std::string(Basalt::MouseButtonToString(*button)) : std::string{};
				} },
			{ "GamepadButton", Basalt::AllGamepadButtonNames(),
             [](const std::string_view name) { return Basalt::GamepadButtonFromString(name).has_value(); },
             [](const std::string_view name)
				{
					const std::optional button = Basalt::GamepadButtonFromString(name);
					return button.has_value() ? std::string(Basalt::GamepadButtonToString(*button)) : std::string{};
				} },
			{ "GamepadAxis",   Basalt::AllGamepadAxisNames(),
             [](const std::string_view name) { return Basalt::GamepadAxisFromString(name).has_value(); },
             [](const std::string_view name)
				{
					const std::optional axis = Basalt::GamepadAxisFromString(name);
					return axis.has_value() ? std::string(Basalt::GamepadAxisToString(*axis)) : std::string{};
				} },
		};

		for (const Case& entry : cases)
		{
			std::set<std::string_view> seen;
			for (const std::string_view name : entry.Names)
			{
				MESSAGE(entry.What, " name", name);
				CHECK_MESSAGE(entry.Decodes(name), "the list offers a name the decoder reads");
				CHECK_MESSAGE(entry.ToName(name) == std::string(name), "and the name is the one the conversion gives back");
				CHECK_MESSAGE(seen.insert(name).second, "no name is offered twice");
			}
			CHECK_MESSAGE(!entry.Names.empty(), "the list is not empty");
		}

		// Section 3.6.4's Key list runs A-Z, D0-D9, the punctuation, F1-F25 and KP0-KP9,
		// so a list of a dozen names would be the wrong table.
		CHECK(Basalt::AllKeyCodeNames().size() > 80);
		CHECK(Basalt::AllMouseButtonNames().size() >= 7);
	}
}
