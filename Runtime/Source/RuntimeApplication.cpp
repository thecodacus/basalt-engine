#include "RuntimeApplication.h"

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Audio/AudioEngine.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/FileSystem/PakArchive.h"
#include "Basalt/Platform/NativeDialog.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/Renderer.h"
#include "GameLayer.h"
#include "GamePaths.h"

#include <chrono>
#include <cstdio>
#include <format>

namespace Basalt
{
	RuntimeApplication::RuntimeApplication(
		const ApplicationSpecification& specification, const GameManifest& manifest, const std::filesystem::path& gameDirectory, bool quiet)
		: Application(specification),
		  m_Manifest(manifest),
		  m_GameDirectory(gameDirectory),
		  m_Quiet(quiet)
	{
		// Step 6 before step 7's device would be the section's order, but the window
		// belongs to Application and is up by the time this runs; what matters is
		// that the mounts exist before the renderer or anything else reads through
		// them, and both are below.
		if (const Result<void> mounted = MountPaks(); mounted.IsError())
		{
			Fail(Platform::FatalDialog::GameData, mounted.GetError().Message, m_FailedPak);
			return;
		}

		// 10-Editor.md section 10.2.2's `Settings.Rendering.VSync`, copied verbatim into
		// `game.json` at export (12-Export.md section 12.4). The window is what the device
		// asks for the present mode (06-Renderer.md section 6.2.6), so this is set before
		// the swapchain exists rather than after it: a game that asked not to wait for the
		// display is not made to wait for one frame first.
		GetWindow().SetVSync(m_Manifest.Rendering.VSync);

		GraphicsDeviceSpecification deviceSpecification;
		deviceSpecification.EnableValidation = GetSpecification().EnableVulkanValidation;
		deviceSpecification.PreferredGpuIndex = GetSpecification().GpuIndex;

		Result<Scope<GraphicsDevice>> device = GraphicsDevice::Create(GetWindow(), deviceSpecification);
		if (device.IsError())
		{
			// Section 6.16: without a device there is nothing to show, so the
			// process reports it and exits instead of running a frame loop that
			// can only fail.
			BS_CORE_CRITICAL("Graphics device creation failed: {}", device.GetError().Message);
			Fail(Platform::FatalDialog::GraphicsDevice, device.GetError().Message);
			return;
		}
		m_Device = std::move(device).GetValue();

		// Section 6.3.4: the engine facade holds the shader library, the pipeline
		// cache and the built-in fallbacks every SceneRenderer uses. Its blobs are
		// raw entries of Basalt.pak now, which is what step 6 mounted.
		const Result<void> initialized = Renderer::Initialize(*m_Device, m_FileSystem);
		if (initialized.IsError())
		{
			BS_CORE_CRITICAL("the renderer could not be initialised: {}", initialized.GetError().Message);
			Fail(Platform::FatalDialog::GraphicsDevice, initialized.GetError().Message);
			return;
		}

		// Step 9: a game with no sound device still plays, so this is a warning and
		// headless audio rather than a start-up failure.
		m_Audio = std::make_unique<AudioEngine>();
		AudioEngineSpecification audioSpecification;
		audioSpecification.Headless = GetSpecification().Headless || GetSpecification().NullGpu;
		audioSpecification.FileSystem = &m_FileSystem;
		audioSpecification.SampleRate = m_Manifest.Audio.SampleRate;
		audioSpecification.MasterVolume = m_Manifest.Audio.MasterVolume;
		audioSpecification.MusicVolume = m_Manifest.Audio.MusicVolume;
		audioSpecification.SFXVolume = m_Manifest.Audio.SFXVolume;
		audioSpecification.MaxOneShotVoices = m_Manifest.Audio.MaxOneShotVoices;
		if (const Result<void> audio = m_Audio->Initialize(audioSpecification); audio.IsError())
			BS_CORE_WARN_TAG("Audio", "Audio device unavailable: {}; continuing without sound", audio.GetError().Message);

		// Step 4's own folder, mounted writable so the Lua `Storage` module and
		// anything else that writes to `user://` lands beside the log file.
		{
			const std::filesystem::path userDirectory = GameUserDirectory(m_Manifest);
			std::error_code error;
			std::filesystem::create_directories(userDirectory, error);
			const std::string directory = FileSystem::ToUtf8(userDirectory);
			if (error)
				BS_CORE_WARN_TAG("Core", "the user data folder '{}' could not be created: {}", directory, error.message());
			else if (const Result<void> mounted = m_FileSystem.MountDirectory("user", userDirectory, true); mounted.IsError())
				BS_CORE_WARN_TAG(
					"Core", "the user data folder '{}' could not be mounted at user://: {}", directory, mounted.GetError().Message);
			m_StoragePath = userDirectory / "Storage.json";
		}

		if (const Result<void> assets = InitializeAssets(); assets.IsError())
		{
			Fail(Platform::FatalDialog::GameData, assets.GetError().Message, m_FailedPak);
			return;
		}

		// Step 11: the first scene, and with it the game's scripts.
		Scope<GameLayer> layer =
			CreateScope<GameLayer>(*m_Device, GetWindow(), m_FileSystem, *m_Assets, m_Audio.get(), m_Manifest, m_StoragePath);
		m_Layer = layer.get();
		const uint32_t smokeTestFrames = GetSpecification().SmokeTestFrames;
		if (smokeTestFrames > 0) layer->SetSmokeTest(smokeTestFrames, m_Manifest.SmokeTestSeed);
		const Result<void> started = layer->Start();
		if (started.IsError())
		{
			BS_CORE_ERROR_TAG("Runtime", "the startup scene could not be loaded: {}", started.GetError().Message);
			Fail(Platform::FatalDialog::StartupScene, started.GetError().Message);
			m_Layer = nullptr;
			return;
		}
		PushLayer(std::move(layer));
	}

