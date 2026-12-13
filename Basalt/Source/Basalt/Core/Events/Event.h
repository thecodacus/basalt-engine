// Events, docs/design/03-CoreSystems.md section 3.5.3.
//
// NOTE (M1.5): the rest of the event set (file drop, keyboard, mouse and
// gamepad), EventDispatcher, the layer stack and the Application arrive
// with M1.5 and M1.7; this header carries the base, the two enums and the
// two macros the M1.6 Window already needs, which is why it lands here
// rather than with M1.5.

#pragma once

#include "Basalt/Core/Base.h"

#include <string>

namespace Basalt
{
	// The event type set (03 section 3.5.3).
	enum class EventType : uint8_t
	{
		None = 0,
		WindowClose,
		WindowResize,
		WindowFocus,
		WindowLostFocus,
		WindowContentScale,
		WindowMinimize,
		FileDrop,
		KeyPressed,
		KeyReleased,
		KeyTyped,
		MouseButtonPressed,
		MouseButtonReleased,
		MouseMoved,
		MouseScrolled,
		GamepadConnected,
		GamepadDisconnected,
	};

	// The event category flag enum (03 section 3.5.3).
	enum class EventCategory : uint8_t
	{
		None = 0,
		Application = BIT(0),
		Input = BIT(1),
		Keyboard = BIT(2),
		Mouse = BIT(3),
		MouseButton = BIT(4),
		Gamepad = BIT(5),
	};
	BS_DEFINE_ENUM_FLAG_OPERATORS(EventCategory)

	// The abstract event base (03 section 3.5.3). Events are created and
	// dispatched only on the main thread; cross-thread work uses
	// SubmitToMainThread, never events.
	class Event
	{
	public:
		// Set when a handler consumed the event.
		bool Handled = false;

		virtual ~Event() = default;

		virtual EventType GetEventType() const = 0;
		virtual const char* GetName() const = 0;
		virtual EventCategory GetCategoryFlags() const = 0;

		// The enumerator name by default; event classes with fields override
		// it as "<Name>: <field>=<value>, ...".
		virtual std::string ToString() const { return GetName(); }

		bool IsInCategory(EventCategory category) const { return HasFlag(GetCategoryFlags(), category); }
	};
}

// Defines GetStaticType(), GetEventType() and GetName() (returning "type")
// for an event class (03 section 3.5.3).
#define BS_EVENT_CLASS_TYPE(type)                   \
	static Basalt::EventType GetStaticType()        \
	{                                               \
		return Basalt::EventType::type;             \
	}                                               \
	Basalt::EventType GetEventType() const override \
	{                                               \
		return GetStaticType();                     \
	}                                               \
	const char* GetName() const override            \
	{                                               \
		return #type;                               \
	}

// Defines GetCategoryFlags() for an event class. `category` is any
// EventCategory expression, e.g. `EventCategory::Input |
// EventCategory::Keyboard` (03 section 3.5.3).
#define BS_EVENT_CLASS_CATEGORY(category)                   \
	Basalt::EventCategory GetCategoryFlags() const override \
	{                                                       \
		return (category);                                  \
	}
