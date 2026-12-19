// The project-changing half of the `asset` RPC namespace, Editor/Source/Editor/Rpc/
// Handlers/AssetWriteCommands.h: section 11.4.7's `asset.refresh`, `asset.import` and
// `asset.reimport`.

#include "AssetWriteCommands.h"

#include "../../AssetPipeline/EditorAssetManager.h"
#include "../../EditorContext.h"
#include "../../Jobs/JobManager.h"
#include "../CommandRegistry.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"
#include "AssetRef.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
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
	}
} // namespace Basalt::Editor
