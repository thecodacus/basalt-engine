#include "DemoSceneLayer.h"

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Window.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Scene/Components.h"

#include <glm/gtx/quaternion.hpp>

#include <iterator>

namespace Basalt
{
	namespace
	{
		// One primitive of the demo.
		struct DemoItem
		{
			AssetHandle Mesh;
			glm::vec3 Position;
			glm::vec3 Scale;
		};

		// The demo layout: a row of primitives on a ground plane, seen from a
		// camera that looks slightly down on it. BuildScene aims the camera and the
		// sun with glm::quatLookAtLH; see the comments there for the two
		// conventions (section 6.4.4 takes a camera down its own -Z).
		//
		// Every item wears the built-in DefaultLit material: a new asset object
		// reaches a RuntimeAssetManager only through a pak or an importer
		// (04-AssetSystem.md section 4.3.2), and neither exists for a scene the
		// demo builds in code.
		const DemoItem DemoItems[] = {
			{ AssetHandle(BuiltinAssets::MeshSphere),   { -3.0f, 0.5f, 0.0f }, { 1.0f, 1.0f, 1.0f }   },
			{ AssetHandle(BuiltinAssets::MeshCube),     { -1.5f, 0.5f, 0.0f }, { 1.0f, 1.0f, 1.0f }   },
			{ AssetHandle(BuiltinAssets::MeshCapsule),  { 0.0f, 0.5f, 0.0f },  { 1.0f, 1.0f, 1.0f }   },
			{ AssetHandle(BuiltinAssets::MeshCylinder), { 1.5f, 0.5f, 0.0f },  { 1.0f, 1.0f, 1.0f }   },
			{ AssetHandle(BuiltinAssets::MeshCone),     { 3.0f, 0.5f, 0.0f },  { 1.0f, 1.0f, 1.0f }   },
			{ AssetHandle(BuiltinAssets::MeshPlane),    { 0.0f, 0.0f, 0.0f },  { 12.0f, 1.0f, 12.0f } },
		};
	} // namespace

	DemoSceneLayer::DemoSceneLayer(GraphicsDevice& device, Window& window, VirtualFileSystem& fileSystem) : Layer("DemoScene")
	{
		m_Device = &device;
		m_Window = &window;
		m_FileSystem = &fileSystem;
	}

	DemoSceneLayer::~DemoSceneLayer() = default;

	void DemoSceneLayer::OnAttach()
	{
		m_Assets = std::make_unique<RuntimeAssetManager>(m_Device, m_FileSystem);
		// Section 4.9: the built-ins, mesh uploads included, are what the demo
		// draws; no pak is mounted, which is the point of the flag.
		BuiltinAssets::Register(*m_Assets, m_Device, m_FileSystem);

		m_OutputWidth = m_Window->GetFramebufferWidth();
		m_OutputHeight = m_Window->GetFramebufferHeight();

		SceneRendererSpecification specification;
		specification.OutputWidth = m_OutputWidth;
		specification.OutputHeight = m_OutputHeight;
		specification.DebugName = "DemoScene";
		// Pass 14 (06-Renderer.md section 6.6.9): the runtime blits Output to the
		// swapchain, which is what makes the frame visible at all.
		specification.PresentToBackbuffer = true;
		m_Renderer = std::make_unique<SceneRenderer>(*m_Device, *m_Assets, specification);
		// The Lua `Debug` module (09-Scripting.md section 9.6.17) draws through the
		// frame's debug renderer, which the Renderer facade exposes so the module can
		// reach it without the engine depending on the view.
		Basalt::Renderer::SetDebugRenderer(&m_Renderer->GetDebug());
		// The Lua `UI` module (09-Scripting.md section 9.6.16) draws through the frame's
		// overlay renderer, for the same reason.
		Basalt::Renderer::SetOverlayRenderer(&m_Renderer->GetOverlay());

		BuildScene();

		BS_CORE_INFO_TAG("Runtime", "the demo scene is up: {} items at {}x{}", std::size(DemoItems), m_OutputWidth, m_OutputHeight);
	}

