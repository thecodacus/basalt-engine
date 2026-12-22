#include "RuntimeApplication.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/Renderer.h"
#include "DemoSceneLayer.h"

namespace Basalt
{
	RuntimeApplication::RuntimeApplication(const ApplicationSpecification& specification) : Application(specification)
	{
		GraphicsDeviceSpecification deviceSpecification;
		deviceSpecification.EnableValidation = GetSpecification().EnableVulkanValidation;

		Result<Scope<GraphicsDevice>> device = GraphicsDevice::Create(GetWindow(), deviceSpecification);
		if (device.IsError())
		{
			// Section 6.16: without a device there is nothing to show, so the
			// process reports it and exits instead of running a frame loop that
			// can only fail.
			BS_CORE_CRITICAL("Graphics device creation failed: {}", device.IsError() ? device.GetError().Message : "unknown error");
			SetExitCode(4);
			return;
		}
		m_Device = std::move(device).GetValue();

		// Section 6.3.4: the engine facade holds the shader library, the pipeline
		// cache and the built-in fallbacks every SceneRenderer uses. The blobs were
		// staged next to the executable by bs_copy_runtime_files (02-RepoAndBuild.md
		// section 2.2.6), which is the engine mount until paks exist.
		const Result<void> mounted = m_FileSystem.MountDirectory("engine", PlatformUtils::GetExecutableDirectory(), false);
		if (mounted.IsError())
		{
			BS_CORE_CRITICAL("the engine shader directory could not be mounted: {}", mounted.GetError().Message);
			SetExitCode(4);
			return;
		}
		const Result<void> initialized = Renderer::Initialize(*m_Device, m_FileSystem);
		if (initialized.IsError())
		{
			BS_CORE_CRITICAL("the renderer could not be initialised: {}", initialized.GetError().Message);
			SetExitCode(4);
			return;
		}

		if (GetSpecification().CommandLine.Has("demo-scene"))
		{
			// M5.7's manual check (16-ImplementationPlan.md): a lit scene with no
			// paks, blitted to the swapchain. Removed with the flag in M15.3.
			Scope<DemoSceneLayer> layer = CreateScope<DemoSceneLayer>(*m_Device, GetWindow(), m_FileSystem);
			m_Layer = layer.get();
			PushLayer(std::move(layer));
		}
	}

	RuntimeApplication::~RuntimeApplication()
	{
		if (m_Layer != nullptr)
		{
			PopLayer(m_Layer);
			m_Layer = nullptr;
		}
		// The facade holds a pointer to the device, so it is torn down first
		// (06-Renderer.md section 6.3.4).
		Renderer::Shutdown();
		m_Device.reset();
	}
} // namespace Basalt
