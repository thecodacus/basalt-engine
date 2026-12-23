#include "GameLayer.h"

#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Asset/SceneAsset.h"
#include "Basalt/Audio/AudioEngine.h"
#include "Basalt/Core/Application.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Physics/PhysicsSettingsJson.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Scene/SceneSerializer.h"

namespace Basalt
{
	GameLayer::GameLayer(GraphicsDevice& device, Window& window, VirtualFileSystem& fileSystem, RuntimeAssetManager& assets,
		AudioEngine* audio, const GameManifest& manifest, const std::filesystem::path& storagePath)
		: Layer("Game"),
		  m_Manifest(manifest),
		  m_StoragePath(storagePath)
	{
		m_Device = &device;
		m_Window = &window;
		m_FileSystem = &fileSystem;
		m_Assets = &assets;
		m_Audio = audio;

		m_OutputWidth = window.GetFramebufferWidth();
		m_OutputHeight = window.GetFramebufferHeight();
	}

	GameLayer::~GameLayer()
	{
		// Step 13's first half: the session's scripts stop with the scene alive.
		m_Session.reset();
		Basalt::Renderer::SetDebugRenderer(nullptr);
		Basalt::Renderer::SetOverlayRenderer(nullptr);
		m_Renderer.reset();
	}

	Result<void> GameLayer::Start()
	{
		// Step 10: the built-ins and the paks are in place before anything is
		// asked for them, so a scene that draws the default sky finds it.
		SceneRendererSpecification specification;
		specification.OutputWidth = m_OutputWidth;
		specification.OutputHeight = m_OutputHeight;
		specification.DebugName = m_Manifest.Name;
		// The same `Settings.Rendering` the editor's viewport draws with, copied into
		// `game.json` at export: the packed game starts at the preset the project names,
		// with it the shadow map sizes and the PCSS sample counts of 06-Renderer.md
		// section 6.10.6. An unknown name reads as the section's default.
		specification.Quality = m_Manifest.Rendering.Preset();
		// Pass 14 (06-Renderer.md section 6.6.9): the game blits Output to the
		// swapchain, which is what makes the frame visible at all.
		specification.PresentToBackbuffer = true;
		m_Renderer = std::make_unique<SceneRenderer>(*m_Device, *m_Assets, specification);
		// The Lua `Debug` and `UI` modules draw through the frame's renderers, which
		// the facade exposes so the modules need not depend on the view.
		Basalt::Renderer::SetDebugRenderer(&m_Renderer->GetDebug());
		Basalt::Renderer::SetOverlayRenderer(&m_Renderer->GetOverlay());

		// The manifest's `Physics` section, validated at load (12-Export.md
		// section 12.4) and turned into the engine's typed struct here. The
		// collision matrix comes from the physics subsystem so a project and a
		// packed game get the same one (07-Physics.md section 7.9).
		PhysicsSettings physics;
		physics.Gravity = m_Manifest.Physics.Gravity;
		physics.FixedRate = m_Manifest.Physics.FixedRate;
		physics.MaxFixedStepsPerFrame = m_Manifest.Physics.MaxFixedStepsPerFrame;
		physics.Layers = m_Manifest.Physics.Layers;
		physics.MaxBodies = m_Manifest.Physics.MaxBodies;
		physics.MaxBodyPairs = m_Manifest.Physics.MaxBodyPairs;
		physics.MaxContactConstraints = m_Manifest.Physics.MaxContactConstraints;
		physics.TempAllocatorMB = m_Manifest.Physics.TempAllocatorMB;
		physics.WorkerThreads = m_Manifest.Physics.WorkerThreads;
		physics.CollisionMask = BuildCollisionMask(m_Manifest.Physics.Collisions, physics.Layers);

		RuntimeSessionOptions options;
		options.Assets = m_Assets;
		options.Audio = m_Audio;
		options.Physics = physics;
		// 08-Audio.md section 8.8: the manifest's `Audio.MuteWhenUnfocused`, which is
		// the project's own setting copied into `game.json` at export (12-Export.md
		// section 12.4). A game that asks for it goes quiet when its window is not
		// the one with focus, which is what a player expects of a game that is not in
		// front of them.
		options.MuteAudioWhenUnfocused = m_Manifest.Audio.MuteWhenUnfocused;
		// A shipped game is not an editor session and has no test module.
		options.Scripts.EditorSession = false;
		// 12-Export.md section 12.6: a smoke test is the one run whose result has to
		// be the same every time, so `Random` and `math.random` come from the
		// manifest's `SmokeTestSeed` instead of the clock.
		if (m_SmokeTestFrames > 0)
		{
			options.Scripts.Deterministic = true;
			options.Scripts.Seed = m_SmokeTestSeed;
		}
		options.Scripts.TimeBudgetMs = m_Manifest.Scripting.RuntimeTimeBudgetMs;
		options.Scripts.SoftMemoryLimitBytes = static_cast<std::size_t>(m_Manifest.Scripting.SoftMemoryLimitMB) * 1024 * 1024;
		options.Scripts.HardMemoryLimitBytes = static_cast<std::size_t>(m_Manifest.Scripting.HardMemoryLimitMB) * 1024 * 1024;
		options.Scripts.Vfs = m_FileSystem;
		// A game persists to `user://`, not to the project's `.basalt` folder.
		options.Scripts.StoragePath = m_StoragePath;
		m_Session = std::make_unique<RuntimeSession>(options);

		const AssetHandle handle = m_Assets->FindAssetByPath(m_Manifest.StartupScene);
		if (!m_Assets->IsAssetHandleValid(handle))
			return MakeError(ErrorCode::NotFound, "'{}' is not in the game paks", m_Manifest.StartupScene);
		const AssetMetadata* metadata = m_Assets->GetMetadata(handle);
		if (metadata == nullptr || metadata->Type != AssetType::Scene)
			return MakeError(ErrorCode::ValidationFailed, "'{}' is not a scene", m_Manifest.StartupScene);

		const Ref<SceneAsset> sceneAsset = m_Assets->GetAsset<SceneAsset>(handle);
		if (sceneAsset == nullptr) return MakeError(ErrorCode::CorruptAsset, "'{}' could not be decoded", m_Manifest.StartupScene);

		m_Scene = CreateRef<Scene>(metadata->Path);
		if (const Result<void> loaded = SceneSerializer::Deserialize(sceneAsset->GetDocument(), *m_Scene); loaded.IsError())
			return MakeError(ErrorCode::ValidationFailed, "'{}' is not a scene: {}", m_Manifest.StartupScene, loaded.GetError().Message);

		if (const Result<void> started = m_Session->Start(m_Scene); started.IsError()) return Result<void>(started.GetError());

		BS_CORE_INFO_TAG("Runtime", "{} {} started with scene '{}' (engine {})", m_Manifest.Name, m_Manifest.GameVersion,
			m_Manifest.StartupScene, m_Manifest.EngineVersion);
		return {};
	}

