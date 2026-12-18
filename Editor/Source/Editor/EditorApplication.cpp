#include "EditorApplication.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/Renderer.h"
#include "EditorContext.h"
#include "EditorLayer.h"
#include "ImGui/ImGuiLayer.h"

namespace Basalt::Editor
{
	EditorApplication::EditorApplication(const ApplicationSpecification& specification) : Application(specification)
	{
		// 10 section 10.1.1 step 1: the engine scheme is mounted at the executable
		// directory, so engine assets and the editor's own resources resolve the same
		// way from a build tree and from an installed one.
		const Result<void> mounted = m_FileSystem.MountDirectory("engine", PlatformUtils::GetExecutableDirectory(), false);
		BS_CORE_VERIFY(
			mounted.IsOk(), "Could not mount the engine scheme: {}", mounted.IsError() ? mounted.GetError().Message : "unknown error");

		GraphicsDeviceSpecification deviceSpecification;
		deviceSpecification.EnableValidation = GetSpecification().EnableVulkanValidation;

		if (GetSpecification().NullGpu)
		{
			BS_CORE_INFO_TAG("Editor", "Null GPU: the editor runs without a Vulkan device");
		}
		else
		{
			Result<Scope<GraphicsDevice>> device = GraphicsDevice::Create(GetWindow(), deviceSpecification);
			BS_CORE_VERIFY(
				device.IsOk(), "Could not create the graphics device: {}", device.IsError() ? device.GetError().Message : "unknown error");
			m_Device = std::move(device).GetValue();
		}

		// Section 6.1.7 step 2: the shader library, the pipeline cache and the
		// built-in textures. The viewport of section 10.3.1 renders through a
		// SceneRenderer, and that is what these are for. A null GPU has no device to
		// initialise them with, and a headless editor renders nothing at all.
		if (m_Device != nullptr)
		{
			const Result<void> renderer = Renderer::Initialize(*m_Device, m_FileSystem);
			BS_CORE_VERIFY(renderer.IsOk(), "Could not initialise the renderer: {}",
				renderer.IsError() ? renderer.GetError().Message : "unknown error");
		}

		// Section 10.1.2: the worker pool lives as long as the editor context
		// that hands tasks to it, and the context is owned by the layer.
		unsigned int hardware = std::max(1U, std::thread::hardware_concurrency());
		m_Pool = std::make_unique<ThreadPool>(std::max(1U, hardware - 1));

		// 10 section 10.1: there is no ImGui in --headless, and a null GPU has no
		// device to draw it with either.
		ImGuiLayer* imguiLayer = nullptr;
		if (!GetSpecification().Headless && m_Device != nullptr)
		{
			Scope<ImGuiLayer> imGui = CreateScope<ImGuiLayer>(*m_Device, GetWindow(), m_FileSystem);
			imguiLayer = imGui.get();
			// An overlay: the ImGui layer draws on top of everything, and nothing
			// updates it (EditorLayer drives its frame, section 10.1.1 step 9).
			PushOverlay(std::move(imGui));
			m_ImGuiLayer = imguiLayer;
		}

		Scope<EditorLayer> layer = CreateScope<EditorLayer>(*m_Pool, m_Device.get(), imguiLayer, &m_FileSystem);
		// The layer stack keeps the only owner afterwards; m_EditorLayer only
		// observes it so the destructor can pop the layer.
		m_EditorLayer = layer.get();
		PushLayer(std::move(layer));
	}

	EditorApplication::~EditorApplication()
	{
		// Section 10.1.1 steps 1-8: the layer runs the shutdown order from its
		// OnDetach, before the device and the pool it borrowed go away. The ImGui
		// layer goes first: it holds the shader library and the device handles.
		if (m_ImGuiLayer != nullptr)
		{
			Scope<Layer> popped = PopLayer(m_ImGuiLayer);
			BS_CORE_ASSERT(popped.get() == m_ImGuiLayer, "PopLayer refused to remove the ImGui layer");
			m_ImGuiLayer = nullptr;
		}
		if (m_EditorLayer != nullptr)
		{
			Scope<Layer> popped = PopLayer(m_EditorLayer);
			BS_CORE_ASSERT(popped.get() == m_EditorLayer, "PopLayer refused to remove the editor layer");
			m_EditorLayer = nullptr;
		}
		// The renderer goes before the device it borrowed (section 6.1.7).
		Renderer::Shutdown();
		m_Device.reset();
		m_Pool.reset();
	}

	EditorLayer& EditorApplication::GetEditorLayer()
	{
		BS_CORE_ASSERT(m_EditorLayer != nullptr, "The editor layer does not exist yet");
		return *m_EditorLayer;
	}

	bool EditorApplication::IsProjectOpen()
	{
		return m_EditorLayer != nullptr && m_EditorLayer->GetContext().IsProjectOpen();
	}
} // namespace Basalt::Editor
