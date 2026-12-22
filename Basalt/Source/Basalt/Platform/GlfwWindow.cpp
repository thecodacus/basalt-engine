// The GLFW-backed window implementation, docs/design/03-CoreSystems.md
// section 3.6.1.

#include "Basalt/Platform/GlfwWindow.h"

#include "Basalt/Core/Events/InputEvents.h"
#include "Basalt/Core/Events/WindowEvents.h"
#include "Basalt/Core/Log.h"

// clang-format off
// vulkan.h must precede glfw3.h: GLFW_INCLUDE_NONE leaves
// PFN_vkGetInstanceProcAddr to the real header, and glfwInitVulkanLoader
// is only declared once VK_VERSION_1_0 exists.
#include <vulkan/vulkan.h>
// clang-format on

#include <GLFW/glfw3.h>
#include <stb_image.h>

namespace Basalt
{
	// Logs GLFW errors (03 section 3.6.1).
	static void GlfwErrorCallback(int code, const char* description)
	{
		BS_CORE_ERROR_TAG("Platform", "GLFW error {}: {}", code, description);
	}

#if !defined(BS_PLATFORM_MACOS)
	// NOTE (M1.10): FileSystem::ToUtf8 is the reviewed replacement for the
	// path-to-string conversion below (14 section 14.3.2); until it lands,
	// u8string() gives the UTF-8 bytes on every OS.
	static std::string PathToUtf8(const std::filesystem::path& path)
	{
		const std::u8string utf8 = path.u8string();
		return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
	}

	// Loads the PNG icon and hands it to GLFW (03 section 3.6.1). Failures
	// are warnings: a missing icon never stops the window. macOS ignores
	// IconPath and uses the bundle icon, so the function exists only where
	// it is called.
	static void ApplyIcon(GLFWwindow* window, const std::filesystem::path& iconPath)
	{
		const std::string iconPathText = PathToUtf8(iconPath);
		int width = 0;
		int height = 0;
		unsigned char* pixels = stbi_load(iconPathText.c_str(), &width, &height, nullptr, 4);
		if (pixels == nullptr)
		{
			BS_CORE_WARN_TAG("Platform", "Window icon '{}' could not be loaded", iconPathText);
			return;
		}
		GLFWimage image;
		image.width = width;
		image.height = height;
		image.pixels = pixels;
		glfwSetWindowIcon(window, 1, &image);
		stbi_image_free(pixels);
	}
#endif

	Result<Scope<GlfwWindow>> GlfwWindow::Create(const WindowSpecification& specification)
	{
		if (!s_GlfwInitialized)
		{
#if defined(BS_PLATFORM_MACOS)
			// macOS: GLFW dlopens "libvulkan.1.dylib" by name and only falls
			// back to the app bundle's Frameworks; that search misses the Vulkan
			// SDK lib directory the loader was linked from (06 section 6.2.2).
			// Hand GLFW the loader the engine already links instead.
			glfwInitVulkanLoader(vkGetInstanceProcAddr);
#endif
			if (glfwInit() == GLFW_FALSE)
			{
				const char* description = nullptr;
				glfwGetError(&description);
				return MakeError(
					ErrorCode::DeviceError, "GLFW initialization failed: {}", description != nullptr ? description : "unknown error");
			}
			glfwSetErrorCallback(&GlfwErrorCallback);
			s_GlfwInitialized = true;
		}

		// The hints of section 3.6.1: no API, created hidden, resizable and
		// maximized from the spec, and scaled to the monitor (framebuffer on
		// macOS Retina).
		glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
		glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
		glfwWindowHint(GLFW_RESIZABLE, specification.Resizable ? GLFW_TRUE : GLFW_FALSE);
		glfwWindowHint(GLFW_MAXIMIZED, specification.Maximized ? GLFW_TRUE : GLFW_FALSE);
#if defined(BS_PLATFORM_MACOS)
		glfwWindowHint(GLFW_SCALE_FRAMEBUFFER, GLFW_TRUE);
#else
		glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
#endif

		GLFWwindow* window = glfwCreateWindow(
			static_cast<int>(specification.Width), static_cast<int>(specification.Height), specification.Title.c_str(), nullptr, nullptr);
		if (window == nullptr)
		{
			const char* description = nullptr;
			glfwGetError(&description);
			return MakeError(
				ErrorCode::DeviceError, "GLFW window creation failed: {}", description != nullptr ? description : "unknown error");
		}

		// macOS ignores IconPath and uses the bundle icon (03 section 3.6.1).
#if !defined(BS_PLATFORM_MACOS)
		if (!specification.IconPath.empty()) ApplyIcon(window, specification.IconPath);
#endif

		++s_LiveWindowCount;
		auto result = CreateScope<GlfwWindow>(window, specification);
		if (specification.Fullscreen) result->SetFullscreen(true);
		return Result<Scope<GlfwWindow>>(std::move(result));
	}

