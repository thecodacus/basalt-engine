// The GLFW input path: a key, a character, a mouse button, the cursor position
// and the wheel arriving from the OS become the engine's events, and the input
// system reads them (docs/design/03-CoreSystems.md sections 3.5.3 and 3.6.3).
//
// GLFW has no API that posts an event, so these tests drive the functions the OS
// path calls -- GlfwWindow::HandleKey and its siblings -- with GLFW's own
// argument values, on a window that really exists. What that covers is the
// translation, the event dispatch and the input pipeline behind them; the one
// line it cannot cover is GLFW's own promise to call a registered callback,
// which the manual play-mode check of 16-ImplementationPlan.md M1 covers.
//
// The window needs a display server. On a runner with none the cases complete
// without exercising the path, the same way the windowed GraphicsDevice case
// does; CI runs them under Xvfb (13-Testing.md section 13.8.2) so the path is
// covered there. The check happens before GLFW is initialised, and the reason is
// a leak: GLFW's X11 connection outlives the process on a host with no display
// server too, and under the leak checker of 13-Testing.md section 13.8.2 that
// third-party memory is reported against a test that never opened a window.
//
// Input is process-global, so every case leaves it clean: no actions, no
// injected events, and the viewport of the cases that set one.

#include "Basalt/Core/Events/InputEvents.h"
#include "Basalt/Core/Input.h"
#include "Basalt/Core/Window.h"
#include "Basalt/Platform/GlfwWindow.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

// GLFW's key codes and action values are the argument values the cases pass;
// the build defines GLFW_INCLUDE_NONE, so this header pulls no graphics API.
#include <GLFW/glfw3.h>

#include <cstdlib>
#include <memory>
#include <vector>

using Basalt::Input;

namespace
{
	// Whether GLFW would find a display server to connect to, which is its own
	// decision (3.4 _glfwSelectPlatform): Wayland when WAYLAND_DISPLAY is set,
	// X11 when DISPLAY is, and no platform at all on a Linux host with neither.
	// macOS and Windows always have a window server, so there is nothing to check.
	bool DisplayServerReachable()
	{
#if defined(__linux__)
		return std::getenv("WAYLAND_DISPLAY") != nullptr || std::getenv("DISPLAY") != nullptr;
#else
		return true;
#endif
	}

	// A real window, or null when no display server is reachable. The caller
	// returns from the case when it is null.
	Basalt::Scope<Basalt::Window> CreateTestWindow(const char* title)
	{
		if (!DisplayServerReachable()) return {};
		Basalt::WindowSpecification specification;
		specification.Title = title;
		specification.Width = 640;
		specification.Height = 480;
		Basalt::Result<Basalt::Scope<Basalt::Window>> created = Basalt::Window::Create(specification, false);
		if (!created.IsOk()) return {};
		return std::move(created).GetValue();
	}

	// One action bound to one key, the shape a project's settings carry.
	void SetKeyAction(std::string_view name, Basalt::KeyCode key)
	{
		Basalt::InputBinding binding;
		binding.Type = Basalt::InputBindingType::Key;
		binding.Key = key;
		Basalt::InputAction action;
		action.Name = std::string(name);
		action.Bindings = { binding };
		Input::SetActions({ action });
	}
} // namespace

