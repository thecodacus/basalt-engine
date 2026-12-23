#pragma once

// The project file (`.bsproj`) and the `project.new` skeleton, owned by
// docs/design/10-Editor.md sections 10.2.2 and 10.2.3. The editor consumes it;
// the runtime never sees it (the exporter copies parts of it into `game.json`,
// 12-Export.md section 12.4).

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Input.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Project/InputActions.h"
#include "Basalt/Reflection/EnumTraits.h"
#include "Basalt/Renderer/FrameResources.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	inline constexpr const char* ProjectFormat = "Project";

	// Section 10.2.2's Export table: the signing command is the section's only field,
	// and this is the most the exporter will hand to a shell. The Project Settings
	// panel sizes its buffer from it, so the field can never truncate a value that
	// passed validation.
	inline constexpr std::size_t MaxSigningCommandBytes = 4096;
	inline constexpr uint32_t ProjectFileFormatVersion = 1;

	// The top-level fields of section 10.2.2. Fields equal to their default are
	// omitted when written.
	//
	// NOTE (M9): the `Settings` sections (Window, Input, Physics, Rendering,
	// Audio, Scripting, Test, Export) are kept verbatim here and validated by
	// their own subsystems when those exist. M4.3 only reads and writes the
	// whole object untouched.
	struct ProjectFile
	{
		std::string Name;
		std::string EngineVersion;
		std::string Company = "DefaultCompany";
		std::string GameVersion = "0.1.0";
		std::string BundleIdentifier;
		AssetHandle Icon = AssetHandle(0); // 0 = the engine's default icon
		AssetHandle StartupScene = AssetHandle(0);
		std::vector<AssetHandle> BuildScenes;
		std::vector<AssetHandle> AlwaysInclude;
		Json::Document Settings = Json::Document::object();

		// Pretty-printed, keys in the order of section 10.2.2, defaults omitted
		// when `omitDefaults`.
		[[nodiscard]] Json::Document ToJson(bool omitDefaults = true) const;

		// Validates `Format`, `Version` and `Name`, then fills the fields.
		// Fails with ValidationFailed for a bad name or a missing Name, for a bundle
		// identifier that is not a reverse-DNS name, for a signing command longer than
		// MaxSigningCommandBytes, and VersionTooNew for a newer file version.
		[[nodiscard]] static Result<ProjectFile> FromJson(const Json::Document& document);
	};

	// One open project. `Project::Open` parses the file, `Project::New` writes
	// the skeleton of section 10.2.3 and then opens it.
	class Project
	{
	public:
		// `path` is either the `.bsproj` or the folder that contains it.
		[[nodiscard]] static Result<Ref<Project>> Open(const std::filesystem::path& path);

		// Creates `<directory>/<name>.bsproj`, `Assets/Scenes/Main.scene` and
		// its `.meta`, the empty asset folders, `.gitignore`, `.luarc.json` and
		// `.basalt/`, then opens it. Fails with ValidationFailed when the
		// directory exists and is not empty; on a write failure everything this
		// call created is removed.
		[[nodiscard]] static Result<Ref<Project>> New(const std::filesystem::path& directory, std::string_view name);

		// Section 10.1.2's SaveProject: rewrites this file from `GetFile()`, and
		// returns whether it wrote anything. Nothing changes the file in memory yet
		// outside project.setSettings, so the comparison is with what the project
		// last read or wrote rather than a dirty flag of its own.
		[[nodiscard]] Result<bool> Save();

		// Replaces the in-memory file, which the next Save writes. SetProjectSettingsCommand
		// parses a whole document with ProjectFile::FromJson and hands it over here,
		// so a change is validated before it reaches either memory or disk.
		void SetFile(const ProjectFile& file) { m_File = file; }

		const ProjectFile& GetFile() const { return m_File; }
		const std::filesystem::path& GetFilePath() const { return m_FilePath; }
		const std::filesystem::path& GetDirectory() const { return m_Directory; }
		const std::filesystem::path& GetAssetsDirectory() const { return m_AssetsDirectory; }
		const std::string& GetName() const { return m_File.Name; }

		// Builds an already-open project. Callers use Project::Open and
		// Project::New; this exists so a Project can be created through
		// CreateRef, which needs a public constructor.
		Project(std::filesystem::path filePath, std::filesystem::path directory, ProjectFile file);

	private:
		std::filesystem::path m_FilePath;
		std::filesystem::path m_Directory;
		std::filesystem::path m_AssetsDirectory;
		ProjectFile m_File;
		// The document the file held the last time it was read or written, which is
		// what Save compares against.
		Json::Document m_LastWritten = Json::Document::object();
	};

	// True when `name` matches `^[A-Za-z][A-Za-z0-9 _-]{0,63}$` (section 10.2.2).
	[[nodiscard]] bool IsValidProjectName(std::string_view name);

	// One integer of the project's `Settings` object, by section path:
	// `ReadSettingsInteger(project->GetFile(), { "Test", "Seed" })`. The `Settings`
	// sections are kept verbatim until their own subsystem validates them (the NOTE of
	// section 10.2.2), so a subsystem that needs a single value before its settings
	// type exists reads it here. 0 when the path is absent or is not a number.
	[[nodiscard]] std::uint64_t ReadSettingsInteger(const ProjectFile& file, std::initializer_list<std::string_view> keys);

	// 09-Scripting.md section 9.9's `Settings.Scripting`, read into the three numbers
	// a session is configured with. A value outside its range is clamped with one Warn
	// rather than refused, because the project opened long before a play started and
	// section 10.2.2 validates the sections at load.
	//
	// A hard limit that does not exceed the soft one is raised to soft + 128, which is
	// what section 9.9 says happens, so a session never runs with a hard limit the soft
	// one can never be reached under.
	struct ScriptingProjectSettings
	{
		std::uint32_t SoftMemoryLimitMB = 512;
		std::uint32_t HardMemoryLimitMB = 1024;
		// The watchdog budget of one top-level call, which in the editor is
		// `EditorTimeBudgetMs` of section 9.9. A game reads `RuntimeTimeBudgetMs` out of
		// its `game.json` instead.
		std::uint32_t TimeBudgetMs = 2000;
	};

	[[nodiscard]] ScriptingProjectSettings ReadScriptingSettings(const ProjectFile& file);

	// The project's `Settings.Audio`, 08-Audio.md section 8.7. The three volumes are
	// section 8.6's groups and apply to a running engine as they are read; the sample
	// rate and the one-shot voice count are fixed when the engine initialises, so a
	// change to either costs the editor a re-initialisation rather than a live update.
	// `MuteWhenUnfocused` is a game's setting: it belongs to `game.json` (12-Export.md
	// section 12.4) and to `RuntimeSession::SetWindowFocused`, not to the editor.
	struct AudioProjectSettings
	{
		float MasterVolume = 1.0F;
		float MusicVolume = 1.0F;
		float SFXVolume = 1.0F;
		// [22050, 192000] Hz, the range of 08-Audio.md section 8.1.2.
		std::uint32_t SampleRate = 48000;
		// [8, 256] one-shot voices, the same section.
		std::uint32_t MaxOneShotVoices = 64;
		bool MuteWhenUnfocused = true;
	};

	// Reads `Settings.Audio` into the struct above. A key that is absent or of the wrong
	// JSON type is the default; a volume outside [0, 1] and a rate or voice count outside
	// its range are clamped with one Warn each, which is what section 8.1.2 asks of every
	// entry point into the engine.
	[[nodiscard]] AudioProjectSettings ReadAudioSettings(const ProjectFile& file);

	// The project's `Settings.Rendering`, 10-Editor.md section 10.2.2: exactly the four
	// `RenderSettings` keys of 06-Renderer.md section 6.11, which the exporter copies
	// verbatim into `game.json` (12-Export.md section 12.4).
	//
	// Two of the four have a subsystem the editor can reach, and both are applied every
	// frame the project is open (`ViewportPanel::ApplyProjectRendering`), so a change
	// shows on the next frame and undo takes it back:
	//  - `Quality` is the viewport's `SceneRenderer::SetQuality` -- with it the shadow
	//    map sizes and the PCSS sample counts of section 6.10.6;
	//  - `VSync` is `Window::SetVSync`, and section 6.2.6's device notices the window's
	//    state has moved and recreates the swapchain at the next BeginFrame.
	//
	// `RenderScale` and `MaxShadowedPointLights` have no renderer behind them yet
	// (06-Renderer.md section 6.13.5's NOTEs), so the Project Settings panel names them
	// in a disabled line rather than drawing fields that would change nothing.
	struct RenderingProjectSettings
	{
		// The string `game.json` carries (12-Export.md section 12.4), decoded here.
		FrameQuality Quality = FrameQuality::Medium;
		bool VSync = true;
		// [0.5, 2.0].
		float RenderScale = 1.0F;
		// [0, 4].
		std::uint32_t MaxShadowedPointLights = 4;
	};

	// Reads `Settings.Rendering` into the struct above. A key that is absent, of the wrong
	// JSON type, or a quality name no preset carries is the default, with one Warn for the
	// last two; the render scale and the point-light cap clamp to their ranges with one Warn
	// each, as every other reader of a project section does.
	[[nodiscard]] RenderingProjectSettings ReadRenderingSettings(const ProjectFile& file);

	// The same for one string: `ReadSettingsString(project->GetFile(), { "Export",
	// "SigningCommand" })`. Empty when the path is absent or is not a string.
	[[nodiscard]] std::string ReadSettingsString(const ProjectFile& file, std::initializer_list<std::string_view> keys);

	// The project's `Settings.Input.Actions`, decoded into the engine's own action
	// table. `ValidationFailed` carries the JSON path of the first declaration section
	// 3.6.4 refuses -- an unknown name, a missing or extra key, a threshold outside
	// [0.05, 1], more than 16 bindings, a duplicate or invalid action name -- because
	// that section validates the section at project load: a project whose actions the
	// engine cannot read is refused rather than opened with input that silently does
	// nothing.
	[[nodiscard]] Result<std::vector<InputAction>> ReadInputActions(const ProjectFile& file);
} // namespace Basalt::Editor
