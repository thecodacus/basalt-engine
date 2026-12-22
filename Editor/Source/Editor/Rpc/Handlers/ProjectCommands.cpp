// The `project.*` commands, Editor/Source/Editor/Rpc/Handlers/ProjectCommands.h.

#include "ProjectCommands.h"

#include "../../Commands/CommandUtils.h"
#include "../../Commands/ProjectCommands.h"
#include "../../EditorContext.h"
#include "../../EditorLayer.h"
#include "../../Project/Project.h"
#include "../CommandRegistry.h"
#include "../RpcDispatcher.h"
#include "../SchemaBuilder.h"
#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/Scene.h"

#include <filesystem>

namespace Basalt::Editor
{
	namespace
	{
		// Section 11.4.3's asset-handle fields. Only the Project section has any:
		// the Settings sections are kept verbatim and validated by their own
		// subsystems (10-Editor.md section 10.2.2).
		constexpr std::array<const char*, 4> AssetFields = { "Icon", "StartupScene", "BuildScenes", "AlwaysInclude" };

		// The settings document with only `section`, or the whole document when no
		// section was asked for. `Project` is the top-level fields, which are the
		// document's own keys; every other section is one key inside `Settings`.
		Json::Document FilterSettings(const Json::Document& document, const std::string& section)
		{
			if (section.empty()) return document;
			Json::Document filtered = Json::Document::object();
			if (section == "Project")
			{
				for (const char* field : AssetFields)
				{
					if (const Json::Document* value = Json::FindMember(document, field)) filtered[field] = *value;
				}
				for (const char* field : { "Company", "GameVersion", "BundleIdentifier" })
				{
					if (const Json::Document* value = Json::FindMember(document, field)) filtered[field] = *value;
				}
				return filtered;
			}
			const Json::Document* settings = Json::FindMember(document, "Settings");
			if (settings == nullptr || !settings->is_object()) return filtered;
			const Json::Document* values = Json::FindMember(*settings, section);
			if (values == nullptr) return filtered;
			Json::Document sectionObject = Json::Document::object();
			sectionObject["Settings"] = Json::Document::object({
				{ section, *values }
            });
			return sectionObject;
		}

		// Section 11.4.3's `_paths`: every asset handle in `document`, mapped to the
		// assets-relative path of the asset it names. A handle the project does not
		// know is left out rather than answered with a placeholder: the agent reads
		// this to decide what to import.
		Json::Document AssetPathsOf(const Json::Document& document, EditorAssetManager* assets)
		{
			Json::Document paths = Json::Document::object();
			if (assets == nullptr) return paths;

			// Keyed by the handle and valued by the path: that is the direction an
			// agent reads it in, when it holds a handle from a patch it sent.
			const auto addOne = [&paths, assets](const Json::Document& value)
			{
				if (!value.is_string()) return;
				const Result<UUID> handle = Json::ToUUID(value, "asset");
				if (handle.IsError()) return;
				const AssetMetadata* metadata = assets->GetMetadata(handle.GetValue());
				if (metadata == nullptr) return;
				paths[handle.GetValue().ToString()] = metadata->Path;
			};

			for (const char* field : AssetFields)
			{
				const Json::Document* value = Json::FindMember(document, field);
				if (value == nullptr) continue;
				if (value->is_array())
				{
					for (const Json::Document& entry : *value)
						addOne(entry);
				}
				else
				{
					addOne(*value);
				}
			}
			return paths;
		}

		// `{ Handle, Path, Dirty }` of the open edit scene, or null with none. The
		// context is not const because the dirty flag lives on its undo stack.
		Json::Document OpenSceneJson(EditorContext& context)
		{
			const Scene* scene = context.GetEditScene();
			if (scene == nullptr) return Json::Document();
			Json::Document document = Json::Document::object();
			const AssetHandle handle = context.GetEditSceneHandle();
			document["Handle"] = handle.IsValid() ? Json::Document(AssetHandleToString(handle)) : Json::Document();
			document["Path"] =
				context.GetEditScenePath().empty() ? Json::Document() : Json::Document(FileSystem::ToUtf8(context.GetEditScenePath()));
			document["Dirty"] = context.GetUndoStack().IsDirty();
			return document;
		}

