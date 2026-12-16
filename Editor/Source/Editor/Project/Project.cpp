#include "Project.h"

#include "Basalt/Core/UUID.h"
#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Editor/AssetPipeline/AssetMetaFile.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>

namespace Basalt::Editor
{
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

		// DefaultSky's fixed built-in handle (04-AssetSystem.md section 4.9).
		constexpr uint64_t DefaultSkyHandle = 0x000000000000000fULL;

		// Section 10.2.3 item 4: the empty asset folders.
		constexpr std::array<const char*, 9> AssetFolders = { "Scenes", "Prefabs", "Scripts", "Materials", "Models", "Textures", "HDRIs",
			"Audio", "Fonts" };

		// The Default3D scene template of section 10.2.3: a camera pitched
		// -10 degrees, a sun and a sky light.
		Json::Document MakeMainScene(const UUID& cameraId, const UUID& lightId, const UUID& skyId)
		{
			auto entity = [](const UUID& id, std::string_view name, const Json::Document& components)
			{
				Json::Document document = Json::Document::object();
				document["ID"] = id.ToString();
				document["Name"] = std::string(name);
				document["Parent"] = nullptr;
				document["Components"] = components;
				return document;
			};

			Json::Document cameraTransform = Json::Document::object();
			cameraTransform["Translation"] = Json::FromVec3({ 0.0F, 2.0F, 8.0F });
			// Pitched -10 degrees.
			cameraTransform["Rotation"] = Json::FromQuat(glm::angleAxis(glm::radians(-10.0F), glm::vec3(1, 0, 0)));
			Json::Document cameraComponents = Json::Document::object();
			cameraComponents["Transform"] = std::move(cameraTransform);
			cameraComponents["Camera"] = Json::Document::object();
			cameraComponents["PostProcess"] = Json::Document::object();

			// Yaw 30 degrees then pitch -50 degrees.
			const glm::quat lightRotation =
				glm::angleAxis(glm::radians(-50.0F), glm::vec3(1, 0, 0)) * glm::angleAxis(glm::radians(30.0F), glm::vec3(0, 1, 0));
			Json::Document lightTransform = Json::Document::object();
			lightTransform["Translation"] = Json::FromVec3({ 0.0F, 5.0F, 0.0F });
			lightTransform["Rotation"] = Json::FromQuat(lightRotation);
			Json::Document lightComponents = Json::Document::object();
			lightComponents["Transform"] = std::move(lightTransform);
			lightComponents["DirectionalLight"] = Json::Document::object();

			Json::Document skyLight = Json::Document::object();
			skyLight["Environment"] = AssetHandleToString(AssetHandle(DefaultSkyHandle));
			Json::Document skyComponents = Json::Document::object();
			skyComponents["SkyLight"] = std::move(skyLight);

			Json::Document entities = Json::Document::array();
			entities.push_back(entity(cameraId, "Main Camera", cameraComponents));
			entities.push_back(entity(lightId, "Directional Light", lightComponents));
			entities.push_back(entity(skyId, "Sky Light", skyComponents));

			Json::Document document = Json::Document::object();
			document["Format"] = "Scene";
			document["Version"] = 1;
			document["Name"] = "Main";
			document["Settings"] = Json::Document::object();
			document["Entities"] = std::move(entities);
			return document;
		}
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

		return file;
	}

	Project::Project(std::filesystem::path filePath, std::filesystem::path directory, ProjectFile file)
		: m_FilePath(std::move(filePath)),
		  m_Directory(std::move(directory)),
		  m_File(std::move(file))
	{
		m_AssetsDirectory = m_Directory / "Assets";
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
		const UUID cameraId = UUID();
		const UUID lightId = UUID();
		const UUID skyId = UUID();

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
			const Result<void> written = Json::WriteFile(scenePath, MakeMainScene(cameraId, lightId, skyId));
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
