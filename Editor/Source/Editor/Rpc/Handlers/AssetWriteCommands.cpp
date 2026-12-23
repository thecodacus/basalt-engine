// The project-changing half of the `asset` RPC namespace, Editor/Source/Editor/Rpc/
// Handlers/AssetWriteCommands.h: section 11.4.7's `asset.refresh`, `asset.import`,
// `asset.reimport`, `asset.create`, `asset.setData`, `asset.move` and `asset.delete`.

#include "AssetWriteCommands.h"

#include "../../AssetPipeline/EditorAssetManager.h"
#include "../../Commands/AssetCommands.h"
#include "../../Commands/CommandUtils.h"
#include "../../EditorContext.h"
#include "../../Jobs/JobManager.h"
#include "../CommandRegistry.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"
#include "AssetDocument.h"
#include "AssetRef.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/PrefabSystem.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <chrono>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// How long `asset.refresh` waits for the imports its own rescan queued. The
		// manager pumps them once per frame, so this is frames as much as seconds, and it
		// is a bound rather than a promise: a refresh that runs out answers what it knows.
		constexpr int64_t RefreshWaitMs = 60000;

		// A handle's assets-relative path, or its handle when the registry no longer knows
		// it -- a rescan that retires an orphan keeps its metadata with the state Missing, so
		// the path survives, and the handle is only the answer of last resort.
		std::string AssetPathOf(const EditorAssetManager& assets, const AssetHandle handle)
		{
			const AssetMetadata* metadata = assets.GetMetadata(handle);
			return metadata != nullptr ? metadata->Path : AssetHandleToString(handle);
		}

		// Section 11.4.7's job result of an import: what the asset is now.
		Json::Document ImportedAssetJson(const EditorAssetManager& assets, const AssetMetadata& metadata)
		{
			Json::Document result = Json::Document::object();
			result["Handle"] = AssetHandleToString(metadata.Handle);
			result["Path"] = metadata.Path;
			result["Type"] = AssetTypeToString(metadata.Type);

			Json::Document subAssets = Json::Document::object();
			for (const auto& [child, childMetadata] : assets.GetAllMetadata())
			{
				if (childMetadata.Parent == metadata.Handle) subAssets[childMetadata.SubAssetKey] = Json::FromUUID(child);
			}
			result["SubAssets"] = std::move(subAssets);
			return result;
		}

		// Section 11.6's import job: one step per frame that reads the asset's registry
		// entry. The asset manager owns the import and answers nothing when it finishes,
		// and its state already says what the job has to report -- `Importing` while the
		// job runs, `Loaded` when it succeeded and `Failed` with the importer's message
		// when it did not.
		//
		// Zero steps: section 11.6 lets a job with no known length keep `Progress` at 0,
		// which is the honest answer for an import whose length nobody can say in advance.
		UUID SubmitImportJob(EditorContext& context, const AssetHandle handle)
		{
			JobSpec spec;
			spec.Kind = JobKind::Import;
			spec.TotalSteps = 0;
			spec.Phase = "Import";
			spec.Step = [&context, handle]() -> std::optional<JobOutcome>
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (assets == nullptr)
				{
					JobOutcome outcome;
					outcome.Error = MakeRpcError(RpcErrorCode::InvalidState, "the project closed while the import was running");
					return outcome;
				}

				const AssetMetadata* metadata = assets->GetMetadata(handle);
				if (metadata == nullptr)
				{
					JobOutcome outcome;
					outcome.Error = MakeRpcError(RpcErrorCode::NotFound, "the asset is gone");
					outcome.Error.Data["Name"] = "Asset";
					return outcome;
				}

				if (metadata->State == AssetState::Importing || metadata->State == AssetState::NotLoaded)
				{
					// Still on the pool, or the manager has not started it yet. `NotLoaded`
					// is the state an import starts from, so a job that sees it on its first
					// step has simply not been pumped yet.
					return std::nullopt;
				}
				if (metadata->State == AssetState::Loaded)
				{
					JobOutcome outcome;
					outcome.Succeeded = true;
					outcome.Result = ImportedAssetJson(*assets, *metadata);
					return outcome;
				}

				JobOutcome outcome;
				outcome.Error =
					MakeRpcError(RpcErrorCode::ImportFailed, metadata->LastError.empty() ? "the import failed" : metadata->LastError);
				outcome.Error.Data["Name"] = "Asset";
				outcome.Error.Data["Path"] = metadata->Path;
				return outcome;
			};
			return context.GetJobs().Submit(spec);
		}

		RpcHandlerResult AssetRefresh(EditorContext& context, const Json::Document& params)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const bool wait = params.contains("Wait") ? params.at("Wait").get<bool>() : true;
			const AssetRefreshResult refreshed = assets->Refresh();

			// Section 11.4.7 lists paths and not handles: a caller reads the answer without
			// resolving anything, and a handle retired by this very wait is still a path the
			// caller needs to hear about.
			const auto pathsOf = [&assets](const std::vector<AssetHandle>& handles)
			{
				Json::Document paths = Json::Document::array();
				for (const AssetHandle handle : handles)
					paths.push_back(AssetPathOf(*assets, handle));
				return paths;
			};

			Json::Document result = Json::Document::object();
			result["Added"] = pathsOf(refreshed.Added);
			result["Removed"] = pathsOf(refreshed.Removed);
			result["Changed"] = pathsOf(refreshed.Changed);
			result["Failed"] = Json::Document::array();

			std::vector<AssetHandle> watched;
			watched.insert(watched.end(), refreshed.Added.begin(), refreshed.Added.end());
			watched.insert(watched.end(), refreshed.Changed.begin(), refreshed.Changed.end());
			if (!wait || watched.empty()) return RpcHandlerResult::Ok(std::move(result));

			// `Wait` is the section's default: the refresh queues imports for what changed
			// and the caller wants to know whether they worked. What is waited on is the
			// manager's own queue, because it is the manager that pumps them.
			const auto started = std::chrono::steady_clock::now();
			const Json::Document added = result["Added"];
			const Json::Document removed = result["Removed"];
			const Json::Document changed = result["Changed"];
			std::vector<AssetHandle> pending = std::move(watched);
			return RpcHandlerResult::Deferred(
				[assets = context.GetAssetManager(), pending, added, removed, changed, started](
					EditorContext& waiting) mutable -> ContinuationAnswer
				{
					EditorAssetManager* current = waiting.GetAssetManager();
					if (current == nullptr)
					{
						return ContinuationAnswer::FailedAnswer(
							MakeRpcError(RpcErrorCode::InvalidState, "the project closed while the imports were running"));
					}

					// What is still `Importing` is still to come; anything else has landed.
					std::erase_if(pending,
						[current](const AssetHandle handle)
						{
							const AssetMetadata* metadata = current->GetMetadata(handle);
							return metadata != nullptr && metadata->State != AssetState::Importing;
						});

					Json::Document failures = Json::Document::array();
					for (const AssetHandle handle : pending)
					{
						const AssetMetadata* metadata = current->GetMetadata(handle);
						if (metadata == nullptr || metadata->State == AssetState::Loaded) continue;
						Json::Document failure = Json::Document::object();
						failure["Path"] = metadata->Path;
						failure["Message"] = metadata->LastError.empty() ? std::string("the asset was not imported") : metadata->LastError;
						failures.push_back(std::move(failure));
					}

					const auto elapsedMs =
						std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
					if (!current->IsIdle() && elapsedMs <= RefreshWaitMs) return ContinuationAnswer::PendingAnswer();

					if (!current->IsIdle())
					{
						// The refresh itself is over, so its three lists are the answer and
						// what is still running is reported through the log rather than held.
						BS_CORE_WARN_TAG("Editor", "asset.refresh: {} imports were still running after {} ms", pending.size(), elapsedMs);
					}

					Json::Document answer = Json::Document::object();
					answer["Added"] = added;
					answer["Removed"] = removed;
					answer["Changed"] = changed;
					answer["Failed"] = std::move(failures);
					return ContinuationAnswer::ValueAnswer(std::move(answer));
				});
		}

		RpcHandlerResult AssetImport(EditorContext& context, const Json::Document& params)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const std::string source = params.at("SourcePath").get<std::string>();
			const std::string destination = params.contains("Destination") ? params.at("Destination").get<std::string>() : std::string();
			const std::string name = params.contains("Name") ? params.at("Name").get<std::string>() : std::string();
			const bool overwrite = params.contains("Overwrite") ? params.at("Overwrite").get<bool>() : false;
			const Json::Document settings = params.contains("Settings") ? params.at("Settings") : Json::Document::object();

			const Result<EditorAssetManager::ExternalImport> imported =
				assets->ImportExternalFile(FileSystem::FromUtf8(source), destination, name, settings, overwrite);
			if (imported.IsError()) return RpcHandlerResult::Failed(imported.GetError());
			if (imported.GetValue().Job == 0)
			{
				// The file is in the project but nothing can import it, which section 11.4.7
				// answers as a failed request rather than as a job that will fail.
				return RpcHandlerResult::Failed(
					MakeError(ErrorCode::ImportFailed, "'{}' cannot be imported", imported.GetValue().AssetsRelativePath));
			}

			Json::Document result = Json::Document::object();
			result["JobID"] = SubmitImportJob(context, imported.GetValue().Handle).ToString();
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult AssetReimport(EditorContext& context, const Json::Document& params)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const Result<AssetHandle> handle = ResolveAssetRef(*assets, params.at("Asset").get<std::string>(), "Asset");
			if (handle.IsError()) return RpcHandlerResult::Failed(handle.GetError());

			const Json::Document settings = params.contains("Settings") ? params.at("Settings") : Json::Document::object();
			const uint64_t job = assets->Reimport(handle.GetValue(), settings);
			if (job == 0)
			{
				// The manager logged why: an unknown handle, a missing source, a `.meta` it
				// cannot read or a type nothing imports.
				return RpcHandlerResult::Failed(
					MakeError(ErrorCode::ImportFailed, "'{}' cannot be reimported", params.at("Asset").get<std::string>()));
			}

			Json::Document result = Json::Document::object();
			result["JobID"] = SubmitImportJob(context, handle.GetValue()).ToString();
			return RpcHandlerResult::Ok(std::move(result));
		}
		// Section 11.4.7's authoring commands. The manager writes the files; what follows
		// is only the part of the contract that lives on the wire -- which types have a
		// document, what an overwrite means, and what a caller is told about what would be
		// broken.

		// Section 11.4.7: `Type` is Material, Prefab or Folder, and only the first two name
		// an asset. A folder has no handle, which the answer spells as null rather than as
		// an absent field, so a caller can read one shape either way.
		RpcHandlerResult AssetCreate(EditorContext& context, const Json::Document& params)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const std::string type = params.at("Type").get<std::string>();
			const std::string path = params.at("Path").get<std::string>();
			const bool overwrite = params.contains("Overwrite") ? params.at("Overwrite").get<bool>() : false;
			// Whether the caller sent `Data` at all is not the same question as whether it
			// is empty: an empty object is what a caller that named no `Data` gets, and
			// for a prefab that one takes the default while one it did send is refused.
			const bool hasData = params.contains("Data");
			Json::Document data = hasData ? params.at("Data") : Json::Document::object();

			const std::filesystem::path folder = assets->GetAssetsDirectory() / FileSystem::FromUtf8(path);
			if (!assets->IsInsideAssetsDirectory(folder))
			{
				return RpcHandlerResult::Failed(
					MakeError(ErrorCode::ValidationFailed, "'{}' is not inside the project's Assets folder", path));
			}

			if (type == "Folder")
			{
				const Result<void> created = FileSystem::CreateDirectories(folder);
				if (created.IsError()) return RpcHandlerResult::Failed(MakeError(created.GetError().Code, "'{}' cannot be created", path));

				Json::Document result = Json::Document::object();
				result["Handle"] = Json::Document();
				result["Path"] = path;
				return RpcHandlerResult::Ok(std::move(result));
			}

			// Section 11.4.7's table: a Material takes material fields and a Prefab takes a
			// prefab document, whose default is one root entity named after the file -- the
			// same document the content browser's "Create Prefab" writes.
			const Basalt::AssetType assetType = type == "Prefab" ? Basalt::AssetType::Prefab : Basalt::AssetType::Material;
			if (assetType == Basalt::AssetType::Prefab)
			{
				if (!hasData)
				{
					const Result<Json::Document> empty = PrefabSystem::CreateEmptyPrefabDocument(
						FileSystem::ToUtf8(std::filesystem::path(FileSystem::FromUtf8(path)).stem()));
					if (empty.IsError()) return RpcHandlerResult::Failed(empty.GetError());
					data = empty.GetValue();
				}
				else if (!data.contains("Format"))
				{
					return RpcHandlerResult::Failed(MakeError(
						ErrorCode::ValidationFailed, "a prefab document names its Format; the importer refuses one that does not"));
				}
			}
			else if (type != "Material")
			{
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "'{}' is not a type asset.create makes", type));
			}

			const Result<AssetHandle> created = assets->CreateAsset(assetType, path, data);
			if (created.IsError())
			{
				// Section 11.3.5 maps `AlreadyExists` onto `ValidationFailed`; `Overwrite` is
				// the caller's way past it.
				if (created.GetError().Code != ErrorCode::AlreadyExists || !overwrite) return RpcHandlerResult::Failed(created.GetError());

				// An overwrite keeps the identity of what it replaces (as `asset.import`'s does):
				// the handle and the `.meta` stay, and the contents are written over them.
				const AssetHandle existing = assets->FindAssetByPath(path);
				if (existing == AssetHandle(0))
				{
					// The file is there and the registry does not know it, so the project is out
					// of step with the disk and nothing is written over it.
					return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "'{}' exists but is not registered", path));
				}
				const Result<void> written = assets->SetAssetData(existing, data);
				if (written.IsError()) return RpcHandlerResult::Failed(written.GetError());

				Json::Document result = Json::Document::object();
				result["Handle"] = Json::FromUUID(existing);
				result["Path"] = path;
				return RpcHandlerResult::Ok(std::move(result));
			}

			Json::Document result = Json::Document::object();
			result["Handle"] = Json::FromUUID(created.GetValue());
			result["Path"] = path;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult AssetSetData(EditorContext& context, const Json::Document& params)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const Result<AssetHandle> handle = ResolveAssetRef(*assets, params.at("Asset").get<std::string>(), "Asset");
			if (handle.IsError()) return RpcHandlerResult::Failed(handle.GetError());

			const AssetMetadata* metadata = assets->GetMetadata(handle.GetValue());
			if (metadata == nullptr) return RpcHandlerResult::FailedWith(RpcNotFound("Asset", params.at("Asset").get<std::string>()));

			// Section 11.4.7: exactly one of `Data` and `Patch`. A caller that sent both did
			// not say which one wins, and one that sent neither has nothing to write.
			const bool hasData = params.contains("Data");
			const bool hasPatch = params.contains("Patch");
			if (hasData == hasPatch)
			{
				return RpcHandlerResult::FailedWith(RpcValidationFailed({
					{ hasData ? "Data" : "Patch",
                     hasData ? "Data and Patch are mutually exclusive" : "exactly one of Data and Patch is required" }
                }));
			}

			// What is read is what is written back, so an overwrite that names one field leaves
			// the rest of the file at the value it had rather than at the codec's default.
			const Result<Json::Document> read = ReadAssetDocument(*assets, *metadata);
			if (read.IsError()) return RpcHandlerResult::Failed(read.GetError());
			const Json::Document oldData = read.GetValue()["Data"];

			Json::Document newData = Json::Document::object();
			if (hasData)
			{
				newData = params.at("Data");
			}
			else
			{
				const Result<Json::Document> merged = Json::MergePatch(oldData, params.at("Patch"));
				if (merged.IsError()) return RpcHandlerResult::Failed(merged.GetError());
				newData = merged.GetValue();
			}

			auto command = CreateScope<SetAssetDataCommand>(handle.GetValue(), metadata->Path, oldData, std::move(newData));
			const Result<uint64_t> index = PushCommand(context, std::move(command), CommandSource::Rpc);
			if (index.IsError()) return RpcHandlerResult::Failed(index.GetError());

			Json::Document result = Json::Document::object();
			result["UndoIndex"] = index.GetValue();
			return RpcHandlerResult::Ok(std::move(result));
		}

		// Section 11.4.7's `Asset` is an AssetRef *or* a folder path, and the difference is
		// what the file system says: an asset resolves through the registry, a folder does
		// not resolve to anything and is only a directory.
		RpcHandlerResult AssetMove(EditorContext& context, const Json::Document& params)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const std::string reference = params.at("Asset").get<std::string>();
			const std::string newPath = params.at("NewPath").get<std::string>();

			std::filesystem::path from;
			const Result<AssetHandle> handle = ResolveAssetRef(*assets, reference, "Asset");
			if (handle.IsOk())
			{
				const AssetMetadata* metadata = assets->GetMetadata(handle.GetValue());
				if (metadata == nullptr) return RpcHandlerResult::FailedWith(RpcNotFound("Asset", reference));
				from = assets->GetAssetsDirectory() / FileSystem::FromUtf8(metadata->Path);
			}
			else
			{
				const std::filesystem::path folder = assets->GetAssetsDirectory() / FileSystem::FromUtf8(reference);
				if (!FileSystem::IsDirectory(folder) || !assets->IsInsideAssetsDirectory(folder))
					return RpcHandlerResult::Failed(handle.GetError());
				from = folder;
			}

			const std::filesystem::path to = assets->GetAssetsDirectory() / FileSystem::FromUtf8(newPath);
			if (!assets->IsInsideAssetsDirectory(to))
			{
				return RpcHandlerResult::Failed(
					MakeError(ErrorCode::ValidationFailed, "'{}' is not inside the project's Assets folder", newPath));
			}
			// Section 11.4.7: the target must not exist. `MoveSource` would refuse it too, but
			// saying so before moving is what keeps a refused move from half-happening.
			if (FileSystem::Exists(to))
			{
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "'{}' already exists", newPath));
			}
			// The folder is made when it is not there: `asset.create` writes a document into a
			// folder that does not exist yet, and a move into a new folder has to work the same
			// way rather than fail with the file system's own error.
			const Result<void> made = FileSystem::CreateDirectories(to.parent_path());
			if (made.IsError()) return RpcHandlerResult::Failed(made.GetError());

			const Result<void> moved = assets->MoveSource(from, to);
			if (moved.IsError()) return RpcHandlerResult::Failed(moved.GetError());

			Json::Document result = Json::Document::object();
			result["Path"] = newPath;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult AssetDelete(EditorContext& context, const Json::Document& params)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const std::string reference = params.at("Asset").get<std::string>();
			const bool force = params.contains("Force") ? params.at("Force").get<bool>() : false;

			std::filesystem::path source;
			const Result<AssetHandle> handle = ResolveAssetRef(*assets, reference, "Asset");
			if (handle.IsOk())
			{
				const AssetMetadata* metadata = assets->GetMetadata(handle.GetValue());
				if (metadata == nullptr) return RpcHandlerResult::FailedWith(RpcNotFound("Asset", reference));

				// Section 11.4.7: deleting something something else refers to is refused with
				// the list of what would break, unless the caller forced it.
				if (!force)
				{
					const std::vector<AssetHandle>& dependents = assets->GetDependents(handle.GetValue());
					if (!dependents.empty())
					{
						Json::Document list = Json::Document::array();
						for (const AssetHandle dependent : dependents)
						{
							const AssetMetadata* dependentMetadata = assets->GetMetadata(dependent);
							list.push_back(
								dependentMetadata != nullptr ? Json::Document(dependentMetadata->Path) : Json::FromUUID(dependent));
						}
						RpcErrorObject error = MakeRpcError(RpcErrorCode::ValidationFailed,
							"'" + metadata->Path + "' is referenced by " + std::to_string(dependents.size()) + " asset(s)");
						error.Data["Dependents"] = std::move(list);
						return RpcHandlerResult::FailedWith(std::move(error));
					}
				}
				source = assets->GetAssetsDirectory() / FileSystem::FromUtf8(metadata->Path);
			}
			else
			{
				const std::filesystem::path folder = assets->GetAssetsDirectory() / FileSystem::FromUtf8(reference);
				if (!FileSystem::IsDirectory(folder) || !assets->IsInsideAssetsDirectory(folder))
					return RpcHandlerResult::Failed(handle.GetError());
				source = folder;
			}

			const Result<void> trashed = assets->TrashSource(source);
			if (trashed.IsError()) return RpcHandlerResult::Failed(trashed.GetError());
			return RpcHandlerResult::Ok(Json::Document::object());
		}

	} // namespace

	void RegisterAssetWriteCommands(CommandRegistry& registry)
	{
		RpcCommandInfo info;
		info.Method = "asset.refresh";
		info.Description = "Rescans Assets/, importing what changed. Spans frames when it waits.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::Mutating) |
			static_cast<uint32_t>(RpcCommandFlag::RequiresProject) | static_cast<uint32_t>(RpcCommandFlag::EditOnly) |
			static_cast<uint32_t>(RpcCommandFlag::FrameSpanning));
		info.ParamsSchema = ParamsSchemaBuilder().Boolean("Wait").Build();
		info.Example = Json::Document::object();
		Json::Document refreshResult = Json::Document::object();
		refreshResult["type"] = "object";
		refreshResult["properties"] = Json::Document::object();
		refreshResult["properties"]["Added"] = Schema::List(Schema::String());
		refreshResult["properties"]["Removed"] = Schema::List(Schema::String());
		refreshResult["properties"]["Changed"] = Schema::List(Schema::String());
		Json::Document failureSchema = Json::Document::object();
		failureSchema["type"] = "object";
		failureSchema["properties"] = Json::Document::object();
		failureSchema["properties"]["Path"] = Schema::String();
		failureSchema["properties"]["Message"] = Schema::String();
		refreshResult["properties"]["Failed"] = Schema::List(std::move(failureSchema));
		info.ResultSchema = std::move(refreshResult);
		registry.Register(info, &AssetRefresh);

		const auto jobFlags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::Mutating) |
			static_cast<uint32_t>(RpcCommandFlag::RequiresProject) | static_cast<uint32_t>(RpcCommandFlag::EditOnly) |
			static_cast<uint32_t>(RpcCommandFlag::ReturnsJob));

		info = RpcCommandInfo{};
		info.Method = "asset.import";
		info.Description = "Copies a file into the project and imports it. Returns a job.";
		info.Flags = jobFlags;
		info.ParamsSchema = ParamsSchemaBuilder()
								.String("SourcePath", true)
								.AssetsPath("Destination", true)
								.String("Name")
								.Add("Settings", Schema::FreeFormObject())
								.Boolean("Overwrite")
								.Build();
		info.Example = Json::Document::object();
		info.Example["SourcePath"] = "/tmp/downloads/sky.hdr";
		info.Example["Destination"] = "HDRIs";
		Json::Document jobResult = Json::Document::object();
		jobResult["type"] = "object";
		jobResult["properties"] = Json::Document::object();
		jobResult["properties"]["JobID"] = Schema::Uuid();
		info.ResultSchema = jobResult;
		registry.Register(info, &AssetImport);

		info = RpcCommandInfo{};
		info.Method = "asset.reimport";
		info.Description = "Merges settings into an asset's meta and reimports it. Returns a job.";
		info.Flags = jobFlags;
		info.ParamsSchema = ParamsSchemaBuilder().Asset("Asset", true).Add("Settings", Schema::FreeFormObject()).Build();
		info.Example = Json::Document::object();
		info.Example["Asset"] = "Textures/Logo.png";
		info.ResultSchema = jobResult;
		registry.Register(info, &AssetReimport);

		info = RpcCommandInfo{};
		info.Method = "asset.create";
		info.Description = "Creates a material or an empty folder under Assets/.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::Mutating) |
			static_cast<uint32_t>(RpcCommandFlag::RequiresProject) | static_cast<uint32_t>(RpcCommandFlag::EditOnly));
		info.ParamsSchema = ParamsSchemaBuilder()
								.Enum("Type", { "Material", "Prefab", "Folder" }, true)
								.AssetsPath("Path", true)
								.Add("Data", Schema::FreeFormObject())
								.Boolean("Overwrite")
								.Build();
		info.Example = Json::Document::object();
		info.Example["Type"] = "Material";
		info.Example["Path"] = "Materials/I.mat";
		Json::Document createResult = Json::Document::object();
		createResult["type"] = "object";
		createResult["properties"] = Json::Document::object();
		createResult["properties"]["Handle"] = Schema::Nullable(Schema::Uuid());
		createResult["properties"]["Path"] = Schema::AssetsPath();
		info.ResultSchema = createResult;
		registry.Register(info, &AssetCreate);

		info = RpcCommandInfo{};
		info.Method = "asset.setData";
		info.Description = "Writes or patches a material or scene document. Undoable.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::Mutating) |
			static_cast<uint32_t>(RpcCommandFlag::Undoable) | static_cast<uint32_t>(RpcCommandFlag::RequiresProject) |
			static_cast<uint32_t>(RpcCommandFlag::EditOnly) | static_cast<uint32_t>(RpcCommandFlag::AllowedInAtomicBatch));
		info.ParamsSchema =
			ParamsSchemaBuilder().Asset("Asset", true).Add("Data", Schema::FreeFormObject()).Add("Patch", Schema::FreeFormObject()).Build();
		info.Example = Json::Document::object();
		info.Example["Asset"] = "Materials/I.mat";
		Json::Document patch = Json::Document::object();
		patch["Roughness"] = 0.2;
		info.Example["Patch"] = std::move(patch);
		Json::Document setDataResult = Json::Document::object();
		setDataResult["type"] = "object";
		setDataResult["properties"] = Json::Document::object();
		setDataResult["properties"]["UndoIndex"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
		info.ResultSchema = setDataResult;
		registry.Register(info, &AssetSetData);

		info = RpcCommandInfo{};
		info.Method = "asset.move";
		info.Description = "Moves an asset or a folder under Assets/, keeping its handle.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::Mutating) |
			static_cast<uint32_t>(RpcCommandFlag::RequiresProject) | static_cast<uint32_t>(RpcCommandFlag::EditOnly));
		info.ParamsSchema = ParamsSchemaBuilder().Asset("Asset", true).AssetsPath("NewPath", true).Build();
		info.Example = Json::Document::object();
		info.Example["Asset"] = "Materials/I.mat";
		info.Example["NewPath"] = "Materials/Pieces/I.mat";
		Json::Document moveResult = Json::Document::object();
		moveResult["type"] = "object";
		moveResult["properties"] = Json::Document::object();
		moveResult["properties"]["Path"] = Schema::AssetsPath();
		info.ResultSchema = moveResult;
		registry.Register(info, &AssetMove);

		info = RpcCommandInfo{};
		info.Method = "asset.delete";
		info.Description = "Moves an asset or a folder to the OS trash.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::Mutating) |
			static_cast<uint32_t>(RpcCommandFlag::RequiresProject) | static_cast<uint32_t>(RpcCommandFlag::EditOnly));
		info.ParamsSchema = ParamsSchemaBuilder().Asset("Asset", true).Boolean("Force").Build();
		info.Example = Json::Document::object();
		info.Example["Asset"] = "Materials/I.mat";
		info.ResultSchema = Json::Document::object();
		registry.Register(info, &AssetDelete);
	}
} // namespace Basalt::Editor
