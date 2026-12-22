#include "Project.h"

#include "../SceneTemplate.h"
#include "Basalt/Core/Input.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Editor/AssetPipeline/AssetMetaFile.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>
#include <cmath>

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

	namespace
	{
		// ^[A-Za-z][A-Za-z0-9_]{0,63}$ (03-CoreSystems.md section 3.6.3).
		bool IsValidActionName(std::string_view name)
		{
			if (name.empty() || name.size() > 64) return false;
			if (!((name.front() >= 'A' && name.front() <= 'Z') || (name.front() >= 'a' && name.front() <= 'z'))) return false;
			for (const char c : name.substr(1))
			{
				const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
				if (!ok) return false;
			}
			return true;
		}

		// The keys a binding of `type` may carry, beyond "Type" itself: section
		// 3.6.4 allows exactly one of the value key and no other, so a stray key is
		// a mistake in the project file rather than something to ignore.
		std::string_view BindingValueKey(std::string_view type)
		{
			if (type == "Key") return "Key";
			if (type == "MouseButton" || type == "GamepadButton") return "Button";
			if (type == "GamepadAxis") return "Axis";
			return {};
		}
	} // namespace

	Result<std::vector<InputAction>> ReadInputActions(const ProjectFile& file)
	{
		std::vector<InputAction> actions;
		const auto input = file.Settings.find("Input");
		if (!file.Settings.is_object() || input == file.Settings.end() || !input->is_object()) return actions;
		if (!input->is_object()) return MakeError(ErrorCode::ValidationFailed, "Settings.Input is not an object");
		const auto list = input->find("Actions");
		if (list == input->end()) return actions;
		if (!list->is_array()) return MakeError(ErrorCode::ValidationFailed, "Settings.Input.Actions is not an array");

		std::size_t index = 0;
		for (const Json::Document& actionObject : *list)
		{
			const std::string path = "Settings.Input.Actions[" + std::to_string(index) + "]";
			++index;
			if (!actionObject.is_object()) return MakeError(ErrorCode::ValidationFailed, "{} is not an object", path);

			const auto name = actionObject.find("Name");
			if (name == actionObject.end() || !name->is_string())
				return MakeError(ErrorCode::ValidationFailed, "{} has no string Name", path);
			const std::string actionName = name->get<std::string>();
			if (!IsValidActionName(actionName))
				return MakeError(ErrorCode::ValidationFailed, "{}.Name '{}' is not a valid action name", path, actionName);
			for (const InputAction& existing : actions)
			{
				if (existing.Name == actionName)
					return MakeError(ErrorCode::ValidationFailed, "{}.Name '{}' is declared twice", path, actionName);
			}

			const auto bindings = actionObject.find("Bindings");
			if (bindings == actionObject.end() || !bindings->is_array())
				return MakeError(ErrorCode::ValidationFailed, "{}.Bindings is not an array", path);
			if (bindings->size() > 16)
				return MakeError(ErrorCode::ValidationFailed, "{} has {} bindings; at most 16 are allowed", path, bindings->size());

			InputAction action;
			action.Name = actionName;

			std::size_t bindingIndex = 0;
			for (const Json::Document& bindingObject : *bindings)
			{
				const std::string bindingPath = path + ".Bindings[" + std::to_string(bindingIndex) + "]";
				++bindingIndex;
				if (!bindingObject.is_object()) return MakeError(ErrorCode::ValidationFailed, "{} is not an object", bindingPath);

				const auto type = bindingObject.find("Type");
				if (type == bindingObject.end() || !type->is_string())
					return MakeError(ErrorCode::ValidationFailed, "{} has no string Type", bindingPath);
				const std::string kind = type->get<std::string>();
				const std::string_view valueKey = BindingValueKey(kind);
				if (valueKey.empty())
					return MakeError(ErrorCode::ValidationFailed, "{}.Type '{}' is not a binding type", bindingPath, kind);

				// No other key is allowed (section 3.6.4).
				for (const auto& [key, value] : bindingObject.items())
				{
					const bool allowed = key == "Type" || key == valueKey || (kind == "GamepadAxis" && key == "Threshold");
					if (!allowed)
						return MakeError(ErrorCode::ValidationFailed, "{}.{} is not a key of a {} binding", bindingPath, key, kind);
					(void)value;
				}

				InputBinding binding;
				if (kind == "Key")
				{
					const auto key = bindingObject.find("Key");
					if (key == bindingObject.end() || !key->is_string())
						return MakeError(ErrorCode::ValidationFailed, "{} has no string Key", bindingPath);
					const std::optional<KeyCode> code = KeyCodeFromString(key->get<std::string>());
					if (!code.has_value())
						return MakeError(
							ErrorCode::ValidationFailed, "{}.Key '{}' is not a key name", bindingPath, key->get<std::string>());
					binding.Type = InputBindingType::Key;
					binding.Key = *code;
				}
				else if (kind == "MouseButton")
				{
					const auto button = bindingObject.find("Button");
					if (button == bindingObject.end() || !button->is_string())
						return MakeError(ErrorCode::ValidationFailed, "{} has no string Button", bindingPath);
					const std::optional<MouseButton> code = MouseButtonFromString(button->get<std::string>());
					if (!code.has_value())
						return MakeError(ErrorCode::ValidationFailed, "{}.Button '{}' is not a mouse button name", bindingPath,
							button->get<std::string>());
					binding.Type = InputBindingType::MouseButton;
					binding.Mouse = *code;
				}
				else if (kind == "GamepadButton")
				{
					const auto button = bindingObject.find("Button");
					if (button == bindingObject.end() || !button->is_string())
						return MakeError(ErrorCode::ValidationFailed, "{} has no string Button", bindingPath);
					const std::optional<GamepadButton> code = GamepadButtonFromString(button->get<std::string>());
					if (!code.has_value())
						return MakeError(ErrorCode::ValidationFailed, "{}.Button '{}' is not a gamepad button name", bindingPath,
							button->get<std::string>());
					binding.Type = InputBindingType::GamepadButton;
					binding.Button = *code;
				}
				else
				{
					const auto axis = bindingObject.find("Axis");
					if (axis == bindingObject.end() || !axis->is_string())
						return MakeError(ErrorCode::ValidationFailed, "{} has no string Axis", bindingPath);
					const std::optional<GamepadAxis> code = GamepadAxisFromString(axis->get<std::string>());
					if (!code.has_value())
						return MakeError(
							ErrorCode::ValidationFailed, "{}.Axis '{}' is not a gamepad axis name", bindingPath, axis->get<std::string>());
					binding.Type = InputBindingType::GamepadAxis;
					binding.Axis = *code;

					const auto threshold = bindingObject.find("Threshold");
					if (threshold != bindingObject.end())
					{
						if (!threshold->is_number())
							return MakeError(ErrorCode::ValidationFailed, "{}.Threshold is not a number", bindingPath);
						const double value = threshold->get<double>();
						if (std::fabs(value) < 0.05 || std::fabs(value) > 1.0)
							return MakeError(
								ErrorCode::ValidationFailed, "{}.Threshold {} is outside [0.05, 1] in magnitude", bindingPath, value);
						binding.Threshold = static_cast<float>(value);
					}
				}
				action.Bindings.push_back(binding);
			}
			actions.push_back(std::move(action));
		}
		return actions;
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
		if (document.contains("Settings") && document["Settings"].is_object()) file.Settings = document["Settings"];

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
