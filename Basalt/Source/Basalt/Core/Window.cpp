// Window factory, docs/design/03-CoreSystems.md section 3.6.1.

#include "Basalt/Core/Window.h"

#include "Basalt/Platform/GlfwWindow.h"
#include "Basalt/Platform/HeadlessWindow.h"

namespace Basalt
{
	Result<Scope<Window>> Window::Create(const WindowSpecification& specification, bool headless)
	{
		if (headless) return Result<Scope<Window>>(CreateScope<HeadlessWindow>(specification));

		auto window = GlfwWindow::Create(specification);
		if (window.IsError()) return window.GetError();
		return Result<Scope<Window>>(std::move(window).GetValue());
	}
}
