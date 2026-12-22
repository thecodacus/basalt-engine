// The temporary `--demo-scene` layer of BasaltRuntime, docs/design/
// 01-Architecture.md section 1.9.2 and 16-ImplementationPlan.md M5.7.
//
// It shows a lit scene with no paks and no project: the built-in primitives of
// 04-AssetSystem.md section 4.9 registered into a RuntimeAssetManager, a sun, a
// camera and one SceneRenderer that blits its Output to the swapchain (pass 14
// of 06-Renderer.md section 6.6.1). It exists to check the frame protocol and
// the post chain on a real window and is removed with the flag in M15.3.
//
// NOTE (spec divergence): section 1.9.2 describes the demo scene as "lit glTF
// models". glTF import is an editor-library importer (cgltf is an editor-only
// dependency, 02-RepoAndBuild.md section 2.3) and BasaltRuntime links no editor
// code, so the demo shows the built-in primitives instead. The lighting, the
// materials and the frame it exercises are the same.
//
// Main-thread only, like every layer.

#pragma once

#include "Basalt/Core/Layer.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Scene/Scene.h"

#include <cstdint>
#include <memory>

namespace Basalt
{
	class GraphicsDevice;
	class RuntimeAssetManager;
	class SceneRenderer;
	class Window;
	class VirtualFileSystem;

	class DemoSceneLayer : public Layer
	{
	public:
		DemoSceneLayer(GraphicsDevice& device, Window& window, VirtualFileSystem& fileSystem);
		~DemoSceneLayer() override;

		DemoSceneLayer(const DemoSceneLayer&) = delete;
		DemoSceneLayer& operator=(const DemoSceneLayer&) = delete;

		void OnAttach() override;
		void OnDetach() override;
		void OnUpdate(Timestep ts) override;

	private:
		// Builds the camera, the sun and the primitives into m_Scene.
		void BuildScene();

		// Non-owning: RuntimeApplication creates the device and owns the window,
		// and both outlive the layer, which it pops before it tears the device
		// down.
		GraphicsDevice* m_Device = nullptr;
		VirtualFileSystem* m_FileSystem = nullptr;
		Window* m_Window = nullptr;

		std::unique_ptr<RuntimeAssetManager> m_Assets;
		std::unique_ptr<SceneRenderer> m_Renderer;

		Scene m_Scene;
		RenderScene m_RenderScene;

		// The size the renderer was last told about, so SetOutputSize is only
		// called when the window changed.
		uint32_t m_OutputWidth = 0;
		uint32_t m_OutputHeight = 0;
		uint32_t m_Frames = 0;
	};
} // namespace Basalt