	void DemoSceneLayer::OnDetach()
	{
		BS_CORE_INFO_TAG("Runtime", "the demo scene rendered {} frames", m_Frames);
		// Clear the facade's debug renderer before the scene renderer it points into is
		// destroyed, so a late `Debug.Draw*` cannot reach a freed renderer.
		Basalt::Renderer::SetDebugRenderer(nullptr);
		Basalt::Renderer::SetOverlayRenderer(nullptr);
		m_Renderer.reset();
		m_Assets.reset();
	}

	void DemoSceneLayer::OnUpdate(Timestep /*ts*/)
	{
		if (m_Renderer == nullptr)
		{
			return;
		}

		const uint32_t width = m_Window->GetFramebufferWidth();
		const uint32_t height = m_Window->GetFramebufferHeight();
		if (width == 0 || height == 0)
		{
			// Section 6.2.7: a minimised window has nothing to render.
			return;
		}

		if (!m_Device->BeginFrame())
		{
			return;
		}

		if (width != m_OutputWidth || height != m_OutputHeight)
		{
			m_OutputWidth = width;
			m_OutputHeight = height;
			m_Renderer->SetOutputSize(width, height);
		}

		// Section 6.13: the overlay's units are logical pixels, so the display scale
		// comes from the window. This runs before the frame's scripts, which is where
		// a game's UI draws (section 6.13.4).
		m_Renderer->GetOverlay().SetContentScale(m_Window->GetContentScale().y);
		m_Renderer->BeginOverlayFrame();

		m_Scene.BuildRenderScene(m_RenderScene, m_Assets.get(), width, height);
		m_Renderer->Render(m_RenderScene);
		++m_Frames;

		m_Device->EndFrame();
		m_Device->Present();
	}

	void DemoSceneLayer::BuildScene()
	{
		// The camera looks at the row from above and in front of it. A camera looks
		// down its own -Z while glm::quatLookAtLH aims +Z, so the rotation is built
		// from the direction back to the camera rather than the one it looks along.
		Entity camera = m_Scene.CreateEntity("Camera");
		CameraComponent& cameraComponent = camera.AddComponent<CameraComponent>();
		cameraComponent.FieldOfView = 50.0f;
		cameraComponent.ClearColor = glm::vec4(0.05f, 0.06f, 0.08f, 1.0f);
		const glm::vec3 cameraPosition{ 0.0f, 3.0f, 6.0f };
		const glm::vec3 lookAt{ 0.0f, 0.5f, 0.0f };
		camera.GetOrAddComponent<TransformComponent>().Translation = cameraPosition;
		camera.GetOrAddComponent<TransformComponent>().Rotation =
			glm::quatLookAtLH(glm::normalize(cameraPosition - lookAt), glm::vec3(0.0f, 1.0f, 0.0f));
		m_Scene.NotifyTransformChanged(camera);

		// A sun from the upper left, warm like the reference sun of the tests.
		Entity sun = m_Scene.CreateEntity("Sun");
		DirectionalLightComponent& sunComponent = sun.AddComponent<DirectionalLightComponent>();
		sunComponent.Color = glm::vec3(1.0f, 0.97f, 0.92f);
		sunComponent.Intensity = 3.0f;
		sun.GetOrAddComponent<TransformComponent>().Rotation =
			glm::quatLookAtLH(glm::normalize(glm::vec3(0.4f, 0.8f, 0.45f)), glm::vec3(0.0f, 1.0f, 0.0f));
		m_Scene.NotifyTransformChanged(sun);

		const AssetHandle material = AssetHandle(BuiltinAssets::MaterialDefaultLit);

		for (uint32_t index = 0; index < std::size(DemoItems); ++index)
		{
			const DemoItem& item = DemoItems[index];

			Entity entity = m_Scene.CreateEntity("Item" + std::to_string(index));
			TransformComponent& transform = entity.GetOrAddComponent<TransformComponent>();
			transform.Translation = item.Position;
			transform.Scale = item.Scale;
			m_Scene.NotifyTransformChanged(entity);

			MeshComponent& meshComponent = entity.AddComponent<MeshComponent>();
			meshComponent.Mesh = item.Mesh;
			meshComponent.Materials = { material };
		}
	}
} // namespace Basalt
