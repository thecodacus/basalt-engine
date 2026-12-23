#include "Project.h"

#include "../SceneTemplate.h"
#include "Basalt/Core/Input.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Project/InputActions.h"
#include "Editor/AssetPipeline/AssetMetaFile.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>
#include <cmath>
#include <optional>

namespace Basalt::Editor
{
	std::uint64_t ReadSettingsInteger(const ProjectFile& file, std::initializer_list<std::string_view> keys)
	{
		// `find` rather than `operator[]`: a missing key asserts in a debug build, and
		// every setting is optional.
		const Json::Document* node = &file.Settings;
		for (const std::string_view key : keys)
		{
			if (!node->is_object()) return 0;
			const auto found = node->find(std::string{ key });
			if (found == node->end()) return 0;
			node = &found.value();
		}
		if (!node->is_number_integer()) return 0;
		return static_cast<std::uint64_t>(node->get<long long>());
	}

	// The same walk for one float or one boolean, which is what section 10.2.2's
	// `Settings.Audio` needs: a key that is absent, or there under another type, reads as
	// "not set" rather than as zero or false.
	std::optional<float> ReadSettingsNumber(const ProjectFile& file, std::initializer_list<std::string_view> keys)
	{
		const Json::Document* node = &file.Settings;
		for (const std::string_view key : keys)
		{
			if (!node->is_object()) return std::nullopt;
			const auto found = node->find(std::string{ key });
			if (found == node->end()) return std::nullopt;
			node = &found.value();
		}
		if (!node->is_number()) return std::nullopt;
		return static_cast<float>(node->get<double>());
	}

	std::optional<bool> ReadSettingsFlag(const ProjectFile& file, std::initializer_list<std::string_view> keys)
	{
		const Json::Document* node = &file.Settings;
		for (const std::string_view key : keys)
		{
			if (!node->is_object()) return std::nullopt;
			const auto found = node->find(std::string{ key });
			if (found == node->end()) return std::nullopt;
			node = &found.value();
		}
		if (!node->is_boolean()) return std::nullopt;
		return node->get<bool>();
	}

	namespace
	{
		// One `Settings.Scripting` integer, clamped to section 9.9's range with one Warn
		// when the project asked for something outside it. `fallback` is the section's
		// default and `absent` the value `ReadSettingsInteger` gives a key that is not
		// there, which is also outside every range, so it reads as "not set".
		std::uint32_t ReadClampedSetting(const ProjectFile& file, std::initializer_list<std::string_view> keys, std::uint64_t fallback,
			std::uint64_t lowest, std::uint64_t highest, std::string_view name)
		{
			const std::uint64_t value = ReadSettingsInteger(file, keys);
			if (value == 0) return static_cast<std::uint32_t>(fallback);
			if (value < lowest || value > highest)
			{
				BS_CORE_WARN_TAG("Editor", "Settings.{}: {} is outside [{}, {}]; using {}", name, value, lowest, highest,
					value < lowest ? lowest : highest);
				return static_cast<std::uint32_t>(value < lowest ? lowest : highest);
			}
			return static_cast<std::uint32_t>(value);
		}
	} // namespace

	ScriptingProjectSettings ReadScriptingSettings(const ProjectFile& file)
	{
		ScriptingProjectSettings settings;
		settings.SoftMemoryLimitMB = ReadClampedSetting(
			file, { "Scripting", "SoftMemoryLimitMB" }, settings.SoftMemoryLimitMB, 64, 8192, "Scripting.SoftMemoryLimitMB");
		settings.HardMemoryLimitMB = ReadClampedSetting(
			file, { "Scripting", "HardMemoryLimitMB" }, settings.HardMemoryLimitMB, 128, 16384, "Scripting.HardMemoryLimitMB");
		if (settings.HardMemoryLimitMB <= settings.SoftMemoryLimitMB)
		{
			// Section 9.9: the hard limit has to be reachable above the soft one.
			BS_CORE_WARN_TAG("Editor", "Settings.Scripting.HardMemoryLimitMB: {} does not exceed the soft limit of {}; using {}",
				settings.HardMemoryLimitMB, settings.SoftMemoryLimitMB, settings.SoftMemoryLimitMB + 128);
			settings.HardMemoryLimitMB = settings.SoftMemoryLimitMB + 128;
		}
		// The editor's own session, so the budget is section 9.9's `EditorTimeBudgetMs`;
		// `RuntimeTimeBudgetMs` belongs to a game, which reads it out of `game.json`
		// (12-Export.md section 12.4) rather than out of a project file.
		settings.TimeBudgetMs = ReadClampedSetting(
			file, { "Scripting", "EditorTimeBudgetMs" }, settings.TimeBudgetMs, 100, 60000, "Scripting.EditorTimeBudgetMs");
		return settings;
	}

