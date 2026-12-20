// The input event classes, docs/design/03-CoreSystems.md section 3.5.3.
//
// The events are created and dispatched only on the main thread; GLFW
// callbacks run there during Window::PollEvents (03 section 3.5.3).

#pragma once

#include "Basalt/Core/Events/Event.h"
#include "Basalt/Core/KeyCodes.h"

#include <spdlog/fmt/fmt.h>

#include <string>

namespace Basalt
{
	// A key was pressed (03 section 3.5.3).
	class KeyPressedEvent final : public Event
	{
	public:
		KeyPressedEvent(KeyCode key, bool isRepeat, KeyModifiers modifiers) : m_Key(key), m_IsRepeat(isRepeat), m_Modifiers(modifiers) {}

		KeyCode GetKey() const { return m_Key; }
		bool GetIsRepeat() const { return m_IsRepeat; }
		KeyModifiers GetModifiers() const { return m_Modifiers; }

		std::string ToString() const override
		{
			return fmt::format("KeyPressed: Key={}, IsRepeat={}, Modifiers={}", static_cast<uint16_t>(m_Key), m_IsRepeat,
				static_cast<uint8_t>(m_Modifiers));
		}

		BS_EVENT_CLASS_TYPE(KeyPressed)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Input | EventCategory::Keyboard)