TEST_SUITE_BEGIN("Unit");
TEST_CASE("Core: a window key event reaches the input system")
{
	Basalt::Testing::TestEnvironment env;
	Basalt::Scope<Basalt::Window> window = CreateTestWindow("InputKeyTest");
	if (window == nullptr)
	{
		INFO("no display server is reachable; the windowed input path is not exercised here");
		return;
	}

	// What Application does with the window's events: they feed the input
	// collector and go to whoever is listening (03 section 3.6.3).
	std::vector<Basalt::EventType> dispatched;
	window->SetEventCallback(
		[&dispatched](Basalt::Event& event)
		{
			Input::OnEvent(event);
			dispatched.push_back(event.GetEventType());
		});

	Input::ClearInjected();
	Input::SetActions({});
	SetKeyAction("Jump", Basalt::KeyCode::W);
	Input::SetViewport(glm::vec2(0.0f), glm::vec2(640.0f, 480.0f), true);
	Input::BeginFrame();

	GLFWwindow* native = static_cast<GLFWwindow*>(window->GetNativeWindow());
	REQUIRE(native != nullptr);

	// A press, held for a second frame, then a release.
	Basalt::GlfwWindow::HandleKey(native, GLFW_KEY_W, 0, GLFW_PRESS, 0);
	CHECK(dispatched.size() == 1);
	CHECK(dispatched.back() == Basalt::EventType::KeyPressed);

	Input::BeginFrame();
	CHECK(Input::IsKeyDown(Basalt::KeyCode::W));
	CHECK(Input::IsKeyPressed(Basalt::KeyCode::W));
	// The action the project bound W to is what a game reads.
	CHECK(Input::IsActionDown("Jump"));
	CHECK(Input::IsActionPressed("Jump"));
	CHECK(Input::GetActionValue("Jump") == doctest::Approx(1.0f));

	Basalt::GlfwWindow::HandleKey(native, GLFW_KEY_W, 0, GLFW_REPEAT, 0);
	Input::BeginFrame();
	// A repeat is still down, and no longer a new press.
	CHECK(Input::IsKeyDown(Basalt::KeyCode::W));
	CHECK_FALSE(Input::IsKeyPressed(Basalt::KeyCode::W));
	CHECK(Input::IsActionDown("Jump"));

	Basalt::GlfwWindow::HandleKey(native, GLFW_KEY_W, 0, GLFW_RELEASE, 0);
	Input::BeginFrame();
	CHECK_FALSE(Input::IsKeyDown(Basalt::KeyCode::W));
	CHECK(Input::IsKeyReleased(Basalt::KeyCode::W));
	CHECK_FALSE(Input::IsActionDown("Jump"));
	CHECK(Input::IsActionReleased("Jump"));

	// A modifier travels with the key, which is how a game tells Ctrl+S from S.
	Basalt::GlfwWindow::HandleKey(native, GLFW_KEY_S, 0, GLFW_PRESS, GLFW_MOD_CONTROL);
	Input::BeginFrame();
	CHECK(Input::GetState().KeysDown.test(static_cast<size_t>(Basalt::KeyCode::S)));

	Basalt::GlfwWindow::HandleKey(native, GLFW_KEY_S, 0, GLFW_RELEASE, GLFW_MOD_CONTROL);
	Input::BeginFrame();

	// A character is a separate event: the key above says which key, this one
	// says what was typed, and a layout maps one to the other.
	dispatched.clear();
	Basalt::GlfwWindow::HandleChar(native, static_cast<unsigned int>(U'é'));
	CHECK(dispatched.size() == 1);
	CHECK(dispatched.back() == Basalt::EventType::KeyTyped);
	Input::BeginFrame();
	CHECK(Input::GetState().TypedText == std::u32string{ U'é' });

	Input::ClearInjected();
	Input::SetActions({});
	Input::SetViewport(glm::vec2(0.0f), glm::vec2(0.0f), true);
}

TEST_CASE("Core: a window mouse and scroll event reaches the input system")
{
	Basalt::Testing::TestEnvironment env;
	Basalt::Scope<Basalt::Window> window = CreateTestWindow("InputMouseTest");
	if (window == nullptr)
	{
		INFO("no display server is reachable; the windowed input path is not exercised here");
		return;
	}

	window->SetEventCallback([](Basalt::Event& event) { Input::OnEvent(event); });

	Input::ClearInjected();
	Input::SetActions({});
	// The game view's rectangle, in the units the input system works in.
	Input::SetViewport(glm::vec2(100.0f, 50.0f), glm::vec2(320.0f, 240.0f), true);
	Input::BeginFrame();

	GLFWwindow* native = static_cast<GLFWwindow*>(window->GetNativeWindow());
	REQUIRE(native != nullptr);

	Basalt::GlfwWindow::HandleMouseButton(native, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, GLFW_MOD_SHIFT);
	Input::BeginFrame();
	CHECK(Input::IsMouseButtonDown(Basalt::MouseButton::Left));
	CHECK(Input::IsMouseButtonPressed(Basalt::MouseButton::Left));

	Basalt::GlfwWindow::HandleMouseButton(native, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, GLFW_MOD_SHIFT);
	Input::BeginFrame();
	CHECK_FALSE(Input::IsMouseButtonDown(Basalt::MouseButton::Left));
	CHECK(Input::IsMouseButtonReleased(Basalt::MouseButton::Left));

	// The cursor position arrives in window coordinates and the engine reports
	// framebuffer pixels relative to the viewport's top-left (03 sections 3.5.3
	// and 3.6.3). Under a display whose scale is 1 the two agree.
	Basalt::GlfwWindow::HandleCursorPos(native, 180.0, 130.0);
	Input::BeginFrame();
	const float scale = static_cast<float>(window->GetFramebufferWidth()) / static_cast<float>(window->GetWidth());
	CHECK(Input::GetMousePosition() == glm::vec2(180.0f * scale - 100.0f, 130.0f * scale - 50.0f));

	Basalt::GlfwWindow::HandleScroll(native, 0.0, 2.0);
	Input::BeginFrame();
	CHECK(Input::GetScrollDelta() == glm::vec2(0.0f, 2.0f));

	Input::ClearInjected();
	Input::SetViewport(glm::vec2(0.0f), glm::vec2(0.0f), true);
}
TEST_SUITE_END;