	namespace
	{
		// One of section 8.6's three volumes: [0, 1], clamped with one Warn outside it. A
		// value of the wrong JSON type is the default, not zero -- a project that says
		// `"MasterVolume": "loud"` is muted by nothing.
		float ReadClampedVolume(
			const ProjectFile& file, std::initializer_list<std::string_view> keys, float fallback, std::string_view name)
		{
			const std::optional<float> read = ReadSettingsNumber(file, keys);
			if (!read.has_value()) return fallback;
			const float value = read.value();
			if (value < 0.0F || value > 1.0F)
			{
				BS_CORE_WARN_TAG("Editor", "Settings.Audio.{}: {} is outside [0, 1]; using {}", name, value, value < 0.0F ? 0.0F : 1.0F);
				return value < 0.0F ? 0.0F : 1.0F;
			}
			return value;
		}
	} // namespace

	AudioProjectSettings ReadAudioSettings(const ProjectFile& file)
	{
		AudioProjectSettings settings;
		settings.MasterVolume = ReadClampedVolume(file, { "Audio", "MasterVolume" }, settings.MasterVolume, "Audio.MasterVolume");
		settings.MusicVolume = ReadClampedVolume(file, { "Audio", "MusicVolume" }, settings.MusicVolume, "Audio.MusicVolume");
		settings.SFXVolume = ReadClampedVolume(file, { "Audio", "SFXVolume" }, settings.SFXVolume, "Audio.SFXVolume");
		// Section 8.1.2's two ranges, the same clamp the engine's own Initialize applies.
		settings.SampleRate = ReadClampedSetting(file, { "Audio", "SampleRate" }, settings.SampleRate, 22050, 192000, "Audio.SampleRate");
		settings.MaxOneShotVoices =
			ReadClampedSetting(file, { "Audio", "MaxOneShotVoices" }, settings.MaxOneShotVoices, 8, 256, "Audio.MaxOneShotVoices");
		if (const std::optional<bool> mute = ReadSettingsFlag(file, { "Audio", "MuteWhenUnfocused" }); mute.has_value())
		{
			settings.MuteWhenUnfocused = mute.value();
		}
		return settings;
	}

	namespace
	{
		// One integer of `Settings`, or nothing when the key is absent or is not a number.
		// `ReadSettingsInteger` answers 0 for both of those, and section 10.2.2's
		// `Rendering.MaxShadowedPointLights` runs from 0, so here zero has to mean zero.
		std::optional<long long> ReadOptionalSettingsInteger(const ProjectFile& file, std::initializer_list<std::string_view> keys)
		{
			const Json::Document* node = &file.Settings;
			for (const std::string_view key : keys)
			{
				if (!node->is_object()) return std::nullopt;
				const auto found = node->find(std::string{ key });
				if (found == node->end()) return std::nullopt;
				node = &found.value();
			}
			if (!node->is_number_integer()) return std::nullopt;
			return node->get<long long>();
		}

		// The same clamp `ReadClampedSetting` applies, for a range that includes zero.
		std::uint32_t ReadClampedCount(const ProjectFile& file, std::initializer_list<std::string_view> keys, std::uint32_t fallback,
			std::uint64_t highest, std::string_view name)
		{
			const std::optional<long long> read = ReadOptionalSettingsInteger(file, keys);
			if (!read.has_value()) return fallback;
			const long long value = read.value();
			if (value < 0 || static_cast<std::uint64_t>(value) > highest)
			{
				BS_CORE_WARN_TAG("Editor", "Settings.{}: {} is outside [0, {}]; using {}", name, value, highest, value < 0 ? 0 : highest);
				return value < 0 ? 0U : static_cast<std::uint32_t>(highest);
			}
			return static_cast<std::uint32_t>(value);
		}

