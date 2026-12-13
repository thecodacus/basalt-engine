// Window event tests, docs/design/03-CoreSystems.md section 3.5.3. The spec
// lists no named test for the event base (M1.5 owns the full set); these
// cover the pieces the M1.6 Window dispatches.

#include "Basalt/Core/Events/EventDispatcher.h"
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

	TEST_CASE("Core: event dispatcher matches type and ors handled")
	{
		// Dispatch returns false for a non-matching type and calls nothing;
		// for a match it casts, ORs the result into Handled and returns true
		// (03 section 3.5.3).
		Basalt::WindowResizeEvent event(800, 600);
		Basalt::EventDispatcher dispatcher(event);

		bool closeHandlerCalled = false;
		const bool closeDispatched = dispatcher.Dispatch<Basalt::WindowCloseEvent>(
			[&closeHandlerCalled](Basalt::WindowCloseEvent&)
			{
				closeHandlerCalled = true;
				return true;
			});
		CHECK_FALSE(closeDispatched);
		CHECK_FALSE(closeHandlerCalled);

		// No CHECK inside the lambda: doctest's assertion locals would nest
		// lexically inside the outer assertion and trip -Wshadow.
		bool resizeHandlerCalled = false;
		uint32_t observedWidth = 0;
		uint32_t observedHeight = 0;
		const bool resizeDispatched = dispatcher.Dispatch<Basalt::WindowResizeEvent>(
			[&resizeHandlerCalled, &observedWidth, &observedHeight](Basalt::WindowResizeEvent& resizeEvent)
			{
				resizeHandlerCalled = true;
				observedWidth = resizeEvent.GetWidth();
				observedHeight = resizeEvent.GetHeight();
				return true;
			});
		CHECK(resizeDispatched);
		CHECK(resizeHandlerCalled);
		CHECK(observedWidth == 800);
		CHECK(observedHeight == 600);
		CHECK(event.Handled);

		// A handler returning false does not clear an existing Handled.
		CHECK(dispatcher.Dispatch<Basalt::WindowResizeEvent>([](Basalt::WindowResizeEvent&) { return false; }));
		CHECK(event.Handled);
	}
}
