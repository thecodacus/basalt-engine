// RuntimeApplication, docs/design/12-Export.md section 12.5.2: the `Application`
// BasaltRuntime runs on. It owns the window (through Application), the graphics
// device, the pak mounts, the audio engine and the asset manager the game's
// paks are read through, and pushes the layer that runs the game.
//
// Steps 1 to 5 -- the command line, the base directory, game.json, logging and
// the crash handler -- happen before this class exists, because the manifest is
// what names the process and its user-data folder.

#pragma once

#include "Basalt/Core/Application.h"
#include "Basalt/Core/Base.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Platform/NativeDialog.h"
#include "Basalt/Project/GameManifest.h"

#include <chrono>
#include <memory>

namespace Basalt
{
	class AudioEngine;
	class GameLayer;
	class GraphicsDevice;
	class RuntimeAssetManager;

	/// The runtime's Application: the manifest, the paks, the device and the
	/// layers that run the game.
	class RuntimeApplication : public Application
	{
	public:
		// `gameDirectory` is step 2's base directory: where game.json and the paks
		// are. `quiet` suppresses the fatal-startup dialogs, which is what
		// --headless and --smoke-test want.
		RuntimeApplication(const ApplicationSpecification& specification, const GameManifest& manifest,
			const std::filesystem::path& gameDirectory, bool quiet);
		~RuntimeApplication() override;

		RuntimeApplication(const RuntimeApplication&) = delete;
		RuntimeApplication& operator=(const RuntimeApplication&) = delete;

	private:
		// One fatal start-up failure: the dialog of 12-Export.md section 12.5.2,
		// the exit code of 01-Architecture.md section 1.9.3 and the log line that
		// says what happened. `file` names the pak D11 is about.
		void Fail(Platform::FatalDialog dialog, const std::string& details, const std::string& file = {});

		// Step 6: `Paks` mounted in order, `Basalt.pak` at `engine://` and the
		// game pak at `assets://`.
		[[nodiscard]] Result<void> MountPaks();

		// Step 10: the paks' asset manager and the built-ins.
		[[nodiscard]] Result<void> InitializeAssets();

		// 12-Export.md section 12.6's verdict, written by Application::Run once the
		// loop has ended: one line on stdout and in the log, and the exit code the
		// exporter reads. Does nothing unless --smoke-test was given.
		void OnRunComplete() override;

		Scope<GraphicsDevice> m_Device;
		// The mounts the shader library, the built-in font and the game's own
		// assets are read through. Declared after the device so it outlives it,
		// and the library holds a pointer into it for the device's lifetime.
		VirtualFileSystem m_FileSystem;
		std::unique_ptr<AudioEngine> m_Audio;
		std::unique_ptr<RuntimeAssetManager> m_Assets;
		// Non-owning: the layer stack owns the layer, and ~Application pops it
		// before the device goes away.
		GameLayer* m_Layer = nullptr;
		// The pak the last mount failure was about, which is what D11 names.
		std::string m_FailedPak;
		// <user directory>/Storage.json, the game's own persistent storage.
		std::filesystem::path m_StoragePath;
		GameManifest m_Manifest;
		std::filesystem::path m_GameDirectory;
		bool m_Quiet = false;
		// When the runtime came up, which is what section 12.6's `seconds=`
		// counts: the start-up is part of what a smoke test measures.
		std::chrono::steady_clock::time_point m_RunStart = std::chrono::steady_clock::now();
	};
} // namespace Basalt
