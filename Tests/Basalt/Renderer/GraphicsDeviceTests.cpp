// GraphicsDevice tests, docs/design/06-Renderer.md section 6.2. The named
// test comes from docs/design/13-Testing.md: a headless device is created with
// validation and ten empty frames run, with no validation error logged. These
// need a Vulkan device (lavapipe is enough), so they live in the Gpu suite.

#include "Basalt/Renderer/GraphicsDevice.h"

#include "Basalt/Core/Window.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <utility>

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
}
