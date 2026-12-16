#include "EditorApplication.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "EditorContext.h"
#include "EditorLayer.h"

namespace Basalt::Editor
{
	EditorApplication::EditorApplication(const ApplicationSpecification& specification) : Application(specification)
	{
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

		// Section 10.1.2: the worker pool lives as long as the editor context
		// that hands tasks to it, and the context is owned by the layer.
		unsigned int hardware = std::max(1U, std::thread::hardware_concurrency());
		m_Pool = std::make_unique<ThreadPool>(std::max(1U, hardware - 1));

		Scope<EditorLayer> layer = CreateScope<EditorLayer>(*m_Pool, m_Device.get());
		// The layer stack keeps the only owner afterwards; m_EditorLayer only
		// observes it so the destructor can pop the layer.
		m_EditorLayer = layer.get();
		PushLayer(std::move(layer));
	}

	EditorApplication::~EditorApplication()
	{
		// Section 10.1.1 steps 1-8: the layer runs the shutdown order from its
		// OnDetach, before the device and the pool it borrowed go away.
		if (m_EditorLayer != nullptr)
		{
			Scope<Layer> popped = PopLayer(m_EditorLayer);
			BS_CORE_ASSERT(popped.get() == m_EditorLayer, "PopLayer refused to remove the editor layer");
			m_EditorLayer = nullptr;
		}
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