	GlfwWindow::GlfwWindow(GLFWwindow* window, const WindowSpecification& specification)
		: m_Window(window),
		  m_VSync(specification.VSync),
		  m_Fullscreen(specification.Fullscreen),
		  m_WindowedWidth(static_cast<int>(specification.Width)),
		  m_WindowedHeight(static_cast<int>(specification.Height))
	{
		glfwSetWindowUserPointer(m_Window, this);
		glfwSetWindowCloseCallback(m_Window, &GlfwWindow::CloseCallbackThunk);
		glfwSetWindowSizeCallback(m_Window, &GlfwWindow::SizeCallbackThunk);
		glfwSetWindowFocusCallback(m_Window, &GlfwWindow::FocusCallbackThunk);
		glfwSetWindowContentScaleCallback(m_Window, &GlfwWindow::ContentScaleCallbackThunk);
		glfwSetWindowIconifyCallback(m_Window, &GlfwWindow::IconifyCallbackThunk);

		// The input callbacks (03 section 3.5.3). The editor installs ImGui's own on
		// top of these with ImGui_ImplGlfw_InitForVulkan(window, true), which stores
		// them and chains to them (10 section 10.1.5), so a key that types into a
		// panel also reaches the game view's input -- which is what Input's viewport
		// and focus gating decide about.
		glfwSetKeyCallback(m_Window, &GlfwWindow::HandleKey);
		glfwSetCharCallback(m_Window, &GlfwWindow::HandleChar);
		glfwSetMouseButtonCallback(m_Window, &GlfwWindow::HandleMouseButton);
		glfwSetCursorPosCallback(m_Window, &GlfwWindow::HandleCursorPos);
		glfwSetScrollCallback(m_Window, &GlfwWindow::HandleScroll);
	}

	GlfwWindow::~GlfwWindow()
	{
		glfwDestroyWindow(m_Window);
		// glfwTerminate runs when the last GlfwWindow is destroyed
		// (03 section 3.6.1).
		if (--s_LiveWindowCount == 0)
		{
			glfwTerminate();
			s_GlfwInitialized = false;
		}
	}

	void GlfwWindow::PollEvents()
	{
		glfwPollEvents();
	}