	private:
		KeyCode m_Key = KeyCode::Space;
		bool m_IsRepeat = false;
		KeyModifiers m_Modifiers = KeyModifiers::None;
	};

	// A key was released (03 section 3.5.3).
	class KeyReleasedEvent final : public Event
	{
	public:
		KeyReleasedEvent(KeyCode key, KeyModifiers modifiers) : m_Key(key), m_Modifiers(modifiers) {}

		KeyCode GetKey() const { return m_Key; }
		KeyModifiers GetModifiers() const { return m_Modifiers; }

		std::string ToString() const override
		{
			return fmt::format("KeyReleased: Key={}, Modifiers={}", static_cast<uint16_t>(m_Key), static_cast<uint8_t>(m_Modifiers));
		}

		BS_EVENT_CLASS_TYPE(KeyReleased)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Input | EventCategory::Keyboard)

	private:
		KeyCode m_Key = KeyCode::Space;
		KeyModifiers m_Modifiers = KeyModifiers::None;
	};

	// A text character was typed (03 section 3.5.3).
	class KeyTypedEvent final : public Event
	{
	public:
		explicit KeyTypedEvent(char32_t codepoint) : m_Codepoint(codepoint) {}

		char32_t GetCodepoint() const { return m_Codepoint; }

		std::string ToString() const override { return fmt::format("KeyTyped: Codepoint={}", static_cast<uint32_t>(m_Codepoint)); }

		BS_EVENT_CLASS_TYPE(KeyTyped)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Input | EventCategory::Keyboard)

	private:
		char32_t m_Codepoint = 0;
	};

	// A mouse button was pressed (03 section 3.5.3).
	class MouseButtonPressedEvent final : public Event
	{
	public:
		MouseButtonPressedEvent(MouseButton button, KeyModifiers modifiers) : m_Button(button), m_Modifiers(modifiers) {}

		MouseButton GetButton() const { return m_Button; }
		KeyModifiers GetModifiers() const { return m_Modifiers; }

		std::string ToString() const override
		{
			return fmt::format(
				"MouseButtonPressed: Button={}, Modifiers={}", static_cast<uint8_t>(m_Button), static_cast<uint8_t>(m_Modifiers));
		}

		BS_EVENT_CLASS_TYPE(MouseButtonPressed)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Input | EventCategory::Mouse | EventCategory::MouseButton)

	private:
		MouseButton m_Button = MouseButton::Left;
		KeyModifiers m_Modifiers = KeyModifiers::None;
	};

	// A mouse button was released (03 section 3.5.3).
	class MouseButtonReleasedEvent final : public Event
	{
	public:
		MouseButtonReleasedEvent(MouseButton button, KeyModifiers modifiers) : m_Button(button), m_Modifiers(modifiers) {}

		MouseButton GetButton() const { return m_Button; }
		KeyModifiers GetModifiers() const { return m_Modifiers; }

		std::string ToString() const override
		{
			return fmt::format(
				"MouseButtonReleased: Button={}, Modifiers={}", static_cast<uint8_t>(m_Button), static_cast<uint8_t>(m_Modifiers));
		}

		BS_EVENT_CLASS_TYPE(MouseButtonReleased)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Input | EventCategory::Mouse | EventCategory::MouseButton)

	private:
		MouseButton m_Button = MouseButton::Left;
		KeyModifiers m_Modifiers = KeyModifiers::None;
	};

	// The mouse moved; X and Y are framebuffer pixels from the window's
	// top-left (03 section 3.5.3).
	class MouseMovedEvent final : public Event
	{
	public:
		MouseMovedEvent(float x, float y) : m_X(x), m_Y(y) {}

		float GetX() const { return m_X; }
		float GetY() const { return m_Y; }

		std::string ToString() const override { return fmt::format("MouseMoved: X={}, Y={}", m_X, m_Y); }

		BS_EVENT_CLASS_TYPE(MouseMoved)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Input | EventCategory::Mouse)

	private:
		float m_X = 0.0f;
		float m_Y = 0.0f;
	};

	// The wheel scrolled; offsets are wheel "lines", +Y away from the user
	// (03 section 3.5.3).
	class MouseScrolledEvent final : public Event
	{
	public:
		MouseScrolledEvent(float xOffset, float yOffset) : m_XOffset(xOffset), m_YOffset(yOffset) {}

		float GetXOffset() const { return m_XOffset; }
		float GetYOffset() const { return m_YOffset; }

		std::string ToString() const override { return fmt::format("MouseScrolled: XOffset={}, YOffset={}", m_XOffset, m_YOffset); }

		BS_EVENT_CLASS_TYPE(MouseScrolled)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Input | EventCategory::Mouse)

	private:
		float m_XOffset = 0.0f;
		float m_YOffset = 0.0f;
	};

	// A gamepad connected; Index is the engine slot 0..3 (03 section 3.5.3).
	class GamepadConnectedEvent final : public Event
	{
	public:
		GamepadConnectedEvent(uint32_t index, std::string name) : m_Index(index), m_Name(std::move(name)) {}

		uint32_t GetIndex() const { return m_Index; }
		// GetGamepadName, not GetName: Event::GetName is the event-name
		// virtual and a same-named accessor would hide it
		// (-Woverloaded-virtual). 03 section 3.5.3 asks for same-name
		// accessors; this is the one field where that is impossible.
		const std::string& GetGamepadName() const { return m_Name; }

		std::string ToString() const override { return fmt::format("GamepadConnected: Index={}, Name={}", m_Index, m_Name); }

		BS_EVENT_CLASS_TYPE(GamepadConnected)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Input | EventCategory::Gamepad)

	private:
		uint32_t m_Index = 0;
		std::string m_Name;
	};

	// A gamepad disconnected (03 section 3.5.3).
	class GamepadDisconnectedEvent final : public Event
	{
	public:
		GamepadDisconnectedEvent(uint32_t index, std::string name) : m_Index(index), m_Name(std::move(name)) {}

		uint32_t GetIndex() const { return m_Index; }
		// GetGamepadName; see the note on GamepadConnectedEvent.
		const std::string& GetGamepadName() const { return m_Name; }

		std::string ToString() const override { return fmt::format("GamepadDisconnected: Index={}, Name={}", m_Index, m_Name); }

		BS_EVENT_CLASS_TYPE(GamepadDisconnected)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Input | EventCategory::Gamepad)

	private:
		uint32_t m_Index = 0;
		std::string m_Name;
	};
}
