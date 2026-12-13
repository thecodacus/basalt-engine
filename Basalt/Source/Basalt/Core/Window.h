// Window, docs/design/03-CoreSystems.md section 3.6.1.
//
// The implementations are Platform/GlfwWindow.h and Platform/HeadlessWindow.h;
// this header exposes no GLFW types (GetNativeWindow returns void*). All
// members are main-thread only, like the rest of the Window API.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Events/Event.h"
#include "Basalt/Core/Result.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace Basalt
{
	// The cursor modes (03 section 3.6.1).
	enum class CursorMode : uint8_t
	{
		Normal = 0,
		Hidden,
		Locked, // hidden + unlimited relative movement, for FPS look
	};

	// The window creation parameters (03 section 3.6.1).
	struct WindowSpecification
	{
		std::string Title = "Basalt";
		// Window (screen) coordinates; 64..16384.
		uint32_t Width = 1600;
		uint32_t Height = 900;
		bool VSync = true;
		// Borderless fullscreen on the window's monitor.
		bool Fullscreen = false;
		bool Resizable = true;
		bool Maximized = false;
		// PNG; empty = no icon. macOS ignores it and uses the bundle icon.
		std::filesystem::path IconPath;
	};

	// The abstract window (03 section 3.6.1).
	class Window
	{
	public:
		using EventCallbackFn = std::function<void(Event&)>;

		virtual ~Window() = default;

		// HeadlessWindow if headless, else GlfwWindow (03 section 3.6.1).
		static Result<Scope<Window>> Create(const WindowSpecification& specification, bool headless);

		// Dispatches pending OS events through the callback.
		virtual void PollEvents() = 0;
		virtual void SetEventCallback(const EventCallbackFn& callback) = 0;

		// Window coordinates.
		virtual uint32_t GetWidth() const = 0;
		virtual uint32_t GetHeight() const = 0;
		// Framebuffer pixels.
		virtual uint32_t GetFramebufferWidth() const = 0;
		virtual uint32_t GetFramebufferHeight() const = 0;
		// OS UI scale per axis (1 = 100 %).
		virtual glm::vec2 GetContentScale() const = 0;

		// Only stored; GraphicsDevice reads IsVSync() every BeginFrame.
		virtual void SetVSync(bool enabled) = 0;
		virtual bool IsVSync() const = 0;

		virtual void SetTitle(const std::string& title) = 0;
		virtual void SetCursorMode(CursorMode mode) = 0;
		virtual CursorMode GetCursorMode() const = 0;
		virtual void SetFullscreen(bool fullscreen) = 0;
		virtual bool IsFullscreen() const = 0;

		virtual bool IsMinimized() const = 0;
		virtual bool IsFocused() const = 0;

		// Windows are created hidden and shown after the first frame
		// (01 section 1.6.3 step 10).
		virtual void Show() = 0;

		virtual bool IsHeadless() const = 0;
		// The GLFWwindow*; nullptr when headless.
		virtual void* GetNativeWindow() const = 0;
	};
}
