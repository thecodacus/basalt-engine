// GraphicsDevice, docs/design/06-Renderer.md section 6.2.
//
// The Vulkan and NVRHI device: the instance, the physical-device choice, the
// logical device, the NVRHI device (with its optional validation wrapper) and
// the debug messenger. All operations are main-thread only (06 section 6.1.6).
//
// The Vulkan types stay behind the pimpl (Impl, defined in the .cpp) so this
// header exposes only nvrhi's API-agnostic types. Exactly one translation unit
// (GraphicsDevice.cpp) owns the vulkan.hpp dynamic dispatcher storage (06
// section 6.2.2).

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <functional>
#include <string>

namespace Basalt
{
	class Window;

	// The GraphicsDevice::Create parameters (06 section 6.2.1).
	struct GraphicsDeviceSpecification
	{
		bool EnableValidation = false;
		int32_t PreferredGpuIndex = -1;
		std::string ApplicationName = "Basalt";
	};

	// Information about the chosen physical device, filled at creation and
	// read-only afterwards (06 section 6.2.1).
	struct GpuInfo
	{
		std::string Name;
		std::string DriverVersion;
		uint32_t VendorID = 0;
		uint32_t ApiVersion = 0;
		uint64_t DeviceLocalMemoryBytes = 0;
		bool IsDiscrete = false;
		bool SupportsWireframe = false;
	};

	// The graphics device (06 section 6.2). Create is the only way to obtain
	// one; the window is non-owning and must outlive the device.
	class GraphicsDevice
	{
		struct Impl;

	public:
		static constexpr uint32_t FramesInFlight = 2;

		GraphicsDevice(const GraphicsDevice&) = delete;
		GraphicsDevice& operator=(const GraphicsDevice&) = delete;
		GraphicsDevice(GraphicsDevice&&) = delete;
		GraphicsDevice& operator=(GraphicsDevice&&) = delete;

		~GraphicsDevice();

		// Creates the device for `window`; window.IsHeadless() selects the
		// headless path (06 section 6.2.8). Errors follow 06 section 6.16.
		static Result<Scope<GraphicsDevice>> Create(Window& window, const GraphicsDeviceSpecification& specification);

		// The frame protocol (06 section 6.2.7). BeginFrame returns false when
		// this frame must not render (minimised window, zero-size framebuffer);
		// the caller then skips rendering, EndFrame and Present for it.
		bool BeginFrame();
		void EndFrame();
		void Present();
		void SetFrameBeginCallback(std::function<void(uint32_t frameInFlightIndex)> callback);

		void WaitIdle();

		// The validation-wrapped device when validation is on (06 section 6.2.5).
		nvrhi::IDevice* GetDevice() const;

		// The current swapchain image when windowed (the image acquired by the
		// current frame's BeginFrame), or the headless backbuffer (06 sections
		// 6.2.6 and 6.2.8).
		nvrhi::ITexture* GetBackbuffer() const;
		nvrhi::IFramebuffer* GetBackbufferFramebuffer() const;
		// The swapchain surface format when windowed, RGBA8_UNORM headless.
		nvrhi::Format GetBackbufferFormat() const;
		// The swapchain extent when windowed, the backbuffer size headless.
		uint32_t GetBackbufferWidth() const;
		uint32_t GetBackbufferHeight() const;

		// The frame index starts at 0 and increments in Present (06 section 6.2.1).
		uint32_t GetFrameIndex() const;
		uint32_t GetFrameInFlightIndex() const;

		const GpuInfo& GetGpuInfo() const;
		bool IsHeadless() const;

		// Public so CreateScope's make_unique can reach it; Impl is a private,
		// incomplete type outside the .cpp, so no one but Create can build one.
		explicit GraphicsDevice(Scope<Impl> impl);

	private:
		Scope<Impl> m_Impl;
	};
}
