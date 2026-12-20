// The headless window, docs/design/03-CoreSystems.md section 3.6.1.
//
// Fixed size from the specification, content scale 1, never minimized and
// always focused; PollEvents does nothing and GetNativeWindow is nullptr.

#pragma once

#include "Basalt/Core/Window.h"

#include <string>

namespace Basalt
{
	class HeadlessWindow final : public Window
	{
	public:
		explicit HeadlessWindow(const WindowSpecification& specification);

		void PollEvents() override {}
		void SetEventCallback(const EventCallbackFn& callback) override { m_EventCallback = callback; }

		uint32_t GetWidth() const override { return m_Width; }
		uint32_t GetHeight() const override { return m_Height; }
		uint32_t GetFramebufferWidth() const override { return m_Width; }
		uint32_t GetFramebufferHeight() const override { return m_Height; }
		glm::vec2 GetContentScale() const override { return glm::vec2(1.0f, 1.0f); }

		void SetVSync(bool enabled) override { m_VSync = enabled; }
		bool IsVSync() const override { return m_VSync; }

		void SetTitle(const std::string& title) override { m_Title = title; }
		void SetCursorMode(CursorMode mode) override { m_CursorMode = mode; }
		CursorMode GetCursorMode() const override { return m_CursorMode; }
		void SetFullscreen(bool fullscreen) override { m_Fullscreen = fullscreen; }
		bool IsFullscreen() const override { return m_Fullscreen; }

		// Never minimized, always focused (03 section 3.6.1).
		bool IsMinimized() const override { return false; }
		bool IsFocused() const override { return true; }
		void Show() override {}
		bool IsHeadless() const override { return true; }
		void* GetNativeWindow() const override { return nullptr; }

	private:
		std::string m_Title;
		uint32_t m_Width = 0;
		uint32_t m_Height = 0;
		bool m_VSync = true;
		CursorMode m_CursorMode = CursorMode::Normal;
		bool m_Fullscreen = false;
		EventCallbackFn m_EventCallback;
	};
}
