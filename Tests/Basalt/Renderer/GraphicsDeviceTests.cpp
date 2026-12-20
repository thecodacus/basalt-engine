// GraphicsDevice tests, docs/design/06-Renderer.md section 6.2. The named
// test comes from docs/design/13-Testing.md: a headless device is created with
// validation and ten empty frames run, with no validation error logged. These
// need a Vulkan device (lavapipe is enough), so they live in the Gpu suite.

#include "Basalt/Renderer/GraphicsDevice.h"

#include "Basalt/Core/Window.h"
#include "Common/TestEnvironment.h"

#include <GLFW/glfw3.h>
#include <doctest.h>

#include <cstdlib>
#include <fstream>
#include <string>
#include <utility>

namespace
{
	// What the driver keeps for a device. Mesa's software rasteriser starts one
	// worker thread per core for every Vulkan device it is handed and stops them
	// when the device is destroyed, so a device that is never destroyed keeps its
	// threads -- and everything the driver allocated for it -- for the whole
	// process. Counting threads is how a leak of that kind shows up from inside a
	// test: nothing else in the engine can see the driver's own allocations.
	int LiveThreadCount()
	{
#if defined(__linux__)
		std::ifstream status("/proc/self/status");
		std::string line;
		while (std::getline(status, line))
			if (line.compare(0, 8, "Threads:") == 0) return std::atoi(line.c_str() + 8);
#endif
		return 0;
	}
} // namespace