		RpcHandlerResult ProjectNew(EditorLayer& layer, const Json::Document& params)
		{
			const std::filesystem::path directory = FileSystem::FromUtf8(params.at("Directory").get<std::string>());
			const std::string name = params.at("Name").get<std::string>();
			const bool open = !params.contains("Open") || params.at("Open").get<bool>();
			const bool force = params.contains("Force") && params.at("Force").get<bool>();

			const Result<void> created = layer.NewProject(directory, name, open, force);
			if (created.IsError()) return RpcHandlerResult::Failed(created.GetError());

			Json::Document result = Json::Document::object();
			result["Path"] = FileSystem::ToUtf8(directory / (name + ".bsproj"));
			result["Directory"] = FileSystem::ToUtf8(directory);
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult ProjectOpen(EditorLayer& layer, const Json::Document& params)
		{
			const std::filesystem::path path = FileSystem::FromUtf8(params.at("Path").get<std::string>());
			const bool force = params.contains("Force") && params.at("Force").get<bool>();

			const Result<void> opened = layer.OpenProject(path, force);
			if (opened.IsError()) return RpcHandlerResult::Failed(opened.GetError());

			const Project* project = layer.GetContext().GetActiveProject();
			if (project == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "the project did not open"));

			Json::Document result = Json::Document::object();
			result["Name"] = project->GetName();
			result["Path"] = FileSystem::ToUtf8(project->GetFilePath());
			result["OpenScene"] = OpenSceneJson(layer.GetContext());
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult ProjectClose(EditorLayer& layer, const Json::Document& params)
		{
			const bool force = params.contains("Force") && params.at("Force").get<bool>();
			const Result<void> closed = layer.CloseProject(force);
			if (closed.IsError()) return RpcHandlerResult::Failed(closed.GetError());
			return RpcHandlerResult::Ok(Json::Document::object());
		}

		RpcHandlerResult ProjectSave(EditorLayer& layer, const Json::Document& params)
		{
			(void)params;
			const Result<EditorLayer::SaveProjectResult> saved = layer.SaveProject();
			if (saved.IsError()) return RpcHandlerResult::Failed(saved.GetError());

			Json::Document result = Json::Document::object();
			// A scene that needed no writing has no path to report.
			result["SavedScene"] =
				saved.GetValue().SavedScenePath.empty() ? Json::Document() : Json::Document(saved.GetValue().SavedScenePath);
			result["SavedProject"] = saved.GetValue().ProjectWritten;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult ProjectInfo(EditorLayer& layer, const Json::Document& params)
		{
			(void)params;
			EditorContext& context = layer.GetContext();
			const Project* project = context.GetActiveProject();
			if (project == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const ProjectFile& file = project->GetFile();
			Json::Document buildScenes = Json::Document::array();
			for (const AssetHandle handle : file.BuildScenes)
				buildScenes.push_back(AssetHandleToString(handle));

			Json::Document autosaves = Json::Document::array();
			for (const AutosaveRecord& record : layer.RecoverableAutosaves())
			{
				Json::Document entry = Json::Document::object();
				entry["Scene"] = record.Scene.has_value() ? Json::Document(AssetHandleToString(record.Scene.value())) : Json::Document();
				entry["ScenePath"] = record.ScenePath.empty() ? Json::Document() : Json::Document(record.ScenePath);
				entry["Time"] = record.Time;
				autosaves.push_back(std::move(entry));
			}

			Json::Document result = Json::Document::object();
			result["Name"] = project->GetName();
			result["Path"] = FileSystem::ToUtf8(project->GetFilePath());
			result["Directory"] = FileSystem::ToUtf8(project->GetDirectory());
			result["EngineVersion"] = EngineVersionString;
			result["StartupScene"] =
				file.StartupScene.IsValid() ? Json::Document(AssetHandleToString(file.StartupScene)) : Json::Document();
			result["BuildScenes"] = std::move(buildScenes);
			result["AssetCount"] = context.GetAssetManager() != nullptr ? context.GetAssetManager()->GetAllMetadata().size() : 0;
			result["OpenScene"] = OpenSceneJson(context);
			result["RecoverableAutosaves"] = std::move(autosaves);
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult ProjectGetSettings(EditorContext& context, const Json::Document& params)
		{
			const Project* project = context.GetActiveProject();
			if (project == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const std::string section = params.contains("Section") ? params.at("Section").get<std::string>() : std::string();
			const Json::Document document = FilterSettings(MakeSettingsDocument(project->GetFile()), section);
			// The paths first: they are read out of the document that then moves into
			// the result.
			const Json::Document paths = AssetPathsOf(document, context.GetAssetManager());

			Json::Document result = Json::Document::object();
			result["Document"] = document;
			result["_paths"] = paths;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult ProjectSetSettings(EditorContext& context, const Json::Document& params)
		{
			Project* project = context.GetActiveProject();
			if (project == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const Json::Document& patch = params.at("Patch");
			// Every key of the patch has to be a key of the settings document. A key
			// outside it is a typo -- the usual one is a section written at the top
			// level instead of under "Settings" -- and it used to be merged into the
			// document, dropped by ProjectFile::FromJson on the way back and reported
			// as a success that changed nothing.
			const Json::Document known = project->GetFile().ToJson(/* omitDefaults */ false);
			for (const auto& entry : patch.items())
			{
				// The four identity fields are not settings and an agent cannot rename a
				// project through this command, so a patch that names one is refused rather
				// than quietly dropped: the caller meant something.
				if (IsProjectIdentityKey(entry.key()))
				{
					const std::string& identity = entry.key();
					return RpcHandlerResult::Failed(
						MakeError(ErrorCode::ValidationFailed, "'{}' is not a setting; it names the project file itself", identity));
				}
				if (known.contains(entry.key())) continue;
				const std::string& unknown = entry.key();
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed,
					"'{}' is not a project setting; a settings section goes under 'Settings', and project.getSettings shows the "
					"fields that exist",
					unknown));
			}

			const Result<Json::Document> merged = Json::MergePatch(MakeSettingsDocument(project->GetFile()), patch);
			if (merged.IsError()) return RpcHandlerResult::Failed(merged.GetError());

			// SetProjectSettingsCommand validates the merged document against
			// section 10.2.2 and writes the file; a command that fails leaves the undo
			// stack and the project untouched (10-Editor.md section 10.4.1 step 3).
			const Result<uint64_t> pushed = PushCommand(context,
				CreateScope<SetProjectSettingsCommand>(MakeSettingsDocument(project->GetFile()), merged.GetValue()), CommandSource::Rpc);
			if (pushed.IsError()) return RpcHandlerResult::Failed(pushed.GetError());

			Json::Document result = Json::Document::object();
			result["UndoIndex"] = pushed.GetValue();
			return RpcHandlerResult::Ok(std::move(result));
		}

		// The bytes under `<project>/Cache`, which is what section 11.4.3 deletes.
		// The derived data lives in `Cache/DerivedData` and the thumbnails beside it,
		// so the parent of either is the directory.
		std::filesystem::path CacheDirectory(EditorContext& context)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return {};
			const std::filesystem::path derivedData = assets->GetDerivedDataCache().GetDirectory();
			if (derivedData.empty()) return {};
			return derivedData.parent_path();
		}

		RpcHandlerResult ProjectClearCache(EditorContext& context, const Json::Document& params)
		{
			(void)params;
			const std::filesystem::path cache = CacheDirectory(context);
			if (cache.empty() || !std::filesystem::exists(cache))
			{
				Json::Document result = Json::Document::object();
				result["DeletedBytes"] = 0;
				return RpcHandlerResult::Ok(std::move(result));
			}

			// Summed before the delete, because after it there is nothing to measure.
			uint64_t bytes = 0;
			std::error_code error;
			for (const std::filesystem::directory_entry& entry :
				std::filesystem::directory_iterator(cache, std::filesystem::directory_options::skip_permission_denied, error))
			{
				if (!entry.is_regular_file()) continue;
				const uintmax_t size = std::filesystem::file_size(entry.path(), error);
				if (!error) bytes += static_cast<uint64_t>(size);
			}

			std::filesystem::remove_all(cache, error);
			if (error)
				return RpcHandlerResult::Failed(
					MakeError(ErrorCode::IoError, "could not clear '{}': {}", FileSystem::ToUtf8(cache), error.message()));

			Json::Document result = Json::Document::object();
			result["DeletedBytes"] = bytes;
			return RpcHandlerResult::Ok(std::move(result));
		}
	} // namespace

	void RegisterProjectCommands(CommandRegistry& registry, EditorLayer& layer)
	{
		// The context the handlers read and write. It belongs to the layer, which
		// outlives the registry that holds these handlers.
		EditorContext& context = layer.GetContext();
		constexpr auto projectFlags = RpcCommandFlag::Mutating | RpcCommandFlag::RequiresProject;

		RpcCommandInfo info;
		info.Method = "project.new";
		info.Description = "Creates a project skeleton and opens it.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::Mutating);
		info.ParamsSchema = ParamsSchemaBuilder()
								.String("Directory", true)
								.Add("Name",
									Json::Document({
										{ "type",    "string"                         },
                                        { "pattern", "^[A-Za-z][A-Za-z0-9 _-]{0,63}$" }
        }),
									true)
								.Boolean("Open")
								.Boolean("Force")
								.Build();
		info.Example = Json::Document::object();
		info.Example["Directory"] = "/home/me/Games/Tetris";
		info.Example["Name"] = "Tetris";
		Json::Document pathResult = Json::Document::object();
		pathResult["type"] = "object";
		pathResult["properties"] = Json::Document::object();
		pathResult["properties"]["Path"] = Schema::String();
		pathResult["properties"]["Directory"] = Schema::String();
		info.ResultSchema = std::move(pathResult);
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return ProjectNew(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "project.open";
		info.Description = "Opens a project, closing the one that is open.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::Mutating);
		info.ParamsSchema = ParamsSchemaBuilder().String("Path", true).Boolean("Force").Build();
		info.Example = Json::Document::object();
		info.Example["Path"] = "/home/me/Games/Tetris";
		Json::Document openResult = Json::Document::object();
		openResult["type"] = "object";
		openResult["properties"] = Json::Document::object();
		openResult["properties"]["Name"] = Schema::String();
		openResult["properties"]["Path"] = Schema::String();
		openResult["properties"]["OpenScene"] = Schema::Nullable(Schema::FreeFormObject());
		info.ResultSchema = std::move(openResult);
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return ProjectOpen(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "project.close";
		info.Description = "Closes the open project.";
		info.Flags = projectFlags;
		info.ParamsSchema = ParamsSchemaBuilder().Boolean("Force").Build();
		info.Example = Json::Document::object();
		info.Example["Force"] = false;
		info.ResultSchema = Json::Document({
			{ "type", "object" }
        });
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return ProjectClose(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "project.save";
		info.Description = "Writes the project file and the edit scene.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::Mutating | RpcCommandFlag::RequiresProject | RpcCommandFlag::EditOnly);
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		Json::Document saveResult = Json::Document::object();
		saveResult["type"] = "object";
		saveResult["properties"] = Json::Document::object();
		saveResult["properties"]["SavedScene"] = Schema::Nullable(Schema::AssetsPath());
		saveResult["properties"]["SavedProject"] = Schema::Boolean();
		info.ResultSchema = std::move(saveResult);
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return ProjectSave(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "project.info";
		info.Description = "The open project: its file, its scenes and its autosaves.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		Json::Document infoResult = Json::Document::object();
		infoResult["type"] = "object";
		infoResult["properties"] = Json::Document::object();
		infoResult["properties"]["Name"] = Schema::String();
		infoResult["properties"]["Path"] = Schema::String();
		infoResult["properties"]["Directory"] = Schema::String();
		infoResult["properties"]["EngineVersion"] = Schema::String();
		infoResult["properties"]["StartupScene"] = Schema::Nullable(Schema::Uuid());
		infoResult["properties"]["BuildScenes"] = Schema::List(Schema::Uuid());
		infoResult["properties"]["AssetCount"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
		infoResult["properties"]["OpenScene"] = Schema::Nullable(Schema::FreeFormObject());
		infoResult["properties"]["RecoverableAutosaves"] = Schema::List(Schema::FreeFormObject());
		info.ResultSchema = std::move(infoResult);
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return ProjectInfo(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "project.getSettings";
		info.Description = "The project's settings document, with defaults filled in.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::RequiresProject);
		info.ParamsSchema =
			ParamsSchemaBuilder()
				.Enum("Section", { "Project", "Window", "Input", "Physics", "Rendering", "Audio", "Scripting", "Test", "Export" })
				.Build();
		info.Example = Json::Document::object();
		info.Example["Section"] = "Window";
		Json::Document settingsResult = Json::Document::object();
		settingsResult["type"] = "object";
		settingsResult["properties"] = Json::Document::object();
		settingsResult["properties"]["Document"] = Schema::FreeFormObject();
		settingsResult["properties"]["_paths"] = Schema::FreeFormObject();
		info.ResultSchema = std::move(settingsResult);
		registry.Register(info, [&context](EditorContext&, const Json::Document& params) { return ProjectGetSettings(context, params); });

		info = RpcCommandInfo{};
		info.Method = "project.setSettings";
		info.Description = "Merges a patch into the settings document and writes the project file.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject |
			RpcCommandFlag::EditOnly | RpcCommandFlag::AllowedInAtomicBatch);
		info.ParamsSchema = ParamsSchemaBuilder().Object("Patch", true).Build();
		info.Example = Json::Document::object();
		info.Example["Patch"] = Json::Document({
			{ "GameVersion", "1.0.0" }
        });
		Json::Document patchResult = Json::Document::object();
		patchResult["type"] = "object";
		patchResult["properties"] = Json::Document::object();
		patchResult["properties"]["UndoIndex"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
		info.ResultSchema = std::move(patchResult);
		registry.Register(info, [&context](EditorContext&, const Json::Document& params) { return ProjectSetSettings(context, params); });

		info = RpcCommandInfo{};
		info.Method = "project.clearCache";
		info.Description = "Deletes the project's Cache directory; assets re-import on next use.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::Mutating | RpcCommandFlag::RequiresProject | RpcCommandFlag::EditOnly);
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		Json::Document cacheResult = Json::Document::object();
		cacheResult["type"] = "object";
		cacheResult["properties"] = Json::Document::object();
		cacheResult["properties"]["DeletedBytes"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
		info.ResultSchema = std::move(cacheResult);
		registry.Register(info, [&context](EditorContext&, const Json::Document& params) { return ProjectClearCache(context, params); });
	}
} // namespace Basalt::Editor
