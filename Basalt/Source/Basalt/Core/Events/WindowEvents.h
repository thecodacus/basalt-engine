// The window event classes, docs/design/03-CoreSystems.md section 3.5.3.
//
// NOTE (M1.5): FileDropEvent, the input events and EventDispatcher arrive
// with M1.5/M1.7; these six are the ones GlfwWindow dispatches today.

#pragma once

#include "Basalt/Core/Events/Event.h"

#include <spdlog/fmt/fmt.h>

namespace Basalt
{
	// The window was asked to close (03 section 3.5.3).
	class WindowCloseEvent final : public Event
	{
	public:
		BS_EVENT_CLASS_TYPE(WindowClose)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Application)
	};

	// The window was resized; Width and Height are framebuffer pixels and
	// are 0x0 when minimized (03 section 3.5.3).
	class WindowResizeEvent final : public Event
	{
	public:
		WindowResizeEvent(uint32_t width, uint32_t height) : m_Width(width), m_Height(height) {}

		uint32_t GetWidth() const { return m_Width; }
		uint32_t GetHeight() const { return m_Height; }

		std::string ToString() const override { return fmt::format("WindowResize: Width={}, Height={}", m_Width, m_Height); }

		BS_EVENT_CLASS_TYPE(WindowResize)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Application)

	private:
		uint32_t m_Width = 0;
		uint32_t m_Height = 0;
	};

	// The window gained focus (03 section 3.5.3).
	class WindowFocusEvent final : public Event
	{
	public:
		BS_EVENT_CLASS_TYPE(WindowFocus)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Application)
	};

	// The window lost focus (03 section 3.5.3).
	class WindowLostFocusEvent final : public Event
	{
	public:
		BS_EVENT_CLASS_TYPE(WindowLostFocus)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Application)
	};

	// The window's content scale changed (03 section 3.5.3).
	class WindowContentScaleEvent final : public Event
	{
	public:
		WindowContentScaleEvent(float scaleX, float scaleY) : m_ScaleX(scaleX), m_ScaleY(scaleY) {}

		float GetScaleX() const { return m_ScaleX; }
		float GetScaleY() const { return m_ScaleY; }

		std::string ToString() const override { return fmt::format("WindowContentScale: ScaleX={}, ScaleY={}", m_ScaleX, m_ScaleY); }

		BS_EVENT_CLASS_TYPE(WindowContentScale)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Application)

	private:
		float m_ScaleX = 0.0f;
		float m_ScaleY = 0.0f;
	};

	// The window was minimized or restored (03 section 3.5.3).
	class WindowMinimizeEvent final : public Event
	{
	public:
		explicit WindowMinimizeEvent(bool minimized) : m_Minimized(minimized) {}

		bool GetMinimized() const { return m_Minimized; }

		std::string ToString() const override { return fmt::format("WindowMinimize: Minimized={}", m_Minimized); }

		BS_EVENT_CLASS_TYPE(WindowMinimize)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Application)

	private:
		bool m_Minimized = false;
	};
}