	void RuntimeApplication::OnRunComplete()
	{
		// 12-Export.md section 12.6. The exporter runs the package with
		// `--smoke-test N` and reads exactly one line off stdout, so this is the
		// only place the verdict is written and it writes it once.
		if (m_Layer == nullptr || !m_Layer->IsSmokeTest()) return;

		const uint32_t frames = m_Layer->GetSmokeTestFramesRun();
		// Rule 3: nothing at Error or Critical during the run. The counter is the
		// log's own, so an expected-error pattern does not hide anything here.
		const uint32_t errors = Log::GetUnexpectedErrorCount();
		// Rule 4: no script instance faulted. The session answers the count without
		// handing sol2 to the runtime.
		const uint32_t faulted = m_Layer->GetSession().GetFaultedScriptCount();

		const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_RunStart).count();
		const bool passed = errors == 0 && faulted == 0;

		std::string line;
		if (passed)
		{
			line = std::format("SMOKE TEST PASSED frames={} seconds={:.2f}", frames, seconds);
		}
		else
		{
			// The first Error or Critical record, which is the one thing that makes a
			// failing smoke test worth reading.
			std::string first = "none";
			if (const LogQueryResult queried = Log::Query(0, LogLevel::Error, 1); !queried.Records.empty())
				first = queried.Records.front().Tag + ": " + queried.Records.front().Message;
			line = std::format("SMOKE TEST FAILED frames={} errors={} faulted={} first=\"{}\"", frames, errors, faulted, first);
		}

		// Section 12.6: one line on stdout, the same line in the log.
		std::fputs((line + "\n").c_str(), stdout);
		BS_CORE_INFO("{}", line);
		Log::Flush();

		// Rules 1, 2 and 5 hold by the time this runs: the start-up completed, the
		// loop ended and the process has not crashed.
		SetExitCode(passed ? 0 : 1);
	}

	RuntimeApplication::~RuntimeApplication()
	{
		if (m_Layer != nullptr)
		{
			PopLayer(m_Layer);
			m_Layer = nullptr;
		}
		// Step 13 in reverse: the scripts have already stopped with the layer, so
		// the audio goes before the asset manager its clips came from.
		m_Audio.reset();
		m_Assets.reset();
		// The facade holds a pointer to the device, so it is torn down first
		// (06-Renderer.md section 6.3.4).
		Renderer::Shutdown();
		m_Device.reset();
	}

	void RuntimeApplication::Fail(Platform::FatalDialog dialog, const std::string& details, const std::string& file)
	{
		BS_CORE_CRITICAL("fatal start-up error: {}", details);
		const std::string logPath = FileSystem::ToUtf8(GetSpecification().LogFile);
		const std::string message = Platform::FatalDialogMessage(dialog, details, logPath, file);
		Platform::ShowStartupFailure(m_Manifest.Name, message, m_Quiet);
		SetExitCode(3);
		Close();
	}

	Result<void> RuntimeApplication::MountPaks()
	{
		// `Basalt.pak` first, so a game pak entry can replace a built-in (the mount
		// order 12-Export.md section 12.4 fixes). Each pak goes to the scheme its
		// name says: the engine one is `engine://`, the rest `assets://`.
		for (const std::string& name : m_Manifest.Paks)
		{
			const std::filesystem::path pakPath = m_GameDirectory / FileSystem::FromUtf8(name);
			m_FailedPak = FileSystem::ToUtf8(pakPath);
			const Result<Ref<PakArchive>> pak = PakArchive::Open(pakPath);
			if (pak.IsError()) return Result<void>(MakeError(pak.GetError().Code, "could not open '{}': {}", name, pak.GetError().Message));
			if (pak.GetValue()->GetFormatVersion() != PakFormatVersion)
				return Result<void>(MakeError(ErrorCode::VersionUnsupported, "Pak format {} is not supported by this runtime (expects {})",
					pak.GetValue()->GetFormatVersion(), PakFormatVersion));

			const std::string_view scheme = name == "Basalt.pak" ? std::string_view{ "engine" } : std::string_view{ "assets" };
			if (const Result<void> mounted = m_FileSystem.MountPak(scheme, pak.GetValue()); mounted.IsError())
				return Result<void>(mounted.GetError());
		}
		return {};
	}

	Result<void> RuntimeApplication::InitializeAssets()
	{
		m_Assets = std::make_unique<RuntimeAssetManager>(m_Device.get(), &m_FileSystem);
		std::vector<std::filesystem::path> pakPaths;
		pakPaths.reserve(m_Manifest.Paks.size());
		for (const std::string& name : m_Manifest.Paks)
			pakPaths.push_back(m_GameDirectory / FileSystem::FromUtf8(name));
		if (const Result<void> initialized = m_Assets->Initialize(pakPaths); initialized.IsError())
			return Result<void>(initialized.GetError());

		// Section 4.9: the built-ins, the default font baked from the engine's own
		// resource through the `engine://` mount Basalt.pak provides.
		BuiltinAssets::Register(*m_Assets, m_Device.get(), &m_FileSystem);
		return {};
	}
} // namespace Basalt
