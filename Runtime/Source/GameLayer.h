// The game layer of BasaltRuntime, docs/design/12-Export.md section 12.5.2
// steps 10 to 13: it owns the running `RuntimeSession`, loads the manifest's
// startup scene out of the paks, and renders one `SceneRenderer` per frame the
// way every Basalt view does.
//
// Main-thread only, like every layer.

#pragma once

#include "Basalt/Core/Layer.h"
#include "Basalt/Project/GameManifest.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Scene/RuntimeSession.h"
#include "Basalt/Scene/Scene.h"

#include <cstdint>
#include <filesystem>
#include <memory>

namespace Basalt
{
	class AudioEngine;
	class GraphicsDevice;
	class RuntimeAssetManager;
	class SceneRenderer;
	class Window;
	class VirtualFileSystem;

	class GameLayer : public Layer
	{
	public:
		// Non-owning: RuntimeApplication creates the device and owns the window,
		// and both outlive the layer, which it pops before it tears the device
		// down.
		GameLayer(GraphicsDevice& device, Window& window, VirtualFileSystem& fileSystem, RuntimeAssetManager& assets, AudioEngine* audio,
			const GameManifest& manifest, const std::filesystem::path& storagePath);
		~GameLayer() override;

		GameLayer(const GameLayer&) = delete;
		GameLayer& operator=(const GameLayer&) = delete;

		// Step 11: loads the startup scene and starts the session, which is where
		// the scene's scripts and their `OnCreate` come from. The caller turns a
		// failure into dialog D13 and exit code 3.
		[[nodiscard]] Result<void> Start();

		void OnUpdate(Timestep ts) override;

		[[nodiscard]] RuntimeSession& GetSession() { return *m_Session; }
		[[nodiscard]] const Ref<Scene>& GetScene() const { return m_Scene; }

	private:
		GraphicsDevice* m_Device = nullptr;
		VirtualFileSystem* m_FileSystem = nullptr;
		Window* m_Window = nullptr;
		RuntimeAssetManager* m_Assets = nullptr;
		// Non-owning: RuntimeApplication owns the audio engine and shuts it down
		// after the layers (12-Export.md section 12.5.2 step 13).
		AudioEngine* m_Audio = nullptr;

		std::unique_ptr<RuntimeSession> m_Session;
		std::unique_ptr<SceneRenderer> m_Renderer;

		Ref<Scene> m_Scene;
		RenderScene m_RenderScene;
		GameManifest m_Manifest;
		std::filesystem::path m_StoragePath;

		// The size the renderer was last told about, so SetOutputSize is only
		// called when the window changed.
		uint32_t m_OutputWidth = 0;
		uint32_t m_OutputHeight = 0;
	};
} // namespace Basalt
