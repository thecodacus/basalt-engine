// The game manifest of Docs/design/12-Export.md section 12.4, read back: the
// one file an exported game reads for its configuration.
//
// The exporter writes it (Editor/Export/GameManifest.cpp) and the runtime is
// its only other reader. Validation follows 10-Editor.md section 10.2.2's rule
// for the whole engine: nothing is clamped silently, a value outside its range
// is refused with the path and the value that were refused.

#pragma once

#include "Basalt/Core/Input.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Renderer/FrameResources.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Basalt
{
	// `Window` of 12-Export.md section 12.4. `VSync` is not a window key: it is
	// a `Rendering` one.
	struct GameWindowSettings
	{
		std::string Title = "Basalt";
		uint32_t Width = 1280;
		uint32_t Height = 720;
		bool Fullscreen = false;
		bool Resizable = true;
	};

	// `Physics` of 12-Export.md section 12.4. The layer collision matrix is kept
	// as the document the manifest carries, symmetrised (07-Physics.md section
	// 7.9: a layer missing as a key collides with everything).
	struct GamePhysicsSettings
	{
		glm::vec3 Gravity{ 0.0f, -9.81f, 0.0f };
		uint32_t FixedRate = 60;
		uint32_t MaxFixedStepsPerFrame = 5;
		std::vector<std::string> Layers{ "Default", "Static" };
		Json::Document Collisions = Json::Document::object();
		uint32_t MaxBodies = 65536;
		uint32_t MaxBodyPairs = 65536;
		uint32_t MaxContactConstraints = 10240;
		uint32_t TempAllocatorMB = 16;
		// -1 = one worker per core.
		int32_t WorkerThreads = -1;
	};

	struct GameRenderingSettings
	{
		std::string Quality = "Medium";
		bool VSync = true;
		float RenderScale = 1.0f;
		uint32_t MaxShadowedPointLights = 4;

		// The preset the renderer is built with. The loader refuses a name that is not one
		// of the four (12-Export.md section 12.4), so this only ever sees a valid one from a
		// file; a manifest built by hand still gets the section's default rather than a
		// preset out of range.
		[[nodiscard]] FrameQuality Preset() const;
	};

	struct GameAudioSettings
	{
		float MasterVolume = 1.0f;
		float MusicVolume = 1.0f;
		float SFXVolume = 1.0f;
		uint32_t SampleRate = 48000;
		uint32_t MaxOneShotVoices = 64;
		bool MuteWhenUnfocused = true;
	};

	struct GameScriptingSettings
	{
		uint32_t SoftMemoryLimitMB = 512;
		uint32_t HardMemoryLimitMB = 1024;
		uint32_t EditorTimeBudgetMs = 2000;
		// 0 = no budget. The Dist runtime always uses 0 (12-Export.md §12.4).
		uint32_t RuntimeTimeBudgetMs = 10000;
	};

	// The whole manifest. Missing sections keep the documented defaults, which
	// is also what the exporter writes, so a manifest read here is the one that
	// was written.
	struct GameManifest
	{
		std::string Name;
		std::string Company;
		std::string GameVersion;
		std::string Identifier;
		std::string EngineVersion;
		uint32_t FormatVersion = 0;
		uint32_t PakFormatVersion = 1;
		uint64_t SmokeTestSeed = 1;
		std::string StartupScene;
		std::vector<std::string> BuildScenes;
		// Mount order, relative to the base directory: `Basalt.pak` first.
		std::vector<std::string> Paks;

		GameWindowSettings Window;
		GamePhysicsSettings Physics;
		GameRenderingSettings Rendering;
		GameAudioSettings Audio;
		GameScriptingSettings Scripting;

		// `Input.Actions` verbatim (12-Export.md section 12.4). Decoding it into
		// `InputAction` is the input subsystem's job (03-CoreSystems.md section
		// 3.6.4), not the manifest reader's.
		Json::Document Input = Json::Document::object();
	};

	// Parses and validates a manifest. The first problem is returned as
	// ValidationFailed, naming the JSON path and the value it refused.
	[[nodiscard]] Result<GameManifest> ParseGameManifest(std::string_view text, std::string_view sourceName);

	// Reads and parses `<path>`; a file that cannot be read keeps its own error
	// code, a manifest that fails validation returns ValidationFailed.
	[[nodiscard]] Result<GameManifest> LoadGameManifest(const std::filesystem::path& path);
} // namespace Basalt