	void GlfwWindow::CloseCallbackThunk(GLFWwindow* window)
	{
		auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(window));
		if (self == nullptr) return;
		WindowCloseEvent event;
		self->Dispatch(event);
		glfwSetWindowShouldClose(window, GLFW_TRUE);
	}

	void GlfwWindow::SizeCallbackThunk(GLFWwindow* window, int, int)
	{
		auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(window));
		if (self == nullptr) return;
		// Framebuffer pixels; 0x0 when minimized (03 section 3.5.3).
		int framebufferWidth = 0;
		int framebufferHeight = 0;
		glfwGetFramebufferSize(window, &framebufferWidth, &framebufferHeight);
		WindowResizeEvent event(static_cast<uint32_t>(framebufferWidth), static_cast<uint32_t>(framebufferHeight));
		self->Dispatch(event);
	}

	void GlfwWindow::FocusCallbackThunk(GLFWwindow* window, int focused)
	{
		auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(window));
		if (self == nullptr) return;
		if (focused == GLFW_TRUE)
		{
			WindowFocusEvent event;
			self->Dispatch(event);
		}
		else
		{
			WindowLostFocusEvent event;
			self->Dispatch(event);
		}
	}

	void GlfwWindow::ContentScaleCallbackThunk(GLFWwindow* window, float scaleX, float scaleY)
	{
		auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(window));
		if (self == nullptr) return;
		WindowContentScaleEvent event(scaleX, scaleY);
		self->Dispatch(event);
	}

	void GlfwWindow::IconifyCallbackThunk(GLFWwindow* window, int iconified)
	{
		auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(window));
		if (self == nullptr) return;
		WindowMinimizeEvent event(iconified == GLFW_TRUE);
		self->Dispatch(event);
	}

	void GlfwWindow::HandleKey(GLFWwindow* window, int key, int scancode, int action, int mods)
	{
		static_cast<void>(scancode);
		auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(window));
		if (self == nullptr) return;
		// The KeyCode values equal GLFW's (03 section 3.6.2), so the conversion is a
		// cast; a value outside the table is not a key the engine knows.
		if (key < 0 || key >= static_cast<int>(KeyCodeCount)) return;
		const KeyModifiers modifiers = static_cast<KeyModifiers>(mods);
		if (action == GLFW_PRESS || action == GLFW_REPEAT)
		{
			// A held key arrives as one press and then repeats; the engine keeps both
			// as KeyPressed and marks the repeats, so a text field sees one event per
			// character typed and a game can tell a tap from a hold.
			KeyPressedEvent event(static_cast<KeyCode>(key), action == GLFW_REPEAT, modifiers);
			self->Dispatch(event);
		}
		else if (action == GLFW_RELEASE)
		{
			KeyReleasedEvent event(static_cast<KeyCode>(key), modifiers);
			self->Dispatch(event);
		}
	}

	void GlfwWindow::HandleChar(GLFWwindow* window, unsigned int codepoint)
	{
		auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(window));
		if (self == nullptr) return;
		KeyTypedEvent event(static_cast<char32_t>(codepoint));
		self->Dispatch(event);
	}

	void GlfwWindow::HandleMouseButton(GLFWwindow* window, int button, int action, int mods)
	{
		auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(window));
		if (self == nullptr) return;
		if (button < 0 || button >= static_cast<int>(MouseButtonCount)) return;
		const MouseButton mouse = static_cast<MouseButton>(button);
		const KeyModifiers modifiers = static_cast<KeyModifiers>(mods);
		if (action == GLFW_PRESS)
		{
			MouseButtonPressedEvent event(mouse, modifiers);
			self->Dispatch(event);
		}
		else if (action == GLFW_RELEASE)
		{
			MouseButtonReleasedEvent event(mouse, modifiers);
			self->Dispatch(event);
		}
	}

	void GlfwWindow::HandleCursorPos(GLFWwindow* window, double xPos, double yPos)
	{
		auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(window));
		if (self == nullptr) return;
		// GLFW reports window (screen) coordinates and the engine's events carry
		// framebuffer pixels (03 section 3.5.3), which is what a Retina display and a
		// scaled desktop make them differ. A minimized window has no size to scale by.
		int windowWidth = 0;
		int windowHeight = 0;
		int framebufferWidth = 0;
		int framebufferHeight = 0;
		glfwGetWindowSize(window, &windowWidth, &windowHeight);
		glfwGetFramebufferSize(window, &framebufferWidth, &framebufferHeight);
		float scale = 1.0f;
		if (windowWidth > 0 && windowHeight > 0) scale = static_cast<float>(framebufferWidth) / static_cast<float>(windowWidth);
		MouseMovedEvent event(static_cast<float>(xPos) * scale, static_cast<float>(yPos) * scale);
		self->Dispatch(event);
	}

	void GlfwWindow::HandleScroll(GLFWwindow* window, double xOffset, double yOffset)
	{
		auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(window));
		if (self == nullptr) return;
		// Wheel lines, +Y away from the user, which is the unit the events and
		// Input::GetScrollDelta use (03 sections 3.5.3 and 3.6.3).
		MouseScrolledEvent event(static_cast<float>(xOffset), static_cast<float>(yOffset));
		self->Dispatch(event);
	}

	void GlfwWindow::Dispatch(Event& event)
	{
		if (m_EventCallback) m_EventCallback(event);
	}

	uint32_t GlfwWindow::GetWidth() const
	{
		int width = 0;
		int height = 0;
		glfwGetWindowSize(m_Window, &width, &height);
		return static_cast<uint32_t>(width);
	}

	uint32_t GlfwWindow::GetHeight() const
	{
		int width = 0;
		int height = 0;
		glfwGetWindowSize(m_Window, &width, &height);
		return static_cast<uint32_t>(height);
	}

	uint32_t GlfwWindow::GetFramebufferWidth() const
	{
		int width = 0;
		int height = 0;
		glfwGetFramebufferSize(m_Window, &width, &height);
		return static_cast<uint32_t>(width);
	}

	uint32_t GlfwWindow::GetFramebufferHeight() const
	{
		int width = 0;
		int height = 0;
		glfwGetFramebufferSize(m_Window, &width, &height);
		return static_cast<uint32_t>(height);
	}

	glm::vec2 GlfwWindow::GetContentScale() const
	{
		float scaleX = 0.0f;
		float scaleY = 0.0f;
		glfwGetWindowContentScale(m_Window, &scaleX, &scaleY);
		return glm::vec2(scaleX, scaleY);
	}

	void GlfwWindow::SetTitle(const std::string& title)
	{
		glfwSetWindowTitle(m_Window, title.c_str());
	}

	void GlfwWindow::SetCursorMode(CursorMode mode)
	{
		m_CursorMode = mode;
		switch (mode)
		{
			case CursorMode::Normal:
				glfwSetInputMode(m_Window, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
				break;
			case CursorMode::Hidden:
				glfwSetInputMode(m_Window, GLFW_CURSOR, GLFW_CURSOR_HIDDEN);
				break;
			case CursorMode::Locked:
				glfwSetInputMode(m_Window, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
				break;
		}
		// Locked adds raw mouse motion when the platform supports it
		// (03 section 3.6.1).
		const bool rawMotion = mode == CursorMode::Locked && glfwRawMouseMotionSupported() == GLFW_TRUE;
		glfwSetInputMode(m_Window, GLFW_RAW_MOUSE_MOTION, rawMotion ? GLFW_TRUE : GLFW_FALSE);
	}

	void GlfwWindow::SetFullscreen(bool fullscreen)
	{
		if (m_Fullscreen == fullscreen) return;
		m_Fullscreen = fullscreen;
		if (fullscreen)
		{
			glfwGetWindowPos(m_Window, &m_WindowedX, &m_WindowedY);
			glfwGetWindowSize(m_Window, &m_WindowedWidth, &m_WindowedHeight);

			// Borderless: the monitor containing the window centre, at that
			// monitor's video mode; no exclusive mode changes
			// (03 section 3.6.1).
			const int centerX = m_WindowedX + m_WindowedWidth / 2;
			const int centerY = m_WindowedY + m_WindowedHeight / 2;
			int monitorCount = 0;
			GLFWmonitor** monitors = glfwGetMonitors(&monitorCount);
			GLFWmonitor* monitor = nullptr;
			if (monitors != nullptr)
			{
				for (int index = 0; index < monitorCount; ++index)
				{
					int monitorX = 0;
					int monitorY = 0;
					int monitorWidth = 0;
					int monitorHeight = 0;
					glfwGetMonitorWorkarea(monitors[index], &monitorX, &monitorY, &monitorWidth, &monitorHeight);
					if (centerX >= monitorX && centerX < monitorX + monitorWidth && centerY >= monitorY &&
						centerY < monitorY + monitorHeight)
					{
						monitor = monitors[index];
						break;
					}
				}
				if (monitor == nullptr) monitor = monitors[0];
			}
			if (monitor != nullptr)
			{
				const GLFWvidmode* videoMode = glfwGetVideoMode(monitor);
				if (videoMode != nullptr)
					glfwSetWindowMonitor(m_Window, monitor, 0, 0, videoMode->width, videoMode->height, videoMode->refreshRate);
			}
			glfwSetWindowAttrib(m_Window, GLFW_DECORATED, GLFW_FALSE);
		}
		else
		{
			glfwSetWindowMonitor(m_Window, nullptr, m_WindowedX, m_WindowedY, m_WindowedWidth, m_WindowedHeight, 0);
			glfwSetWindowAttrib(m_Window, GLFW_DECORATED, GLFW_TRUE);
		}
	}

	bool GlfwWindow::IsMinimized() const
	{
		return glfwGetWindowAttrib(m_Window, GLFW_ICONIFIED) == GLFW_TRUE;
	}

	bool GlfwWindow::IsFocused() const
	{
		return glfwGetWindowAttrib(m_Window, GLFW_FOCUSED) == GLFW_TRUE;
	}

	void GlfwWindow::Show()
	{
		glfwShowWindow(m_Window);
	}
}
