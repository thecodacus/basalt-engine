// Input implementation, docs/design/03-CoreSystems.md section 3.6.3.
//
// The collector state is file-local (14 section 14.2: static data in a
// file-local struct). Input is main thread only, so no locks are needed;
// cross-thread input goes through Application::SubmitToMainThread.
//
// Focus gating (03 section 3.6.3): while gameHasFocus is false the queries
// below return "nothing pressed" and zero vectors. The snapshot itself
// stays faithful (GetState shows everything that arrived), and injected
// actions are not focus-gated, so agent tests work regardless of focus.

#include "Basalt/Core/Input.h"

#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Events/InputEvents.h"
#include "Basalt/Core/Events/WindowEvents.h"
#include "Basalt/Core/Log.h"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace Basalt
{
	namespace
	{
		// One event collected between two BeginFrames. Real window events
		// and injected events live in the same list (03 section 3.6.5).
		struct CollectedEvent
		{
			enum class Kind
			{
				KeyDown = 0,
				KeyUp,
				MouseButtonDown,
				MouseButtonUp,
				MouseMove,
				Scroll,
				KeyTyped,
				GamepadButtonDown,
				GamepadButtonUp,
				GamepadAxis,
				GamepadConnect,
				GamepadDisconnect,
			};

			Kind Type = Kind::KeyDown;
			// Injected events survive ClearInjected's bookkeeping (they are
			// dropped by it); real events are never tagged.
			bool Injected = false;
			// A key held down arrives as one press and then repeats (GLFW's
			// GLFW_REPEAT). The repeat keeps the key down but is not a new press:
			// IsKeyPressed is an edge, and a game asking "did the player just press
			// jump?" means the first time.
			bool Repeat = false;
			KeyCode Key = KeyCode::Space;
			MouseButton Mouse = MouseButton::Left;
			glm::vec2 Vector = glm::vec2(0.0f);
			uint32_t Gamepad = 0;
			GamepadButton Button = GamepadButton::A;
			GamepadAxis Axis = GamepadAxis::LeftX;
			float Value = 0.0f;
			char32_t Codepoint = 0;
		};

		// One gamepad slot's persistent state. Real slots are repolled
		// every frame; injected slots accumulate injected events.
		struct GamepadSlot
		{
			enum class Source
			{
				None = 0,
				Real,
				Injected,
			};

			Source Type = Source::None;
			int JoystickId = -1;
			GamepadState State;
		};

		// An InjectAction in flight: Down with Value while FramesRemaining
		// is above zero (03 section 3.6.3).
		struct InjectedAction
		{
			float Value = 0.0f;
			uint32_t FramesRemaining = 0;
		};

		// The computed state of one action for the current frame. InjectedDown
		// records that an injected action held the action Down this frame;
		// the queries use it so injected actions are not focus-gated even
		// after the countdown erased the injection (03 section 3.6.3).
		struct ActionFrameState
		{
			bool Down = false;
			bool Pressed = false;
			bool Released = false;
			float Value = 0.0f;
			bool InjectedDown = false;
		};

		// The radial stick dead zone of 03 section 3.6.2, rescaled so the
		// output is continuous.
		void ApplyStickDeadZone(glm::vec2& outAxis)
		{
			const float magnitude = glm::length(outAxis);
			if (magnitude > 0.15f)
				outAxis = outAxis / magnitude * ((magnitude - 0.15f) / (1.0f - 0.15f));
			else
				outAxis = glm::vec2(0.0f);
		}

		// The linear trigger dead zone of 03 section 3.6.2 with the same
		// rescale; the value is already remapped to [0, 1].
		float ApplyTriggerDeadZone(float value)
		{
			if (value > 0.05f) return (value - 0.05f) / (1.0f - 0.05f);
			return 0.0f;
		}

		// GLFW reports triggers in [-1, 1]; the engine remaps them to
		// [0, 1] (03 section 3.6.2).
		float RemapTrigger(float value)
		{
			return (value + 1.0f) * 0.5f;
		}
	}

	// The input state: file-local static data (14 section 14.2).
	struct InputCollectorState
	{
		// The events collected since the last BeginFrame, in arrival order.
		static inline std::vector<CollectedEvent> s_CollectedEvents;

		// The frame's snapshot and the previous one (edge detection).
		static inline InputState s_Current;
		static inline InputState s_Previous;

		// The raw window position of the last MouseMove event, for the
		// frame's movement sum. Unset until the first MouseMove of the
		// session, so the first movement reports no delta instead of a jump
		// from (0, 0).
		static inline std::optional<glm::vec2> s_LastMousePosition;

		// The gamepad slots and the GLFW joystick -> slot map (-1 = none).
		static inline std::array<GamepadSlot, MaxGamepads> s_GamepadSlots;
		static inline std::array<int, GLFW_JOYSTICK_LAST + 1> s_JoystickSlot = {};

		// The actions, the injected actions in flight, the computed action
		// states and the per-action Down state of the previous frame.
		static inline std::vector<InputAction> s_Actions;
		static inline std::unordered_map<std::string, InjectedAction> s_InjectedActions;
		static inline std::unordered_map<std::string, ActionFrameState> s_ActionFrameStates;
		static inline std::unordered_map<std::string, bool> s_ActionDownLastFrame;
		// Whether an injection held the action down on the previous frame. The
		// injection is gone by the time its release is asked about, and the focus
		// gate must not hide that release (03 section 3.6.3).
		// How many frames have passed since an injected action was last held. 0 is
		// a held frame, 1 the frame that reports its release, and anything later is
		// an ordinary frame the focus gate applies to.
		static inline std::unordered_map<std::string, std::uint32_t> s_ActionInjectedFramesSince;

		// Action names already warned about (once per name per session).
		static inline std::unordered_set<std::string> s_WarnedActions;

		// The input viewport and focus gating (03 section 3.6.3).
		// Both start at the origin: a glm vector default-initialised is
		// indeterminate, and a garbage viewport offset would put the cursor
		// wherever the last stack frame left it (03 section 3.6.3).
		static inline glm::vec2 s_ViewportTopLeft{ 0.0f, 0.0f };
		static inline glm::vec2 s_ViewportSize{ 0.0f, 0.0f };
		static inline bool s_GameHasFocus = true;

		// The injected events counted on their own: the focus gate silences the
		// user's input while the game has no focus, and an agent's own input is not
		// the user's, so it reads through the gate (03 section 3.6.3).
		static inline InputState s_InjectedState;
		static inline std::optional<glm::vec2> s_LastInjectedMousePosition;

		// The window input reaches, the cursor mode asked for while it was absent
		// and the content scale its last event reported (03 sections 3.6.1 and
		// 3.6.3).
		static inline Window* s_Window = nullptr;
		static inline CursorMode s_CursorMode = CursorMode::Normal;
		static inline glm::vec2 s_ContentScale{ 1.0f, 1.0f };

		static inline bool s_Initialized = false;

		// Initialises s_JoystickSlot to -1 (no joystick in a slot).
		static void EnsureInitialized()
		{
			if (s_Initialized) return;
			s_JoystickSlot.fill(-1);
			s_Initialized = true;
		}
	};

	namespace
	{
		// A snapshot's mouse bookkeeping while its events are applied: the position
		// the last move was measured against, and the position the moves add up to.
		struct SnapshotMouse
		{
			std::optional<glm::vec2> LastPosition;
			glm::vec2 Position = glm::vec2(0.0f);
			bool HasPosition = false;
		};

		// Applies one collected event to a snapshot. The gamepad events stay out:
		// their state lives in the slots that every snapshot reads, and applying an
		// injected one twice would count it twice.
		void ApplyToSnapshot(const CollectedEvent& event, InputState& state, SnapshotMouse& mouse)
		{
			switch (event.Type)
			{
				case CollectedEvent::Kind::KeyDown:
					state.KeysDown.set(static_cast<size_t>(event.Key));
					if (!event.Repeat) state.KeysPressedThisFrame.set(static_cast<size_t>(event.Key));
					break;
				case CollectedEvent::Kind::KeyUp:
					state.KeysDown.reset(static_cast<size_t>(event.Key));
					state.KeysReleasedThisFrame.set(static_cast<size_t>(event.Key));
					break;
				case CollectedEvent::Kind::MouseButtonDown:
					state.MouseDown[static_cast<size_t>(event.Mouse)] = true;
					state.MousePressedThisFrame[static_cast<size_t>(event.Mouse)] = true;
					break;
				case CollectedEvent::Kind::MouseButtonUp:
					state.MouseDown[static_cast<size_t>(event.Mouse)] = false;
					state.MouseReleasedThisFrame[static_cast<size_t>(event.Mouse)] = true;
					break;
				case CollectedEvent::Kind::MouseMove:
				{
					// The movement sum accumulates per-event deltas; the raw
					// position drives MousePosition (03 section 3.6.3).
					glm::vec2 delta(0.0f);
					if (mouse.LastPosition.has_value()) delta = event.Vector - *mouse.LastPosition;
					mouse.LastPosition = event.Vector;
					state.MouseDelta += delta;
					mouse.Position = event.Vector - InputCollectorState::s_ViewportTopLeft;
					mouse.HasPosition = true;
					break;
				}
				case CollectedEvent::Kind::Scroll:
					state.ScrollDelta += event.Vector;
					break;
				case CollectedEvent::Kind::KeyTyped:
					state.TypedText.push_back(event.Codepoint);
					break;
				default:
					break;
			}
		}

		// Applies the injected gamepad events to the persistent slot state.
		// An injected virtual gamepad occupies a slot like a real one and
		// is named "Injected Gamepad <slot>" (03 section 3.6.5).
		void ApplyInjectedGamepadEvent(const CollectedEvent& event)
		{
			if (event.Gamepad >= MaxGamepads) return;
			GamepadSlot& slot = InputCollectorState::s_GamepadSlots[event.Gamepad];

			switch (event.Type)
			{
				case CollectedEvent::Kind::GamepadConnect:
				{
					// A real joystick keeps its slot; an injected connect is
					// idempotent on its own slot.
					if (slot.Type == GamepadSlot::Source::Real) return;
					slot.Type = GamepadSlot::Source::Injected;
					slot.State = GamepadState();
					slot.State.Connected = true;
					slot.State.Name = "Injected Gamepad " + std::to_string(event.Gamepad);
					break;
				}
				case CollectedEvent::Kind::GamepadDisconnect:
					if (slot.Type == GamepadSlot::Source::Injected) slot = GamepadSlot{};
					break;
				case CollectedEvent::Kind::GamepadButtonDown:
					if (slot.Type == GamepadSlot::Source::Injected) slot.State.Buttons[static_cast<size_t>(event.Button)] = true;
					break;
				case CollectedEvent::Kind::GamepadButtonUp:
					if (slot.Type == GamepadSlot::Source::Injected) slot.State.Buttons[static_cast<size_t>(event.Button)] = false;
					break;
				case CollectedEvent::Kind::GamepadAxis:
					// Applied as is: already dead-zoned (03 section 3.6.5).
					if (slot.Type == GamepadSlot::Source::Injected) slot.State.Axes[static_cast<size_t>(event.Axis)] = event.Value;
					break;
				default:
					break;
			}
		}

		// The action a name refers to, or nullptr when the project has none.
		const InputAction* FindAction(std::string_view name)
		{
			for (const InputAction& action : InputCollectorState::s_Actions)
				if (action.Name == name) return &action;
			return nullptr;
		}

		// True when an injected event holds one of this action's bindings down, or
		// puts a press or a release edge on one. The focus gate is against the
		// user's input, so an action an agent drives with a key reads through it
		// (03 section 3.6.3).
		bool InjectedBindingDrives(const InputAction& action, bool edges)
		{
			const InputState& injected = InputCollectorState::s_InjectedState;
			for (const InputBinding& binding : action.Bindings)
			{
				switch (binding.Type)
				{
					case InputBindingType::Key:
					{
						const size_t bit = static_cast<size_t>(binding.Key);
						if (injected.KeysDown.test(bit)) return true;
						if (edges && (injected.KeysPressedThisFrame.test(bit) || injected.KeysReleasedThisFrame.test(bit))) return true;
						break;
					}
					case InputBindingType::MouseButton:
					{
						const size_t bit = static_cast<size_t>(binding.Mouse);
						if (injected.MouseDown[bit]) return true;
						if (edges && (injected.MousePressedThisFrame[bit] || injected.MouseReleasedThisFrame[bit])) return true;
						break;
					}
					case InputBindingType::GamepadButton:
					case InputBindingType::GamepadAxis:
					{
						// An injected gamepad's own slot says whose it is, and its
						// state lives there rather than in the snapshot.
						for (size_t slot = 0; slot < MaxGamepads; ++slot)
						{
							if (InputCollectorState::s_GamepadSlots[slot].Type != GamepadSlot::Source::Injected) continue;
							const GamepadState& gamepad = InputCollectorState::s_GamepadSlots[slot].State;
							if (!gamepad.Connected) continue;
							if (binding.Type == InputBindingType::GamepadButton)
							{
								if (gamepad.Buttons[static_cast<size_t>(binding.Button)]) return true;
							}
							else
							{
								const float axis = gamepad.Axes[static_cast<size_t>(binding.Axis)];
								const bool active = binding.Threshold > 0.0f ? axis >= binding.Threshold : axis <= binding.Threshold;
								if (active) return true;
							}
						}
						break;
					}
				}
			}
			return false;
		}

		// True when an injected action is Down this frame (its countdown
		// has not finished).
		bool IsInjectedActionDown(const std::string& name)
		{
			const auto it = InputCollectorState::s_InjectedActions.find(name);
			return it != InputCollectorState::s_InjectedActions.end() && it->second.FramesRemaining > 0;
		}

		// True while an injection holds the action or held it on the frame just
		// past, which is when it reports the release. The counter has to outlive the
		// injection's last frame: the release is asked about on the frame after it.
		bool WasInjectedActionHeld(std::string_view action)
		{
			const auto it = InputCollectorState::s_ActionInjectedFramesSince.find(std::string(action));
			return it != InputCollectorState::s_ActionInjectedFramesSince.end() && it->second <= 1u;
		}

		float GetInjectedActionValue(const std::string& name)
		{
			const auto it = InputCollectorState::s_InjectedActions.find(name);
			if (it == InputCollectorState::s_InjectedActions.end() || it->second.FramesRemaining == 0) return 0.0f;
			return it->second.Value;
		}

		// Logs the unknown-action warning once per name per session
		// (03 section 3.6.3).
		void WarnUnknownAction(std::string_view action)
		{
			const std::string name(action);
			if (InputCollectorState::s_WarnedActions.insert(name).second) BS_CORE_WARN_TAG("Input", "Unknown input action '{}'", name);
		}
	}

	void Input::BeginFrame()
	{
		InputCollectorState::EnsureInitialized();

		// The new snapshot starts from the previous one: held keys and
		// held mouse buttons persist; the per-frame sums and edges start
		// empty (03 section 3.6.3).
		InputState newState = InputCollectorState::s_Previous;
		newState.KeysPressedThisFrame.reset();
		newState.KeysReleasedThisFrame.reset();
		newState.MousePressedThisFrame.fill(false);
		newState.MouseReleasedThisFrame.fill(false);
		newState.MouseDelta = glm::vec2(0.0f);
		newState.ScrollDelta = glm::vec2(0.0f);
		newState.TypedText.clear();
		newState.GamepadPressedThisFrame.fill({});
		newState.GamepadReleasedThisFrame.fill({});

		// Real gamepads: enumerate the GLFW joysticks, assign engine slots
		// in connection order (lowest free slot) and poll their state. All
		// GLFW joystick calls are safe before glfwInit (they report "not
		// present" then), so headless runs simply see no gamepads.
		for (int joystickId = GLFW_JOYSTICK_1; joystickId <= GLFW_JOYSTICK_LAST; ++joystickId)
		{
			const bool present = glfwJoystickPresent(joystickId) == GLFW_TRUE && glfwJoystickIsGamepad(joystickId) == GLFW_TRUE;
			const int slotIndex = InputCollectorState::s_JoystickSlot[static_cast<size_t>(joystickId)];

			if (present)
			{
				int assignedSlot = slotIndex;
				if (assignedSlot < 0)
				{
					// A new connection takes the lowest free slot.
					assignedSlot = -1;
					for (size_t index = 0; index < MaxGamepads; ++index)
					{
						if (InputCollectorState::s_GamepadSlots[index].Type == GamepadSlot::Source::None)
						{
							assignedSlot = static_cast<int>(index);
							break;
						}
					}
					if (assignedSlot >= 0)
					{
						InputCollectorState::s_JoystickSlot[static_cast<size_t>(joystickId)] = assignedSlot;
						GamepadSlot& slot = InputCollectorState::s_GamepadSlots[static_cast<size_t>(assignedSlot)];
						slot.Type = GamepadSlot::Source::Real;
						slot.JoystickId = joystickId;
					}
				}
				if (assignedSlot >= 0)
				{
					GamepadSlot& slot = InputCollectorState::s_GamepadSlots[static_cast<size_t>(assignedSlot)];
					GLFWgamepadstate gamepadState;
					if (glfwGetGamepadState(joystickId, &gamepadState) == GLFW_TRUE)
					{
						slot.State.Connected = true;
						const char* name = glfwGetJoystickName(joystickId);
						slot.State.Name = name != nullptr ? name : "";
						for (size_t button = 0; button < GamepadButtonCount; ++button)
							slot.State.Buttons[button] = gamepadState.buttons[button] == GLFW_TRUE;

						// GLFW's SDL-style mapping reports +Y = down; the
						// engine negates the Y axes (03 section 3.6.2).
						glm::vec2 leftStick(gamepadState.axes[GLFW_GAMEPAD_AXIS_LEFT_X], -gamepadState.axes[GLFW_GAMEPAD_AXIS_LEFT_Y]);
						glm::vec2 rightStick(gamepadState.axes[GLFW_GAMEPAD_AXIS_RIGHT_X], -gamepadState.axes[GLFW_GAMEPAD_AXIS_RIGHT_Y]);
						ApplyStickDeadZone(leftStick);
						ApplyStickDeadZone(rightStick);
						slot.State.Axes[static_cast<size_t>(GamepadAxis::LeftX)] = leftStick.x;
						slot.State.Axes[static_cast<size_t>(GamepadAxis::LeftY)] = leftStick.y;
						slot.State.Axes[static_cast<size_t>(GamepadAxis::RightX)] = rightStick.x;
						slot.State.Axes[static_cast<size_t>(GamepadAxis::RightY)] = rightStick.y;
						slot.State.Axes[static_cast<size_t>(GamepadAxis::LeftTrigger)] =
							ApplyTriggerDeadZone(RemapTrigger(gamepadState.axes[GLFW_GAMEPAD_AXIS_LEFT_TRIGGER]));
						slot.State.Axes[static_cast<size_t>(GamepadAxis::RightTrigger)] =
							ApplyTriggerDeadZone(RemapTrigger(gamepadState.axes[GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER]));
					}
				}
			}
			else if (slotIndex >= 0)
			{
				// A disconnect frees the slot.
				InputCollectorState::s_GamepadSlots[static_cast<size_t>(slotIndex)] = GamepadSlot{};
				InputCollectorState::s_JoystickSlot[static_cast<size_t>(joystickId)] = -1;
			}
		}

		// Apply the collected events in arrival order.
		const InputState& previous = InputCollectorState::s_Previous;
		SnapshotMouse mouse;
		mouse.LastPosition = InputCollectorState::s_LastMousePosition;
		mouse.Position = previous.MousePosition;

		for (const CollectedEvent& event : InputCollectorState::s_CollectedEvents)
		{
			switch (event.Type)
			{
				case CollectedEvent::Kind::GamepadConnect:
				case CollectedEvent::Kind::GamepadDisconnect:
				case CollectedEvent::Kind::GamepadButtonDown:
				case CollectedEvent::Kind::GamepadButtonUp:
				case CollectedEvent::Kind::GamepadAxis:
					ApplyInjectedGamepadEvent(event);
					break;
				default:
					ApplyToSnapshot(event, newState, mouse);
					break;
			}
		}

		InputCollectorState::s_LastMousePosition = mouse.LastPosition;
		if (mouse.HasPosition) newState.MousePosition = mouse.Position;

		// The injected events counted on their own, so the focus gate can tell the
		// agent's input from the user's (03 section 3.6.3). The gamepads are not
		// recounted: their slots say which of them an injection owns.
		InputState injectedState = InputCollectorState::s_InjectedState;
		injectedState.KeysPressedThisFrame.reset();
		injectedState.KeysReleasedThisFrame.reset();
		injectedState.MousePressedThisFrame.fill(false);
		injectedState.MouseReleasedThisFrame.fill(false);
		injectedState.MouseDelta = glm::vec2(0.0f);
		injectedState.ScrollDelta = glm::vec2(0.0f);
		injectedState.TypedText.clear();

		SnapshotMouse injectedMouse;
		injectedMouse.LastPosition = InputCollectorState::s_LastInjectedMousePosition;
		injectedMouse.Position = injectedState.MousePosition;

		for (const CollectedEvent& event : InputCollectorState::s_CollectedEvents)
		{
			if (!event.Injected) continue;
			ApplyToSnapshot(event, injectedState, injectedMouse);
		}

		InputCollectorState::s_LastInjectedMousePosition = injectedMouse.LastPosition;
		if (injectedMouse.HasPosition) injectedState.MousePosition = injectedMouse.Position;
		InputCollectorState::s_InjectedState = injectedState;

		// Gamepad edges against the previous snapshot (03 section 3.6.3).
		for (size_t slot = 0; slot < MaxGamepads; ++slot)
		{
			newState.Gamepads[slot] = InputCollectorState::s_GamepadSlots[slot].State;
			for (size_t button = 0; button < GamepadButtonCount; ++button)
			{
				const bool down = newState.Gamepads[slot].Buttons[button];
				const bool wasDown = previous.Gamepads[slot].Buttons[button];
				newState.GamepadPressedThisFrame[slot][button] = down && !wasDown;
				newState.GamepadReleasedThisFrame[slot][button] = !down && wasDown;
			}
		}

		// The actions: Down state, value and edges (03 section 3.6.3).
		for (const InputAction& action : InputCollectorState::s_Actions)
		{
			const bool injectedDown = IsInjectedActionDown(action.Name);
			bool down = injectedDown;
			float value = injectedDown ? GetInjectedActionValue(action.Name) : 0.0f;
			bool keyPressedEdge = false;
			bool keyReleasedEdge = false;

			for (const InputBinding& binding : action.Bindings)
			{
				switch (binding.Type)
				{
					case InputBindingType::Key:
					{
						const bool active = newState.KeysDown.test(static_cast<size_t>(binding.Key));
						down = down || active;
						value = std::max(value, active ? 1.0f : 0.0f);
						keyPressedEdge = keyPressedEdge || newState.KeysPressedThisFrame.test(static_cast<size_t>(binding.Key));
						keyReleasedEdge = keyReleasedEdge || newState.KeysReleasedThisFrame.test(static_cast<size_t>(binding.Key));
						break;
					}
					case InputBindingType::MouseButton:
					{
						const bool active = newState.MouseDown[static_cast<size_t>(binding.Mouse)];
						down = down || active;
						value = std::max(value, active ? 1.0f : 0.0f);
						keyPressedEdge = keyPressedEdge || newState.MousePressedThisFrame[static_cast<size_t>(binding.Mouse)];
						keyReleasedEdge = keyReleasedEdge || newState.MouseReleasedThisFrame[static_cast<size_t>(binding.Mouse)];
						break;
					}
					case InputBindingType::GamepadButton:
					case InputBindingType::GamepadAxis:
					{
						// Gamepad bindings read every connected gamepad; a
						// binding is active if it is active on any slot.
						for (size_t slot = 0; slot < MaxGamepads; ++slot)
						{
							const GamepadState& gamepad = newState.Gamepads[slot];
							if (!gamepad.Connected) continue;
							if (binding.Type == InputBindingType::GamepadButton)
							{
								const bool active = gamepad.Buttons[static_cast<size_t>(binding.Button)];
								down = down || active;
								value = std::max(value, active ? 1.0f : 0.0f);
								keyPressedEdge =
									keyPressedEdge || newState.GamepadPressedThisFrame[slot][static_cast<size_t>(binding.Button)];
								keyReleasedEdge =
									keyReleasedEdge || newState.GamepadReleasedThisFrame[slot][static_cast<size_t>(binding.Button)];
							}
							else
							{
								const float axisValue = gamepad.Axes[static_cast<size_t>(binding.Axis)];
								const bool active =
									binding.Threshold > 0.0f ? axisValue >= binding.Threshold : axisValue <= binding.Threshold;
								down = down || active;
								value = std::max(value, active ? std::abs(axisValue) : 0.0f);
							}
						}
						break;
					}
				}
			}

			const auto lastDownIt = InputCollectorState::s_ActionDownLastFrame.find(action.Name);
			const bool wasDown = lastDownIt != InputCollectorState::s_ActionDownLastFrame.end() && lastDownIt->second;

			// IsActionPressed: Down now and not last frame, or any
			// key/button binding has a PressedThisFrame edge; released is
			// symmetric (03 section 3.6.3).
			std::uint32_t& framesSince = InputCollectorState::s_ActionInjectedFramesSince[action.Name];
			framesSince = injectedDown ? 0u : framesSince + 1u;

			ActionFrameState& frameState = InputCollectorState::s_ActionFrameStates[action.Name];
			frameState.Down = down;
			frameState.Pressed = (down && !wasDown) || keyPressedEdge;
			frameState.Released = (!down && wasDown) || keyReleasedEdge;
			frameState.Value = value;
			frameState.InjectedDown = injectedDown;
			InputCollectorState::s_ActionDownLastFrame[action.Name] = down;
		}

		// Count the injected actions down after the frame's states are
		// computed: an action injected with N frames is Down for N frames,
		// and the frame after its last Down frame reports the release
		// through the edge above.
		for (auto& [name, injectedAction] : InputCollectorState::s_InjectedActions)
		{
			if (injectedAction.FramesRemaining > 0) --injectedAction.FramesRemaining;
		}
		for (auto it = InputCollectorState::s_InjectedActions.begin(); it != InputCollectorState::s_InjectedActions.end();)
		{
			if (it->second.FramesRemaining == 0)
				it = InputCollectorState::s_InjectedActions.erase(it);
			else
				++it;
		}

		InputCollectorState::s_Previous = newState;
		InputCollectorState::s_Current = newState;
		InputCollectorState::s_CollectedEvents.clear();
	}

	void Input::OnEvent(const Event& event)
	{
		InputCollectorState::EnsureInitialized();

		// The content scale is not collector state: it is a property of the window
		// and applies to every pixel read from now on, so it is stored here and the
		// switch below never sees it.
		if (event.GetEventType() == EventType::WindowContentScale)
		{
			const auto& scaled = static_cast<const WindowContentScaleEvent&>(event);
			InputCollectorState::s_ContentScale = glm::vec2(scaled.GetScaleX(), scaled.GetScaleY());
			return;
		}

		CollectedEvent collected;
		switch (event.GetEventType())
		{
			case EventType::KeyPressed:
				collected.Type = CollectedEvent::Kind::KeyDown;
				collected.Key = static_cast<const KeyPressedEvent&>(event).GetKey();
				collected.Repeat = static_cast<const KeyPressedEvent&>(event).GetIsRepeat();
				break;
			case EventType::KeyReleased:
				collected.Type = CollectedEvent::Kind::KeyUp;
				collected.Key = static_cast<const KeyReleasedEvent&>(event).GetKey();
				break;
			case EventType::KeyTyped:
				collected.Type = CollectedEvent::Kind::KeyTyped;
				collected.Codepoint = static_cast<const KeyTypedEvent&>(event).GetCodepoint();
				break;
			case EventType::MouseButtonPressed:
				collected.Type = CollectedEvent::Kind::MouseButtonDown;
				collected.Mouse = static_cast<const MouseButtonPressedEvent&>(event).GetButton();
				break;
			case EventType::MouseButtonReleased:
				collected.Type = CollectedEvent::Kind::MouseButtonUp;
				collected.Mouse = static_cast<const MouseButtonReleasedEvent&>(event).GetButton();
				break;
			case EventType::MouseMoved:
			{
				const auto& moved = static_cast<const MouseMovedEvent&>(event);
				collected.Type = CollectedEvent::Kind::MouseMove;
				collected.Vector = glm::vec2(moved.GetX(), moved.GetY());
				break;
			}
			case EventType::MouseScrolled:
			{
				const auto& scrolled = static_cast<const MouseScrolledEvent&>(event);
				collected.Type = CollectedEvent::Kind::Scroll;
				collected.Vector = glm::vec2(scrolled.GetXOffset(), scrolled.GetYOffset());
				break;
			}
			default:
				// Window, file-drop and gamepad events carry no collector state;
				// real gamepads are polled in BeginFrame. NOTE: firing
				// GamepadConnected/Disconnected events when polling detects a
				// change arrives with the consumers that need them.
				return;
		}
		InputCollectorState::s_CollectedEvents.push_back(collected);
	}

	void Input::SetActions(std::vector<InputAction> actions)
	{
		InputCollectorState::s_Actions = std::move(actions);
	}

	void Input::SetViewport(const glm::vec2& topLeft, const glm::vec2& size, bool gameHasFocus)
	{
		InputCollectorState::s_ViewportTopLeft = topLeft;
		InputCollectorState::s_ViewportSize = size;
		InputCollectorState::s_GameHasFocus = gameHasFocus;
	}

	void Input::Inject(const InjectedEvent& injected)
	{
		InputCollectorState::EnsureInitialized();

		CollectedEvent collected;
		collected.Injected = true;
		switch (injected.Type)
		{
			case InjectedEvent::Kind::KeyDown:
				collected.Type = CollectedEvent::Kind::KeyDown;
				collected.Key = injected.Key;
				break;
			case InjectedEvent::Kind::KeyUp:
				collected.Type = CollectedEvent::Kind::KeyUp;
				collected.Key = injected.Key;
				break;
			case InjectedEvent::Kind::MouseDown:
				collected.Type = CollectedEvent::Kind::MouseButtonDown;
				collected.Mouse = injected.Mouse;
				break;
			case InjectedEvent::Kind::MouseUp:
				collected.Type = CollectedEvent::Kind::MouseButtonUp;
				collected.Mouse = injected.Mouse;
				break;
			case InjectedEvent::Kind::MouseMove:
				collected.Type = CollectedEvent::Kind::MouseMove;
				collected.Vector = injected.Vector;
				break;
			case InjectedEvent::Kind::Scroll:
				collected.Type = CollectedEvent::Kind::Scroll;
				collected.Vector = injected.Vector;
				break;
			case InjectedEvent::Kind::GamepadButtonDown:
				collected.Type = CollectedEvent::Kind::GamepadButtonDown;
				collected.Gamepad = injected.Gamepad;
				collected.Button = injected.Button;
				break;
			case InjectedEvent::Kind::GamepadButtonUp:
				collected.Type = CollectedEvent::Kind::GamepadButtonUp;
				collected.Gamepad = injected.Gamepad;
				collected.Button = injected.Button;
				break;
			case InjectedEvent::Kind::GamepadAxis:
				collected.Type = CollectedEvent::Kind::GamepadAxis;
				collected.Gamepad = injected.Gamepad;
				collected.Axis = injected.Axis;
				collected.Value = injected.Value;
				break;
			case InjectedEvent::Kind::GamepadConnect:
				collected.Type = CollectedEvent::Kind::GamepadConnect;
				collected.Gamepad = injected.Gamepad;
				break;
			case InjectedEvent::Kind::GamepadDisconnect:
				collected.Type = CollectedEvent::Kind::GamepadDisconnect;
				collected.Gamepad = injected.Gamepad;
				break;
		}
		InputCollectorState::s_CollectedEvents.push_back(collected);
	}

	void Input::InjectAction(std::string_view action, float value, uint32_t frames)
	{
		InputCollectorState::EnsureInitialized();

		// Value clamped to [0, 1]; value > 0 holds the action down for
		// frames (>= 1) frames, then releases it (03 section 3.6.3). A
		// non-positive value releases an injected action in flight.
		const float clamped = std::clamp(value, 0.0f, 1.0f);
		if (clamped <= 0.0f)
		{
			InputCollectorState::s_InjectedActions.erase(std::string(action));
			return;
		}
		InjectedAction& injectedAction = InputCollectorState::s_InjectedActions[std::string(action)];
		injectedAction.Value = clamped;
		injectedAction.FramesRemaining = std::max(frames, 1u);
	}

	void Input::ClearInjected()
	{
		InputCollectorState::s_CollectedEvents.erase(
			std::remove_if(InputCollectorState::s_CollectedEvents.begin(), InputCollectorState::s_CollectedEvents.end(),
				[](const CollectedEvent& event) { return event.Injected; }),
			InputCollectorState::s_CollectedEvents.end());
		InputCollectorState::s_InjectedActions.clear();
		InputCollectorState::s_ActionInjectedFramesSince.clear();
		// What the injected events put into the snapshot goes with them, so the next
		// run starts from no injected key, button or cursor of its own.
		InputCollectorState::s_InjectedState = InputState();
		InputCollectorState::s_LastInjectedMousePosition.reset();
	}

	bool Input::IsKeyDown(KeyCode key)
	{
		const size_t bit = static_cast<size_t>(key);
		if (!InputCollectorState::s_GameHasFocus && !InputCollectorState::s_InjectedState.KeysDown.test(bit)) return false;
		return InputCollectorState::s_Current.KeysDown.test(bit);
	}

	bool Input::IsKeyPressed(KeyCode key)
	{
		const size_t bit = static_cast<size_t>(key);
		if (!InputCollectorState::s_GameHasFocus && !InputCollectorState::s_InjectedState.KeysPressedThisFrame.test(bit)) return false;
		return InputCollectorState::s_Current.KeysPressedThisFrame.test(bit);
	}

	bool Input::IsKeyReleased(KeyCode key)
	{
		const size_t bit = static_cast<size_t>(key);
		if (!InputCollectorState::s_GameHasFocus && !InputCollectorState::s_InjectedState.KeysReleasedThisFrame.test(bit)) return false;
		return InputCollectorState::s_Current.KeysReleasedThisFrame.test(bit);
	}

	bool Input::IsMouseButtonDown(MouseButton button)
	{
		const size_t bit = static_cast<size_t>(button);
		if (!InputCollectorState::s_GameHasFocus && !InputCollectorState::s_InjectedState.MouseDown[bit]) return false;
		return InputCollectorState::s_Current.MouseDown[bit];
	}

	bool Input::IsMouseButtonPressed(MouseButton button)
	{
		const size_t bit = static_cast<size_t>(button);
		if (!InputCollectorState::s_GameHasFocus && !InputCollectorState::s_InjectedState.MousePressedThisFrame[bit]) return false;
		return InputCollectorState::s_Current.MousePressedThisFrame[bit];
	}

	bool Input::IsMouseButtonReleased(MouseButton button)
	{
		const size_t bit = static_cast<size_t>(button);
		if (!InputCollectorState::s_GameHasFocus && !InputCollectorState::s_InjectedState.MouseReleasedThisFrame[bit]) return false;
		return InputCollectorState::s_Current.MouseReleasedThisFrame[bit];
	}

	glm::vec2 Input::GetMousePosition()
	{
		// An injected cursor stays where the agent put it, so the flag is sticky
		// rather than a per-frame edge.
		if (!InputCollectorState::s_GameHasFocus && !InputCollectorState::s_LastInjectedMousePosition.has_value()) return glm::vec2(0.0f);
		return InputCollectorState::s_Current.MousePosition;
	}

	glm::vec2 Input::GetMouseDelta()
	{
		const glm::vec2 injected = InputCollectorState::s_InjectedState.MouseDelta;
		if (!InputCollectorState::s_GameHasFocus && injected == glm::vec2(0.0f)) return glm::vec2(0.0f);
		return InputCollectorState::s_Current.MouseDelta;
	}

	glm::vec2 Input::GetScrollDelta()
	{
		const glm::vec2 injected = InputCollectorState::s_InjectedState.ScrollDelta;
		if (!InputCollectorState::s_GameHasFocus && injected == glm::vec2(0.0f)) return glm::vec2(0.0f);
		return InputCollectorState::s_Current.ScrollDelta;
	}

	bool Input::IsGamepadConnected(uint32_t index)
	{
		if (index >= MaxGamepads)
		{
			BS_CORE_ASSERT(false, "Input::IsGamepadConnected: gamepad index {} >= MaxGamepads", index);
			return false;
		}
		if (!InputCollectorState::s_GameHasFocus) return false;
		return InputCollectorState::s_Current.Gamepads[index].Connected;
	}

	bool Input::IsGamepadButtonDown(uint32_t index, GamepadButton button)
	{
		if (index >= MaxGamepads)
		{
			BS_CORE_ASSERT(false, "Input::IsGamepadButtonDown: gamepad index {} >= MaxGamepads", index);
			return false;
		}
		// An injected gamepad is the agent's own, so it reads through the gate.
		if (!InputCollectorState::s_GameHasFocus && InputCollectorState::s_GamepadSlots[index].Type != GamepadSlot::Source::Injected)
			return false;
		return InputCollectorState::s_Current.Gamepads[index].Buttons[static_cast<size_t>(button)];
	}

	bool Input::IsGamepadButtonPressed(uint32_t index, GamepadButton button)
	{
		if (index >= MaxGamepads)
		{
			BS_CORE_ASSERT(false, "Input::IsGamepadButtonPressed: gamepad index {} >= MaxGamepads", index);
			return false;
		}
		// An injected gamepad is the agent's own, so it reads through the gate.
		if (!InputCollectorState::s_GameHasFocus && InputCollectorState::s_GamepadSlots[index].Type != GamepadSlot::Source::Injected)
			return false;
		return InputCollectorState::s_Current.GamepadPressedThisFrame[index][static_cast<size_t>(button)];
	}

	bool Input::IsGamepadButtonReleased(uint32_t index, GamepadButton button)
	{
		if (index >= MaxGamepads)
		{
			BS_CORE_ASSERT(false, "Input::IsGamepadButtonReleased: gamepad index {} >= MaxGamepads", index);
			return false;
		}
		// An injected gamepad is the agent's own, so it reads through the gate.
		if (!InputCollectorState::s_GameHasFocus && InputCollectorState::s_GamepadSlots[index].Type != GamepadSlot::Source::Injected)
			return false;
		return InputCollectorState::s_Current.GamepadReleasedThisFrame[index][static_cast<size_t>(button)];
	}

	float Input::GetGamepadAxis(uint32_t index, GamepadAxis axis)
	{
		if (index >= MaxGamepads)
		{
			BS_CORE_ASSERT(false, "Input::GetGamepadAxis: gamepad index {} >= MaxGamepads", index);
			return 0.0f;
		}
		if (!InputCollectorState::s_GameHasFocus && InputCollectorState::s_GamepadSlots[index].Type != GamepadSlot::Source::Injected)
			return 0.0f;
		return InputCollectorState::s_Current.Gamepads[index].Axes[static_cast<size_t>(axis)];
	}

	bool Input::HasAction(std::string_view action)
	{
		for (const InputAction& candidate : InputCollectorState::s_Actions)
			if (candidate.Name == action) return true;
		return false;
	}

	bool Input::IsActionDown(std::string_view action)
	{
		if (!HasAction(action))
		{
			WarnUnknownAction(action);
			return false;
		}
		const auto it = InputCollectorState::s_ActionFrameStates.find(std::string(action));
		if (it == InputCollectorState::s_ActionFrameStates.end()) return false;
		// Injected actions are not focus-gated (03 section 3.6.3: injected
		// events still apply; agent tests work regardless of focus). The
		// frame state records the injection, because the countdown may have
		// erased it by the time of the query.
		if (WasInjectedActionHeld(action) || it->second.InjectedDown) return it->second.Down;
		// A key or button the agent injected drives the action like an injected
		// action does, so it reads through the gate too.
		const InputAction* driven = FindAction(action);
		if (driven != nullptr && InjectedBindingDrives(*driven, false)) return it->second.Down;
		if (!InputCollectorState::s_GameHasFocus) return false;
		return it->second.Down;
	}

	bool Input::IsActionPressed(std::string_view action)
	{
		if (!HasAction(action))
		{
			WarnUnknownAction(action);
			return false;
		}
		const auto it = InputCollectorState::s_ActionFrameStates.find(std::string(action));
		if (it == InputCollectorState::s_ActionFrameStates.end()) return false;
		if (WasInjectedActionHeld(action) || it->second.InjectedDown) return it->second.Pressed;
		// A key or button the agent injected drives the action like an injected
		// action does, so it reads through the gate too.
		const InputAction* driven = FindAction(action);
		if (driven != nullptr && InjectedBindingDrives(*driven, true)) return it->second.Pressed;
		if (!InputCollectorState::s_GameHasFocus) return false;
		return it->second.Pressed;
	}

	bool Input::IsActionReleased(std::string_view action)
	{
		if (!HasAction(action))
		{
			WarnUnknownAction(action);
			return false;
		}
		const auto it = InputCollectorState::s_ActionFrameStates.find(std::string(action));
		if (it == InputCollectorState::s_ActionFrameStates.end()) return false;
		if (WasInjectedActionHeld(action) || it->second.InjectedDown) return it->second.Released;
		// A key or button the agent injected drives the action like an injected
		// action does, so it reads through the gate too.
		const InputAction* driven = FindAction(action);
		if (driven != nullptr && InjectedBindingDrives(*driven, true)) return it->second.Released;
		if (!InputCollectorState::s_GameHasFocus) return false;
		return it->second.Released;
	}

	float Input::GetActionValue(std::string_view action)
	{
		if (!HasAction(action))
		{
			WarnUnknownAction(action);
			return 0.0f;
		}
		const auto it = InputCollectorState::s_ActionFrameStates.find(std::string(action));
		if (it == InputCollectorState::s_ActionFrameStates.end()) return 0.0f;
		// Injected actions are not focus-gated (03 section 3.6.3).
		if (WasInjectedActionHeld(action) || it->second.InjectedDown) return it->second.Value;
		// A key or button the agent injected drives the action like an injected
		// action does, so it reads through the gate too.
		const InputAction* driven = FindAction(action);
		if (driven != nullptr && InjectedBindingDrives(*driven, false)) return it->second.Value;
		if (!InputCollectorState::s_GameHasFocus) return 0.0f;
		return it->second.Value;
	}

	const InputState& Input::GetState()
	{
		return InputCollectorState::s_Current;
	}

	void Input::SetWindow(Window* window)
	{
		InputCollectorState::s_Window = window;
	}

	Window* Input::GetWindow()
	{
		return InputCollectorState::s_Window;
	}

	void Input::SetCursorMode(CursorMode mode)
	{
		InputCollectorState::s_CursorMode = mode;
		if (InputCollectorState::s_Window != nullptr) InputCollectorState::s_Window->SetCursorMode(mode);
	}

	CursorMode Input::GetCursorMode()
	{
		// The window is the one source of truth when there is one: it is the thing
		// the OS applies the mode to, and a mode set behind Input's back is still a
		// mode.
		if (InputCollectorState::s_Window != nullptr) return InputCollectorState::s_Window->GetCursorMode();
		return InputCollectorState::s_CursorMode;
	}

	void Input::SetContentScale(const glm::vec2& scale)
	{
		InputCollectorState::s_ContentScale = scale;
	}

	glm::vec2 Input::GetContentScale()
	{
		return InputCollectorState::s_ContentScale;
	}
}
