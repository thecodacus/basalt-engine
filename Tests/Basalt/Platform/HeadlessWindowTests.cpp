// Headless window tests, docs/design/03-CoreSystems.md section 3.6.1. The
// spec lists no named test for M1.6 (manual checks only); these cover the
// headless implementation and the Window::Create factory, which need no
// display.

#include "Basalt/Core/Window.h"

#include <doctest.h>
#include <glm/glm.hpp>

#include <utility>

TEST_SUITE("Unit")
{
	TEST_CASE("Window: headless window reports spec values")
	{
		Basalt::WindowSpecification specification;
		specification.Title = "TestWindow";
		specification.Width = 800;
		specification.Height = 600;
		specification.VSync = false;

		// Window::Create with headless=true gives a HeadlessWindow
		// (03 section 3.6.1).
		Basalt::Result<Basalt::Scope<Basalt::Window>> created = Basalt::Window::Create(specification, true);
		REQUIRE(created.IsOk());
		Basalt::Scope<Basalt::Window> window = std::move(created).GetValue();

		CHECK(window->IsHeadless());
		CHECK(window->GetWidth() == 800);
		CHECK(window->GetHeight() == 600);
		CHECK(window->GetFramebufferWidth() == 800);
		CHECK(window->GetFramebufferHeight() == 600);
		CHECK(window->GetContentScale() == glm::vec2(1.0f, 1.0f));
		CHECK_FALSE(window->IsVSync());
		// Never minimized, always focused (03 section 3.6.1).
		CHECK_FALSE(window->IsMinimized());
		CHECK(window->IsFocused());
		CHECK(window->GetNativeWindow() == nullptr);

		// The setters store (03 section 3.6.1).
		window->SetVSync(true);
		CHECK(window->IsVSync());
		window->SetCursorMode(Basalt::CursorMode::Locked);
		CHECK(window->GetCursorMode() == Basalt::CursorMode::Locked);
		window->SetFullscreen(true);
		CHECK(window->IsFullscreen());

		// PollEvents does nothing: the callback is never called.
		bool callbackCalled = false;
		window->SetEventCallback([&callbackCalled](Basalt::Event&) { callbackCalled = true; });
		window->PollEvents();
		window->Show();
		CHECK_FALSE(callbackCalled);
	}

	TEST_CASE("Window: default specification matches the spec defaults")
	{
		const Basalt::WindowSpecification specification;
		CHECK(specification.Title == "Basalt");
		CHECK(specification.Width == 1600);
		CHECK(specification.Height == 900);
		CHECK(specification.VSync);
		CHECK_FALSE(specification.Fullscreen);
		CHECK(specification.Resizable);
		CHECK_FALSE(specification.Maximized);
		CHECK(specification.IconPath.empty());
	}
}