		// One float of `Settings`, clamped to a range with one Warn outside it. The audio
		// volumes have their own [0, 1] reader above; section 10.2.2's `RenderScale` is
		// [0.5, 2.0], so the range is a parameter rather than a rule of this reader.
		float ReadClampedInRange(const ProjectFile& file, std::initializer_list<std::string_view> keys, float fallback, float lowest,
			float highest, std::string_view name)
		{
			const std::optional<float> read = ReadSettingsNumber(file, keys);
			if (!read.has_value()) return fallback;
			const float value = read.value();
			if (value < lowest || value > highest)
			{
				BS_CORE_WARN_TAG("Editor", "Settings.{}: {} is outside [{}, {}]; using {}", name, value, lowest, highest,
					value < lowest ? lowest : highest);
				return value < lowest ? lowest : highest;
			}
			return value;
		}
	} // namespace

	RenderingProjectSettings ReadRenderingSettings(const ProjectFile& file)
	{
		RenderingProjectSettings settings;

		// Section 10.2.2's enum is written as the name `game.json` carries, so the preset
		// the project asks for and the preset an exported game asks for are one string.
		const std::string quality = ReadSettingsString(file, { "Rendering", "Quality" });
		if (!quality.empty() && !Reflection::EnumFromName(quality, settings.Quality))
		{
			BS_CORE_WARN_TAG("Editor", "Settings.Rendering.Quality: '{}' is not one of the four presets; using {}", quality,
				Reflection::EnumName(settings.Quality));
		}

		if (const std::optional<bool> vsync = ReadSettingsFlag(file, { "Rendering", "VSync" }); vsync.has_value())
		{
			settings.VSync = vsync.value();
		}
		settings.RenderScale =
			ReadClampedInRange(file, { "Rendering", "RenderScale" }, settings.RenderScale, 0.5F, 2.0F, "Rendering.RenderScale");
		settings.MaxShadowedPointLights = ReadClampedCount(
			file, { "Rendering", "MaxShadowedPointLights" }, settings.MaxShadowedPointLights, 4, "Rendering.MaxShadowedPointLights");
		return settings;
	}

	std::string ReadSettingsString(const ProjectFile& file, std::initializer_list<std::string_view> keys)
	{
		const Json::Document* node = &file.Settings;
		for (const std::string_view key : keys)
		{
			if (!node->is_object()) return {};
			const auto found = node->find(std::string{ key });
			if (found == node->end()) return {};
			node = &found.value();
		}
		if (!node->is_string()) return {};
		return node->get<std::string>();
	}

	Result<std::vector<InputAction>> ReadInputActions(const ProjectFile& file)
	{
		if (!file.Settings.is_object()) return Result<std::vector<InputAction>>(std::vector<InputAction>{});
		const auto input = file.Settings.find("Input");
		if (input == file.Settings.end()) return Result<std::vector<InputAction>>(std::vector<InputAction>{});
		// The decoder is the engine's (03-CoreSystems.md section 3.6.4), because the
		// runtime decodes the same section out of the exported manifest and a game must
		// not play differently from the editor that made it.
		return ParseInputActions(*input, "Settings.Input");
	}