TEST_SUITE("Gpu")
{
	TEST_CASE("Renderer: headless device creation")
	{
		// TestEnvironment fails the test on any Error/Critical log the test did
		// not declare (13-Testing.md section 13.2.1), which is exactly the
		// "no validation error is logged" expectation.
		Basalt::Testing::TestEnvironment env;

		Basalt::WindowSpecification windowSpec;
		windowSpec.Title = "GraphicsDeviceTest";
		windowSpec.Width = 1280;
		windowSpec.Height = 720;
		Basalt::Result<Basalt::Scope<Basalt::Window>> windowResult = Basalt::Window::Create(windowSpec, true);
		REQUIRE(windowResult.IsOk());
		Basalt::Scope<Basalt::Window> window = std::move(windowResult).GetValue();

		Basalt::GraphicsDeviceSpecification deviceSpec;
		deviceSpec.EnableValidation = true;

		Basalt::Result<Basalt::Scope<Basalt::GraphicsDevice>> deviceResult = Basalt::GraphicsDevice::Create(*window, deviceSpec);
		REQUIRE(deviceResult.IsOk());
		Basalt::Scope<Basalt::GraphicsDevice> device = std::move(deviceResult).GetValue();

		CHECK(device->GetDevice() != nullptr);
		CHECK(device->IsHeadless());
		CHECK(device->GetBackbuffer() != nullptr);
		CHECK(device->GetBackbufferFramebuffer() != nullptr);
		CHECK(device->GetBackbufferFormat() == nvrhi::Format::RGBA8_UNORM);
		CHECK(device->GetBackbufferWidth() == 1280);
		CHECK(device->GetBackbufferHeight() == 720);
		CHECK_FALSE(device->GetGpuInfo().Name.empty());

		// Ten empty frames run the frame protocol (06-Renderer.md section 6.2.7)
		// without recording any command.
		for (int frame = 0; frame < 10; ++frame)
		{
			REQUIRE(device->BeginFrame());
			device->EndFrame();
			device->Present();
		}
		CHECK(device->GetFrameIndex() == 10);

		device->WaitIdle();
	}

	// 06-Renderer.md section 6.1.7: destroying a device destroys the VkDevice and
	// the VkInstance with it. The driver's own per-device state goes the same way.
	TEST_CASE("Renderer: destroying a device releases the driver's per-device state")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::WindowSpecification windowSpec;
		windowSpec.Title = "GraphicsDeviceLifetimeTest";
		windowSpec.Width = 320;
		windowSpec.Height = 240;
		Basalt::Result<Basalt::Scope<Basalt::Window>> windowResult = Basalt::Window::Create(windowSpec, true);
		REQUIRE(windowResult.IsOk());
		Basalt::Scope<Basalt::Window> window = std::move(windowResult).GetValue();

		Basalt::GraphicsDeviceSpecification deviceSpec;
		deviceSpec.EnableValidation = true;

		constexpr int deviceCount = 6;
#if defined(__linux__)
		const int threadsBefore = LiveThreadCount();
		REQUIRE(threadsBefore > 0);
#endif

		for (int index = 0; index < deviceCount; ++index)
		{
			Basalt::Result<Basalt::Scope<Basalt::GraphicsDevice>> deviceResult = Basalt::GraphicsDevice::Create(*window, deviceSpec);
			REQUIRE_MESSAGE(deviceResult.IsOk(), "a device created after the previous one was destroyed");
			Basalt::Scope<Basalt::GraphicsDevice> device = std::move(deviceResult).GetValue();
			REQUIRE(device->BeginFrame());
			device->EndFrame();
			device->Present();
			device->WaitIdle();
			device.reset();
		}

#if defined(__linux__)
		const int threadsAfter = LiveThreadCount();
		// One thread per device is the allowance: a driver may keep a thread alive
		// until its own bookkeeping finishes. A device that leaks keeps one per
		// core, which on any machine with more than one core is far past this.
		CHECK_MESSAGE(threadsAfter <= threadsBefore + deviceCount, "the driver still holds threads for devices that were destroyed");
#endif
	}

	// The windowed path: a surface and swapchain are created and frames acquire,
	// render and present (06-Renderer.md sections 6.2.6 and 6.2.7). It needs a
	// display server. On a headless runner GLFW cannot initialise, Window::Create
	// reports that as an error and the test completes without exercising the path;
	// a window created on a reachable display that still fails is an unexpected
	// log that TestEnvironment turns into a failure. Resize is covered by the next
	// test; the remaining manual check is the 30 s run under a real window manager
	// on each OS (16-ImplementationPlan.md M2.2).
	TEST_CASE("Renderer: windowed device creation and swapchain")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::WindowSpecification windowSpec;
		windowSpec.Title = "GraphicsDeviceWindowedTest";
		windowSpec.Width = 640;
		windowSpec.Height = 480;
		Basalt::Result<Basalt::Scope<Basalt::Window>> windowResult = Basalt::Window::Create(windowSpec, false);
		if (!windowResult.IsOk()) return; // No display server reachable; nothing to test.
		Basalt::Scope<Basalt::Window> window = std::move(windowResult).GetValue();

		Basalt::GraphicsDeviceSpecification deviceSpec;
		deviceSpec.EnableValidation = true;

		Basalt::Result<Basalt::Scope<Basalt::GraphicsDevice>> deviceResult = Basalt::GraphicsDevice::Create(*window, deviceSpec);
		REQUIRE(deviceResult.IsOk());
		Basalt::Scope<Basalt::GraphicsDevice> device = std::move(deviceResult).GetValue();

		CHECK_FALSE(device->IsHeadless());

		for (int frame = 0; frame < 10; ++frame)
		{
			REQUIRE(device->BeginFrame());
			CHECK(device->GetBackbuffer() != nullptr);
			CHECK(device->GetBackbufferFramebuffer() != nullptr);
			device->EndFrame();
			device->Present();
		}
		CHECK(device->GetFrameIndex() == 10);
		CHECK(device->GetBackbufferWidth() > 0);
		CHECK(device->GetBackbufferHeight() > 0);

		device->WaitIdle();
	}

	// The M2.2 acceptance check, automated: resize repeatedly from code and present
	// frames across every change. glfwSetWindowSize on X11 is a synchronous
	// XResizeWindow + XFlush and the framebuffer size is queried live, so the next
	// BeginFrame sees the new size and recreates the swapchain (06-Renderer.md
	// section 6.2.6). A window that cannot be created (no display server reachable)
	// means there is nothing to test; a resize that triggers a validation error or
	// crash fails the test.
	TEST_CASE("Renderer: windowed swapchain survives repeated resize")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::WindowSpecification windowSpec;
		windowSpec.Title = "GraphicsDeviceResizeTest";
		windowSpec.Width = 640;
		windowSpec.Height = 480;
		Basalt::Result<Basalt::Scope<Basalt::Window>> windowResult = Basalt::Window::Create(windowSpec, false);
		if (!windowResult.IsOk()) return; // No display server reachable; nothing to test.
		Basalt::Scope<Basalt::Window> window = std::move(windowResult).GetValue();

		Basalt::GraphicsDeviceSpecification deviceSpec;
		deviceSpec.EnableValidation = true;

		Basalt::Result<Basalt::Scope<Basalt::GraphicsDevice>> deviceResult = Basalt::GraphicsDevice::Create(*window, deviceSpec);
		REQUIRE(deviceResult.IsOk());
		Basalt::Scope<Basalt::GraphicsDevice> device = std::move(deviceResult).GetValue();

		GLFWwindow* native = static_cast<GLFWwindow*>(window->GetNativeWindow());
		REQUIRE(native != nullptr);

		// All sizes fit the 1280x720 Xvfb screen, so no window manager clamping
		// is involved.
		const std::pair<uint32_t, uint32_t> sizes[] = {
			{ 800,  600 },
            { 320,  240 },
            { 640,  360 },
            { 1280, 720 },
            { 640,  480 }
		};
		for (const auto& [width, height] : sizes)
		{
			glfwSetWindowSize(native, static_cast<int>(width), static_cast<int>(height));
			window->PollEvents();

			// The sizes above are window coordinates, not framebuffer pixels:
			// on a HiDPI display the framebuffer is the window size times the
			// content scale (2x on a Retina Mac, 03-CoreSystems.md section 3.6.1).
			// The swapchain follows the framebuffer pixels (06-Renderer.md
			// section 6.2.6), so the expectation is the window's live framebuffer
			// size, which is also what guards against a window manager clamping.
			int framebufferWidth = 0;
			int framebufferHeight = 0;
			glfwGetFramebufferSize(native, &framebufferWidth, &framebufferHeight);

			// A few frames per size: the first runs the recreation, the rest present
			// on the new swapchain.
			for (int frame = 0; frame < 3; ++frame)
			{
				REQUIRE(device->BeginFrame());
				device->EndFrame();
				device->Present();
			}

			// CHECK_MESSAGE, not INFO plus CHECK: the resize context belongs to
			// each assertion, and an INFO would accumulate across the loop.
			CHECK_MESSAGE(device->GetBackbufferWidth() == static_cast<uint32_t>(framebufferWidth),
				"resize to " << width << "x" << height << " (" << framebufferWidth << "x" << framebufferHeight << " px)");
			CHECK_MESSAGE(device->GetBackbufferHeight() == static_cast<uint32_t>(framebufferHeight),
				"resize to " << width << "x" << height << " (" << framebufferWidth << "x" << framebufferHeight << " px)");
		}

		device->WaitIdle();
	}
}
