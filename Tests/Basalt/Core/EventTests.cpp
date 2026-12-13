// Window event tests, docs/design/03-CoreSystems.md section 3.5.3. The spec
// lists no named test for the event base (M1.5 owns the full set); these
// cover the pieces the M1.6 Window dispatches.

#include "Basalt/Core/Events/WindowEvents.h"

#include <doctest.h>

#include <string>

TEST_SUITE("Unit")
{
	TEST_CASE("Core: window events carry type category and text")
	{
		// The macros generate GetStaticType, GetEventType, GetName and
		// GetCategoryFlags (03 section 3.5.3).
		const Basalt::WindowCloseEvent closeEvent;
		CHECK(closeEvent.GetEventType() == Basalt::EventType::WindowClose);
		CHECK(std::string(closeEvent.GetName()) == "WindowClose");
		CHECK(closeEvent.IsInCategory(Basalt::EventCategory::Application));
		CHECK_FALSE(closeEvent.IsInCategory(Basalt::EventCategory::Input));
		CHECK(closeEvent.ToString() == "WindowClose");

		Basalt::WindowResizeEvent resizeEvent(800, 600);
		CHECK(resizeEvent.GetStaticType() == Basalt::EventType::WindowResize);
		CHECK(resizeEvent.GetWidth() == 800);
		CHECK(resizeEvent.GetHeight() == 600);
		CHECK(resizeEvent.IsInCategory(Basalt::EventCategory::Application));
		// Field-carrying events override ToString as "<Name>: <field>=<value>, ...".
		CHECK(resizeEvent.ToString() == "WindowResize: Width=800, Height=600");

		const Basalt::WindowFocusEvent focusEvent;
		CHECK(focusEvent.GetEventType() == Basalt::EventType::WindowFocus);
		CHECK(std::string(focusEvent.GetName()) == "WindowFocus");

		const Basalt::WindowLostFocusEvent lostFocusEvent;
		CHECK(lostFocusEvent.GetEventType() == Basalt::EventType::WindowLostFocus);

		const Basalt::WindowContentScaleEvent scaleEvent(1.5f, 2.0f);
		CHECK(scaleEvent.GetEventType() == Basalt::EventType::WindowContentScale);
		CHECK(scaleEvent.GetScaleX() == 1.5f);
		CHECK(scaleEvent.GetScaleY() == 2.0f);
		CHECK(scaleEvent.ToString() == "WindowContentScale: ScaleX=1.5, ScaleY=2");

		const Basalt::WindowMinimizeEvent minimizeEvent(true);
		CHECK(minimizeEvent.GetEventType() == Basalt::EventType::WindowMinimize);
		CHECK(minimizeEvent.GetMinimized());
		CHECK(minimizeEvent.ToString() == "WindowMinimize: Minimized=true");

		// Handled starts false and a handler can set it (03 section 3.5.3).
		CHECK_FALSE(resizeEvent.Handled);
		resizeEvent.Handled = true;
		CHECK(resizeEvent.Handled);
	}
}