	void GameLayer::SetSmokeTest(uint32_t frames, uint64_t seed)
	{
		m_SmokeTestFrames = frames;
		m_SmokeTestSeed = seed;
	}

	void GameLayer::OnEvent(Event& event)
	{
		// The two focus events of 03-CoreSystems.md section 3.5.3 have exactly one
		// consumer between them: the session that holds the game's audio. Everything
		// else about focus is polled, because the input system reads it every frame
		// anyway (03 section 3.4.4).
		if (event.GetEventType() == EventType::WindowFocus)
		{
			m_Session->SetWindowFocused(true);
			return;
		}
		if (event.GetEventType() == EventType::WindowLostFocus)
		{
			m_Session->SetWindowFocused(false);
		}
	}

	void GameLayer::OnUpdate(Timestep ts)
	{
		if (m_Renderer == nullptr) return;

		const uint32_t width = m_Window->GetFramebufferWidth();
		const uint32_t height = m_Window->GetFramebufferHeight();
		if (width == 0 || height == 0)
		{
			// Section 6.2.7: a minimised window has nothing to render.
			return;
		}

		if (!m_Device->BeginFrame()) return;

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

		if (m_Session != nullptr) m_Session->Update(ts);

		// 12-Export.md section 12.6 rule 2: the run ends after N frames, or earlier
		// when the game called Quit itself, which Application has already noticed.
		if (m_SmokeTestFrames > 0 && ++m_SmokeTestFramesRun >= m_SmokeTestFrames) Application::Get().Close();

		if (m_Scene != nullptr) m_Scene->BuildRenderScene(m_RenderScene, m_Assets, width, height);
		m_Renderer->Render(m_RenderScene);

		m_Device->EndFrame();
		m_Device->Present();
	}
} // namespace Basalt
