// Input, docs/design/03-CoreSystems.md section 3.6.3.
//
// Input is all static and main thread only. Window events feed the
// internal collector during PollEvents (Application::OnEvent forwards
// them); gamepads are polled with glfwGetGamepadState in BeginFrame. The
// snapshot rules, focus gating, actions and injection are specified in
// 03 section 3.6.3; injection (section 3.6.5) is how RPC and tests drive
// the input system.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Events/Event.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Core/Window.h"

#include <glm/glm.hpp>

#include <array>
#include <bitset>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt
{
	// The state of one gamepad slot (03 section 3.6.3).
	struct GamepadState
	{
		bool Connected = false;
		// GLFW gamepad name, or "Injected Gamepad <slot>".
		std::string Name;
		// Down state.
		std::array<bool, GamepadButtonCount> Buttons = {};
		// After dead zones (03 section 3.6.2).
		std::array<float, GamepadAxisCount> Axes = {};
	};

	// One snapshot per frame (03 section 3.6.3).
	struct InputState
	{
		// State at the end of the frame's events.
		std::bitset<KeyCodeCount> KeysDown;
		// At least one press (release) event since the previous snapshot,
		// including taps shorter than a frame.
		std::bitset<KeyCodeCount> KeysPressedThisFrame;
		std::bitset<KeyCodeCount> KeysReleasedThisFrame;

		std::array<bool, MouseButtonCount> MouseDown = {};
		std::array<bool, MouseButtonCount> MousePressedThisFrame = {};
		std::array<bool, MouseButtonCount> MouseReleasedThisFrame = {};

		// Framebuffer pixels relative to the active input viewport's
		// top-left; the delta and scroll sums are in the same units (wheel
		// lines for scroll).
		glm::vec2 MousePosition = glm::vec2(0.0f);
		glm::vec2 MouseDelta = glm::vec2(0.0f);
		glm::vec2 ScrollDelta = glm::vec2(0.0f);

		std::array<GamepadState, MaxGamepads> Gamepads;
		// Edges against the previous snapshot.
		std::array<std::array<bool, GamepadButtonCount>, MaxGamepads> GamepadPressedThisFrame = {};
		std::array<std::array<bool, GamepadButtonCount>, MaxGamepads> GamepadReleasedThisFrame = {};

		// KeyTyped codepoints this frame, in order.
		std::u32string TypedText;
	};

	// The binding kinds (03 section 3.6.3).
	enum class InputBindingType : uint8_t
	{
		Key = 0,
		MouseButton,
		GamepadButton,
		GamepadAxis,
	};

	// One action binding; only the field matching Type is used (03 section
	// 3.6.3).
	struct InputBinding
	{
		InputBindingType Type = InputBindingType::Key;
		KeyCode Key = KeyCode::Space;
		MouseButton Mouse = MouseButton::Left;
		GamepadButton Button = GamepadButton::A;
		GamepadAxis Axis = GamepadAxis::LeftX;
		// GamepadAxis only. Signed: > 0 -> active when axis >= Threshold;
		// < 0 -> active when axis <= Threshold. |Threshold| in [0.05, 1].
		float Threshold = 0.5f;
	};

	// A named set of bindings (03 section 3.6.3).
	struct InputAction
	{
		// Matches ^[A-Za-z][A-Za-z0-9_]{0,63}$, unique in the project
		// (validated at project load, 03 section 3.6.4).
		std::string Name;
		// 0..16 entries.
		std::vector<InputBinding> Bindings;
	};

	// An injected event (03 section 3.6.5). Injected events are appended to
	// the collector exactly as real events would be; they may come from the
	// main thread and take effect at the next BeginFrame. An injected
	// virtual gamepad (GamepadConnect) occupies a slot like a real one and
	// is named "Injected Gamepad <slot>".
	struct InjectedEvent
	{
		enum class Kind : uint8_t
		{
			KeyDown = 0,
			KeyUp,
			MouseDown,
			MouseUp,
			MouseMove,
			Scroll,
			GamepadButtonDown,
			GamepadButtonUp,
			GamepadAxis,
			GamepadConnect,
			GamepadDisconnect,
		};

		Kind Type = Kind::KeyDown;
		KeyCode Key = KeyCode::Space;
		MouseButton Mouse = MouseButton::Left;
		// MouseMove: absolute position in viewport pixels; Scroll: offsets.
		glm::vec2 Vector{ 0.0f, 0.0f };
		// Gamepad kinds: slot 0..3.
		uint32_t Gamepad = 0;
		GamepadButton Button = GamepadButton::A;
		GamepadAxis Axis = GamepadAxis::LeftX;
		// GamepadAxis: applied as is, already dead-zoned.
		float Value = 0.0f;
	};

	// The input system (03 section 3.6.3), all static, main thread only.
	class Input
	{
	public:
		// Frame step 4 (01 section 1.6.3): turns the collected events into
		// the frame's snapshot and keeps the previous one for gamepad and
		// action edge detection.
		static void BeginFrame();

		// Feeds one window event into the collector; called by
		// Application::OnEvent.
		static void OnEvent(const Event& event);

		// Replaces all actions (from ProjectSettings).
		static void SetActions(std::vector<InputAction> actions);

		// Input viewport in framebuffer pixels, and focus gating.
		static void SetViewport(const glm::vec2& topLeft, const glm::vec2& size, bool gameHasFocus);

		// The window input reaches. Set once by Application when it creates the
		// window, so that SetCursorMode has somewhere to forward; null in a run
		// with no window, where a cursor-mode request is remembered instead.
		static void SetWindow(Window* window);
		[[nodiscard]] static Window* GetWindow();

		// The cursor mode of the window, 03 section 3.6.1. With a window the mode
		// is the window's and GetCursorMode answers what the window holds; without
		// one the request is remembered and answered, which is what a headless run
		// and an injected one do (13-Testing.md: setting the cursor mode in headless
		// mode raises no error).
		static void SetCursorMode(CursorMode mode);
		[[nodiscard]] static CursorMode GetCursorMode();

		// The window content scale, fed by WindowContentScaleEvent in OnEvent.
		// Framebuffer pixels are logical pixels times it, so a screen-space position
		// an agent or a script sends or receives divides by it (11-AgentControl.md).
		static void SetContentScale(const glm::vec2& scale);
		[[nodiscard]] static glm::vec2 GetContentScale();

		// RPC/test input (03 section 3.6.5); applied at the next BeginFrame.
		static void Inject(const InjectedEvent& event);

		// Holds an action down (03 section 3.6.3): value clamped to [0, 1];
		// value > 0 makes the action Down with that value for frames frames
		// (>= 1), then releases it.
		static void InjectAction(std::string_view action, float value, uint32_t frames);

		// Drops pending injected events and injected actions.
		static void ClearInjected();

		static bool IsKeyDown(KeyCode key);
		static bool IsKeyPressed(KeyCode key);
		static bool IsKeyReleased(KeyCode key);

		static bool IsMouseButtonDown(MouseButton button);
		static bool IsMouseButtonPressed(MouseButton button);
		static bool IsMouseButtonReleased(MouseButton button);

		// Framebuffer pixels (position, delta); wheel lines (scroll).
		static glm::vec2 GetMousePosition();
		static glm::vec2 GetMouseDelta();
		static glm::vec2 GetScrollDelta();

		static bool IsGamepadConnected(uint32_t index);
		static bool IsGamepadButtonDown(uint32_t index, GamepadButton button);
		static bool IsGamepadButtonPressed(uint32_t index, GamepadButton button);
		static bool IsGamepadButtonReleased(uint32_t index, GamepadButton button);
		// Dead-zoned value.
		static float GetGamepadAxis(uint32_t index, GamepadAxis axis);

		// True if the action exists; never logs.
		static bool HasAction(std::string_view action);
		static bool IsActionDown(std::string_view action);
		static bool IsActionPressed(std::string_view action);
		static bool IsActionReleased(std::string_view action);
		// In [0, 1].
		static float GetActionValue(std::string_view action);

		// The current snapshot.
		static const InputState& GetState();
	};
}