	bool IsValidProjectName(std::string_view name)
	{
		// ^[A-Za-z][A-Za-z0-9 _-]{0,63}$
		if (name.empty() || name.size() > 64) return false;
		const auto isLetter = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); };
		const auto isRest = [](char c)
		{ return ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ' || c == '_' || c == '-'); };
		if (!isLetter(name.front())) return false;
		for (std::size_t i = 1; i < name.size(); ++i)
			if (!isRest(name[i])) return false;
		return true;
	}

	bool IsValidBundleIdentifier(std::string_view identifier)
	{
		// Section 10.2.2's ^[a-z][a-z0-9-]*(\.[a-z0-9-]+)+$: at least two labels, and
		// only the first one has to start with a letter. Written out rather than
		// compiled, because a pattern is data and this file has no pattern engine.
		const auto isLabelChar = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; };

		std::size_t label = 0;
		std::size_t start = 0;
		while (true)
		{
			const std::size_t dot = identifier.find('.', start);
			const std::size_t end = dot == std::string_view::npos ? identifier.size() : dot;
			const std::string_view part = identifier.substr(start, end - start);
			if (part.empty()) return false;
			if (label == 0 && !(part.front() >= 'a' && part.front() <= 'z')) return false;
			for (const char c : part)
				if (!isLabelChar(c)) return false;
			++label;
			if (dot == std::string_view::npos) break;
			start = dot + 1;
		}
		return label >= 2;
	}

	// Section 10.2.2's Export table, whose only field the exporter hands to a shell
	// (section 12.2 step 9). Length is the rule, because a command of any shape is legal
	// and a very long one is a mistake worth naming at load rather than at export.
	Result<void> ValidateExportSettings(const Json::Document& settings)
	{
		const auto exportSection = settings.find("Export");
		if (exportSection == settings.end() || !exportSection.value().is_object()) return {};
		const auto command = exportSection.value().find("SigningCommand");
		if (command == exportSection.value().end()) return {};

		const Result<std::string> text = Json::ToString(command.value(), "Settings.Export.SigningCommand");
		BS_RETURN_IF_ERROR(text);
		if (text.GetValue().size() > MaxSigningCommandBytes)
			return MakeError(ErrorCode::ValidationFailed, "Settings.Export.SigningCommand is {} bytes; the limit is {}",
				text.GetValue().size(), MaxSigningCommandBytes);
		return {};
	}

	namespace
	{
		// The seven default input actions of section 10.2.3. A binding is
		// { Type, one of Key/Button/Axis, plus Threshold on an axis }.
		Json::Document MakeDefaultActions()
		{
			auto key = [](std::string_view name)
			{
				Json::Document binding = Json::Document::object();
				binding["Type"] = "Key";
				binding["Key"] = std::string(name);
				return binding;
			};
			auto button = [](std::string_view type, std::string_view name)
			{
				Json::Document binding = Json::Document::object();
				binding["Type"] = std::string(type);
				binding["Button"] = std::string(name);
				return binding;
			};
			auto axis = [](std::string_view name, double threshold)
			{
				Json::Document binding = Json::Document::object();
				binding["Type"] = "GamepadAxis";
				binding["Axis"] = std::string(name);
				binding["Threshold"] = threshold;
				return binding;
			};
			auto action = [](std::string_view name, std::initializer_list<Json::Document> bindings)
			{
				Json::Document actionObject = Json::Document::object();
				actionObject["Name"] = std::string(name);
				Json::Document list = Json::Document::array();
				for (const Json::Document& binding : bindings)
					list.push_back(binding);
				actionObject["Bindings"] = std::move(list);
				return actionObject;
			};

			Json::Document actions = Json::Document::array();
			actions.push_back(action("MoveLeft", { key("Left"), key("A"), button("GamepadButton", "DpadLeft"), axis("LeftX", -0.5) }));
			actions.push_back(action("MoveRight", { key("Right"), key("D"), button("GamepadButton", "DpadRight"), axis("LeftX", 0.5) }));
			actions.push_back(action("MoveUp", { key("Up"), key("W"), button("GamepadButton", "DpadUp"), axis("LeftY", 0.5) }));
			actions.push_back(action("MoveDown", { key("Down"), key("S"), button("GamepadButton", "DpadDown"), axis("LeftY", -0.5) }));
			actions.push_back(action("Jump", { key("Space"), button("GamepadButton", "A") }));
			actions.push_back(action("Fire", { button("MouseButton", "Left"), key("LeftControl"), axis("RightTrigger", 0.5) }));
			actions.push_back(action("Pause", { key("Escape"), button("GamepadButton", "Start") }));

			Json::Document input = Json::Document::object();
			input["Actions"] = std::move(actions);

			Json::Document settings = Json::Document::object();
			settings["Input"] = std::move(input);
			return settings;
		}

		// Section 10.2.3 item 4: the empty asset folders.
		constexpr std::array<const char*, 9> AssetFolders = { "Scenes", "Prefabs", "Scripts", "Materials", "Models", "Textures", "HDRIs",
			"Audio", "Fonts" };
	} // namespace

	Json::Document ProjectFile::ToJson(bool omitDefaults) const
	{
		Json::Document document = Json::Document::object();
		document["Format"] = ProjectFormat;
		document["Version"] = ProjectFileFormatVersion;
		document["Name"] = Name;
		if (!omitDefaults || !EngineVersion.empty()) document["EngineVersion"] = EngineVersion;
		if (!omitDefaults || Company != "DefaultCompany") document["Company"] = Company;
		if (!omitDefaults || GameVersion != "0.1.0") document["GameVersion"] = GameVersion;
		if (!omitDefaults || !BundleIdentifier.empty()) document["BundleIdentifier"] = BundleIdentifier;
		if (!omitDefaults || Icon != AssetHandle(0))
			document["Icon"] = Icon == AssetHandle(0) ? Json::Document() : Json::Document(AssetHandleToString(Icon));
		if (!omitDefaults || StartupScene != AssetHandle(0))
			document["StartupScene"] =
				StartupScene == AssetHandle(0) ? Json::Document() : Json::Document(AssetHandleToString(StartupScene));
		if (!omitDefaults || !BuildScenes.empty())
		{
			Json::Document scenes = Json::Document::array();
			for (const AssetHandle handle : BuildScenes)
				scenes.push_back(AssetHandleToString(handle));
			document["BuildScenes"] = std::move(scenes);
		}
		if (!omitDefaults || !AlwaysInclude.empty())
		{
			Json::Document include = Json::Document::array();
			for (const AssetHandle handle : AlwaysInclude)
				include.push_back(AssetHandleToString(handle));
			document["AlwaysInclude"] = std::move(include);
		}
		if (!omitDefaults || !Settings.empty()) document["Settings"] = Settings;
		return document;
	}

	Result<ProjectFile> ProjectFile::FromJson(const Json::Document& document)
	{
		if (!document.is_object()) return MakeError(ErrorCode::ValidationFailed, "Project file is not a JSON object");

		const std::string format =
			document.contains("Format") && document["Format"].is_string() ? document["Format"].get<std::string>() : std::string{};
		if (format != ProjectFormat)
			return MakeError(ErrorCode::ValidationFailed, "Project file has Format '{}', expected '{}'", format, ProjectFormat);

		const Result<uint32_t> version = Json::ToUInt32(document.contains("Version") ? document["Version"] : Json::Document(1), "Version");
		BS_RETURN_IF_ERROR(version);
		if (version.GetValue() > ProjectFileFormatVersion)
			return MakeError(ErrorCode::VersionTooNew, "Project format version {} is newer than this editor supports", version.GetValue());

		ProjectFile file;
		const Result<std::string> name = Json::ToString(document.contains("Name") ? document["Name"] : Json::Document(""), "Name");
		BS_RETURN_IF_ERROR(name);
		file.Name = name.GetValue();
		if (!IsValidProjectName(file.Name)) return MakeError(ErrorCode::ValidationFailed, "Project name '{}' is not valid", file.Name);

		if (document.contains("EngineVersion"))
		{
			const Result<std::string> engineVersion = Json::ToString(document["EngineVersion"], "EngineVersion");
			BS_RETURN_IF_ERROR(engineVersion);
			file.EngineVersion = engineVersion.GetValue();
		}
		if (document.contains("Company"))
		{
			const Result<std::string> company = Json::ToString(document["Company"], "Company");
			BS_RETURN_IF_ERROR(company);
			file.Company = company.GetValue();
		}
		if (document.contains("GameVersion"))
		{
			const Result<std::string> gameVersion = Json::ToString(document["GameVersion"], "GameVersion");
			BS_RETURN_IF_ERROR(gameVersion);
			file.GameVersion = gameVersion.GetValue();
		}
		if (document.contains("BundleIdentifier"))
		{
			const Result<std::string> bundle = Json::ToString(document["BundleIdentifier"], "BundleIdentifier");
			BS_RETURN_IF_ERROR(bundle);
			// Empty means "derive it at export"; anything else is the package's identity
			// in the manifest and in Info.plist, so a name the platforms would refuse is
			// refused here rather than at export.
			if (!bundle.GetValue().empty() && !IsValidBundleIdentifier(bundle.GetValue()))
				return MakeError(ErrorCode::ValidationFailed,
					"BundleIdentifier '{}' is not a reverse-DNS identifier such as 'com.company.game'", bundle.GetValue());
			file.BundleIdentifier = bundle.GetValue();
		}
		if (document.contains("Icon") && !document["Icon"].is_null())
		{
			const Result<UUID> icon = Json::ToUUID(document["Icon"], "Icon");
			BS_RETURN_IF_ERROR(icon);
			file.Icon = icon.GetValue();
		}
		if (document.contains("StartupScene") && !document["StartupScene"].is_null())
		{
			const Result<UUID> startup = Json::ToUUID(document["StartupScene"], "StartupScene");
			BS_RETURN_IF_ERROR(startup);
			file.StartupScene = startup.GetValue();
		}
		if (document.contains("BuildScenes"))
		{
			const Result<std::vector<UUID>> scenes = Json::ToUUIDList(document["BuildScenes"], "BuildScenes");
			BS_RETURN_IF_ERROR(scenes);
			for (const UUID handle : scenes.GetValue())
				file.BuildScenes.push_back(handle);
		}
		if (document.contains("AlwaysInclude"))
		{
			const Result<std::vector<UUID>> include = Json::ToUUIDList(document["AlwaysInclude"], "AlwaysInclude");
			BS_RETURN_IF_ERROR(include);
			for (const UUID handle : include.GetValue())
				file.AlwaysInclude.push_back(handle);
		}
		if (document.contains("Settings") && document["Settings"].is_object())
		{
			file.Settings = document["Settings"];
			BS_RETURN_IF_ERROR(ValidateExportSettings(file.Settings));
		}

		// 03-CoreSystems.md section 3.6.4 validates the input actions here, so a
		// project file with an action the engine cannot read is refused at load
		// rather than opened with input that does nothing.
		BS_RETURN_IF_ERROR(ReadInputActions(file));

		return file;
	}

	Project::Project(std::filesystem::path filePath, std::filesystem::path directory, ProjectFile file)
		: m_FilePath(std::move(filePath)),
		  m_Directory(std::move(directory)),
		  m_File(std::move(file))
	{
		m_AssetsDirectory = m_Directory / "Assets";
		m_LastWritten = m_File.ToJson();
	}

	Result<Ref<Project>> Project::Open(const std::filesystem::path& path)
	{
		std::filesystem::path filePath = path;
		if (filePath.extension() != ".bsproj")
		{
			if (FileSystem::IsDirectory(filePath))
			{
				// A folder: the project is the single .bsproj inside it.
				std::vector<std::filesystem::path> candidates;
				const Result<std::vector<DirectoryEntry>> listing = FileSystem::ListDirectory(filePath, false);
				if (listing.IsError()) return MakeError(listing.GetError().Code, "{}", listing.GetError().Message);
				for (const DirectoryEntry& entry : listing.GetValue())
				{
					if (!entry.IsDirectory && entry.Path.extension() == ".bsproj") candidates.push_back(entry.Path);
				}
				if (candidates.empty()) return MakeError(ErrorCode::FileNotFound, "No .bsproj file in '{}'", FileSystem::ToUtf8(filePath));
				if (candidates.size() > 1)
					return MakeError(ErrorCode::ValidationFailed, "'{}' holds {} .bsproj files; name one", FileSystem::ToUtf8(filePath),
						candidates.size());
				filePath = candidates.front();
			}
			else
			{
				filePath = filePath / FileSystem::FromUtf8(FileSystem::ToUtf8(filePath.filename()) + ".bsproj");
			}
		}

		if (!FileSystem::Exists(filePath))
			return MakeError(ErrorCode::FileNotFound, "Project file '{}' does not exist", FileSystem::ToUtf8(filePath));

		const Result<Json::Document> document = Json::ParseFile(filePath);
		BS_RETURN_IF_ERROR(document);

		const Result<ProjectFile> file = ProjectFile::FromJson(document.GetValue());
		BS_RETURN_IF_ERROR(file);
		return CreateRef<Project>(std::move(filePath), filePath.parent_path(), file.GetValue());
	}

	Result<bool> Project::Save()
	{
		const Json::Document document = m_File.ToJson();
		if (document == m_LastWritten) return false;

		const Result<void> written = Json::WriteFile(m_FilePath, document);
		if (written.IsError()) return MakeError(written.GetError().Code, "{}", written.GetError().Message);

		m_LastWritten = document;
		return true;
	}

	Result<Ref<Project>> Project::New(const std::filesystem::path& directory, std::string_view name)
	{
		if (!IsValidProjectName(name)) return MakeError(ErrorCode::ValidationFailed, "Project name '{}' is not valid", name);

		const std::filesystem::path projectDirectory = directory;
		const std::filesystem::path projectPath = projectDirectory / (std::string(name) + ".bsproj");

		// An existing, non-empty directory is refused; nothing is written.
		if (FileSystem::Exists(projectDirectory))
		{
			if (!FileSystem::IsDirectory(projectDirectory))
				return MakeError(ErrorCode::ValidationFailed, "'{}' is not a directory", FileSystem::ToUtf8(projectDirectory));
			const std::filesystem::directory_iterator begin(projectDirectory, std::filesystem::directory_options::skip_permission_denied);
			const std::filesystem::directory_iterator end;
			if (begin != end)
				return MakeError(ErrorCode::ValidationFailed, "Directory '{}' is not empty", FileSystem::ToUtf8(projectDirectory));
		}

		const bool createdDirectory = !FileSystem::Exists(projectDirectory);
		const auto fail = [&projectDirectory, createdDirectory](const std::string& message)
		{
			// Section 10.2.3: remove everything this call created.
			if (createdDirectory) (void)std::filesystem::remove_all(projectDirectory);
			return MakeError(ErrorCode::ValidationFailed, "{}", message);
		};

		const Result<void> directoryCreated = FileSystem::CreateDirectories(projectDirectory);
		if (directoryCreated.IsError()) return fail(directoryCreated.GetError().Message);

		// 4. The empty folders, each with a .gitkeep.
		for (const char* folder : AssetFolders)
		{
			const std::filesystem::path folderPath = projectDirectory / "Assets" / folder;
			if (const Result<void> created = FileSystem::CreateDirectories(folderPath); created.IsError())
				return fail(created.GetError().Message);
			if (const Result<void> written = FileSystem::WriteText(folderPath / ".gitkeep", ""); written.IsError())
				return fail(written.GetError().Message);
		}
		if (const Result<void> created = FileSystem::CreateDirectories(projectDirectory / "Tests"); created.IsError())
			return fail(created.GetError().Message);
		if (const Result<void> written = FileSystem::WriteText(projectDirectory / "Tests" / ".gitkeep", ""); written.IsError())
			return fail(written.GetError().Message);

		const UUID mainSceneHandle = UUID();

		// 1. The project file.
		{
			ProjectFile file;
			file.Name = std::string(name);
			file.EngineVersion = EngineVersionString;
			file.StartupScene = mainSceneHandle;
			file.BuildScenes = { mainSceneHandle };
			file.Settings = MakeDefaultActions();
			const Result<void> written = Json::WriteFile(projectPath, file.ToJson());
			if (written.IsError()) return fail(written.GetError().Message);
		}

		// 2 and 3. The startup scene and its .meta.
		const std::filesystem::path scenePath = projectDirectory / "Assets" / "Scenes" / "Main.scene";
		{
			const Result<void> written = Json::WriteFile(scenePath, MakeSceneDocument(SceneTemplate::Default3D, "Main"));
			if (written.IsError()) return fail(written.GetError().Message);
		}
		{
			AssetMetaFile meta;
			meta.Handle = mainSceneHandle;
			meta.Type = AssetType::Scene;
			const Result<void> written = meta.WriteFile(MetaPathFor(scenePath));
			if (written.IsError()) return fail(written.GetError().Message);
		}

		// 5 and 6.
		if (const Result<void> written = FileSystem::WriteText(projectDirectory / ".gitignore", "Cache/\nBuild/\n.basalt/\n");
			written.IsError())
			return fail(written.GetError().Message);
		{
			Json::Document library = Json::Document::array();
			library.push_back(".basalt/types");
			Json::Document ignore = Json::Document::array();
			ignore.push_back("Cache");
			ignore.push_back("Build");
			ignore.push_back(".basalt/autosave");

			Json::Document luarc = Json::Document::object();
			luarc["runtime.version"] = "Lua 5.4";
			luarc["workspace.library"] = std::move(library);
			luarc["workspace.checkThirdParty"] = false;
			luarc["workspace.ignoreDir"] = std::move(ignore);
			if (const Result<void> written = Json::WriteFile(projectDirectory / ".luarc.json", luarc); written.IsError())
				return fail(written.GetError().Message);
		}

		// 7. NOTE (M9): .basalt/types/engine.d.lua is generated from
		// ScriptApiRegistry, which arrives with the scripting editor work. The
		// folder is created so the layout is complete.
		if (const Result<void> created = FileSystem::CreateDirectories(projectDirectory / ".basalt"); created.IsError())
			return fail(created.GetError().Message);

		return Open(projectPath);
	}
} // namespace Basalt::Editor
