// The GLFW-backed window, docs/design/03-CoreSystems.md section 3.6.1.
//
// GLFW stays out of this header: GLFWwindow is forward-declared and
// GetNativeWindow returns void*, so consumers of Basalt do not inherit the
// GLFW compile cost (glfw is linked PRIVATE into Basalt).

#pragma once

#include "Basalt/Core/Window.h"

#include <string>

struct GLFWwindow;

namespace Basalt
{
	// The GLFW window implementation. All members are main-thread only; the
	// GLFW callbacks run on the main thread during PollEvents.
	class GlfwWindow final : public Window
	{
	public:
		~GlfwWindow() override;

		GlfwWindow(const GlfwWindow&) = delete;
		void operator=(const GlfwWindow&) = delete;

		// Initialises GLFW once per process and creates the window hidden
		// (GLFW_VISIBLE is false). Failure is a DeviceError
		// (03 section 3.6.1); prefer this over the constructor.
		static Result<Scope<GlfwWindow>> Create(const WindowSpecification& specification);

		// Wraps an existing GLFWwindow; Create is the reviewed way in.
		GlfwWindow(GLFWwindow* window, const WindowSpecification& specification);

		void PollEvents() override;
		void SetEventCallback(const EventCallbackFn& callback) override { m_EventCallback = callback; }

		uint32_t GetWidth() const override;
		uint32_t GetHeight() const override;
		uint32_t GetFramebufferWidth() const override;
		uint32_t GetFramebufferHeight() const override;
		glm::vec2 GetContentScale() const override;

		void SetVSync(bool enabled) override { m_VSync = enabled; }
		bool IsVSync() const override { return m_VSync; }

		void SetTitle(const std::string& title) override;
		void SetCursorMode(CursorMode mode) override;
		CursorMode GetCursorMode() const override { return m_CursorMode; }
		void SetFullscreen(bool fullscreen) override;
		bool IsFullscreen() const override { return m_Fullscreen; }

		bool IsMinimized() const override;
		bool IsFocused() const override;
		void Show() override;
		bool IsHeadless() const override { return false; }
		void* GetNativeWindow() const override { return m_Window; }

		// The input callbacks of 03 section 3.5.3: a key, a character, a mouse
		// button, the cursor position and the wheel become the engine's events and
		// reach the window's callback like every other event does. They are registered
		// on the window in the constructor.
		//
		// Public because GLFW cannot synthesize an OS event -- there is no API that
		// posts a key -- so a test that has to cover the translation and the input
		// pipeline behind it calls the very functions the OS path calls. They take
		// GLFW's own argument values, which is what the OS delivers.
		static void HandleKey(GLFWwindow* window, int key, int scancode, int action, int mods);
		static void HandleChar(GLFWwindow* window, unsigned int codepoint);
		static void HandleMouseButton(GLFWwindow* window, int button, int action, int mods);
		static void HandleCursorPos(GLFWwindow* window, double xPos, double yPos);
		static void HandleScroll(GLFWwindow* window, double xOffset, double yOffset);

	private:
		// The number of live GlfwWindows; glfwTerminate runs when the last
		// one is destroyed and GLFW is initialised again by the next Create
		// (03 section 3.6.1).
		static inline uint32_t s_LiveWindowCount = 0;
		static inline bool s_GlfwInitialized = false;

		// The GLFW callback thunks; they fetch `this` from the window's user
		// pointer and dispatch an event (03 section 3.6.1).
		static void CloseCallbackThunk(GLFWwindow* window);
		static void SizeCallbackThunk(GLFWwindow* window, int width, int height);
		static void FocusCallbackThunk(GLFWwindow* window, int focused);
		static void ContentScaleCallbackThunk(GLFWwindow* window, float scaleX, float scaleY);
		static void IconifyCallbackThunk(GLFWwindow* window, int iconified);

		// Sends the event to the callback when one is set.
		void Dispatch(Event& event);

		GLFWwindow* m_Window = nullptr;
		EventCallbackFn m_EventCallback;
		bool m_VSync = true;
		CursorMode m_CursorMode = CursorMode::Normal;
		bool m_Fullscreen = false;
		// The windowed geometry restored when leaving borderless fullscreen.
		int m_WindowedX = 0;
		int m_WindowedY = 0;
		int m_WindowedWidth = 0;
		int m_WindowedHeight = 0;
	};
}
