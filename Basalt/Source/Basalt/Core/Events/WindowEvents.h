// The window event classes, docs/design/03-CoreSystems.md section 3.5.3.
//
// NOTE (M1.5): these are the events the window and the OS deliver today;
// the input events live in InputEvents.h and EventDispatcher in
// EventDispatcher.h.

#pragma once

#include "Basalt/Core/Events/Event.h"

#include <spdlog/fmt/fmt.h>

#include <filesystem>
#include <string>
#include <vector>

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

	// Files were dropped on the window (03 section 3.5.3).
	class FileDropEvent final : public Event
	{
	public:
		explicit FileDropEvent(std::vector<std::filesystem::path> paths) : m_Paths(std::move(paths)) {}

		const std::vector<std::filesystem::path>& GetPaths() const { return m_Paths; }

		std::string ToString() const override
		{
			// NOTE (M1.10): FileSystem::ToUtf8 is the reviewed replacement
			// for the per-path conversions below (14 section 14.3.2).
			std::string joined;
			for (size_t index = 0; index < m_Paths.size(); ++index)
			{
				if (index > 0) joined += ", ";
				const std::u8string text = m_Paths[index].u8string();
				joined.append(reinterpret_cast<const char*>(text.data()), text.size());
			}
			return fmt::format("FileDrop: Paths={}", joined);
		}

		BS_EVENT_CLASS_TYPE(FileDrop)
		BS_EVENT_CLASS_CATEGORY(EventCategory::Application)

	private:
		std::vector<std::filesystem::path> m_Paths;
	};
}
