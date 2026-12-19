// The read half of the `asset` RPC namespace, Editor/Source/Editor/Rpc/Handlers/
// AssetReadCommands.h: section 11.4.7's `asset.list`, `asset.info`, `asset.getData`
// and `asset.thumbnail`.

#include "AssetReadCommands.h"

#include "../../AssetPipeline/EditorAssetManager.h"
#include "../../AssetPipeline/ThumbnailCache.h"
#include "../../EditorContext.h"
#include "../CommandRegistry.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"
#include "AssetRef.h"
#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <algorithm>
#include <chrono>

namespace Basalt::Editor
{
	namespace
	{
		// Section 11.4.7's `Glob`, matched against the assets-relative path: `*` and `?`
		// do not cross a `/`, `**` does. Written here rather than borrowed from the file
		// system, for the reason `scene.query`'s name glob is (section 11.4.4): a path
		// glob is case-insensitive on some platforms and these patterns may not be.
		// One path segment: `*` and `?` inside a segment, and no `/` in sight.
		bool MatchSegment(std::string_view pattern, std::string_view segment)
		{
			while (!pattern.empty())
			{
				if (pattern[0] == '*')
				{
					const std::string_view rest = pattern.substr(1);
					for (size_t index = 0; index <= segment.size(); ++index)
					{
						if (MatchSegment(rest, segment.substr(index))) return true;
					}
					return false;
				}
				if (segment.empty()) return false;
				if (pattern[0] != '?' && pattern[0] != segment[0]) return false;
				pattern.remove_prefix(1);
				segment.remove_prefix(1);
			}
			return segment.empty();
		}

		// Both sides split on `/`, which is what makes "`*` does not cross a `/`" a
		// property of the matcher rather than something it has to remember: a pattern
		// segment is only ever matched against one path segment, and `**` is the segment
		// that matches any number of them.
		bool MatchSegmentList(
			const std::vector<std::string_view>& pattern, size_t patternIndex, const std::vector<std::string_view>& text, size_t textIndex)
		{
			if (patternIndex == pattern.size()) return textIndex == text.size();
			if (pattern[patternIndex] == "**")
			{
				// `**` swallows whole segments, and `**/` also matches nothing at all.
				for (size_t index = textIndex; index <= text.size(); ++index)
				{
					if (MatchSegmentList(pattern, patternIndex + 1, text, index)) return true;
				}
				return false;
			}
			if (textIndex == text.size()) return false;
			if (!MatchSegment(pattern[patternIndex], text[textIndex])) return false;
			return MatchSegmentList(pattern, patternIndex + 1, text, textIndex + 1);
		}

		std::vector<std::string_view> SplitPath(std::string_view path)
		{
			std::vector<std::string_view> segments;
			size_t start = 0;
			while (true)
			{
				const size_t slash = path.find('/', start);
				if (slash == std::string_view::npos)
				{
					segments.push_back(path.substr(start));
					return segments;
				}
				segments.push_back(path.substr(start, slash - start));
				start = slash + 1;
			}
		}

		bool MatchAssetGlob(std::string_view pattern, std::string_view path)
		{
			const std::vector<std::string_view> patternSegments = SplitPath(pattern);
			const std::vector<std::string_view> pathSegments = SplitPath(path);
			return MatchSegmentList(patternSegments, 0, pathSegments, 0);
		}

		// Section 11.4.7's `ImportStatus`. `AssetState` has five values and the wire enum
		// three: an asset whose source file left is a failed import as far as an agent is
		// concerned, and one that has not been imported yet is neither usable nor failed.
		const char* ImportStatusOf(const AssetState state)
		{
			switch (state)
			{
				case AssetState::Loaded:
					return "Ok";
				case AssetState::Failed:
				case AssetState::Missing:
					return "Failed";
				case AssetState::NotLoaded:
				case AssetState::Importing:
					return "Pending";
			}
			return "Pending";
		}

		// How long `asset.thumbnail` waits for a thumbnail this build has not made yet.
		// The cache builds two per frame, so even the largest project folder's thumbnails
		// are a matter of seconds; the bound is for a GPU that never answers.
		constexpr int64_t ThumbnailWaitMs = 60000;

		Json::Document ThumbnailAnswer(const std::filesystem::path& path)
		{
			Json::Document result = Json::Document::object();
			// Section 11.4.7: an absolute path, in the form the agent's own file tools take.
			result["PngPath"] = FileSystem::ToUtf8(std::filesystem::absolute(path));
			return result;
		}

		// Section 11.4.7's `Folder`: the assets-relative directory, or empty for the root.
		// A built-in is not under any folder of the project, so `Folder` never selects one.
		bool InFolder(const std::string& path, std::string_view folder)
		{
			if (folder.empty()) return true;
			if (path == folder) return false;
			return path.size() > folder.size() && path.compare(0, folder.size(), folder) == 0 && path[folder.size()] == '/';
		}

		// Section 11.4.2's `Type`: the names of 04-AssetSystem.md section 4.2.1 minus
		// None, which no asset has.
		std::vector<std::string> AssetTypeNames()
		{
			std::vector<std::string> names;
			for (int type = static_cast<int>(AssetType::Scene); type <= static_cast<int>(AssetType::Script); ++type)
				names.emplace_back(AssetTypeToString(static_cast<AssetType>(type)));
			return names;
		}

		RpcHandlerResult AssetList(EditorContext& context, const Json::Document& params)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const std::string type = params.contains("Type") ? params.at("Type").get<std::string>() : std::string();
			const std::string folder = params.contains("Folder") ? params.at("Folder").get<std::string>() : std::string();
			// Section 11.4.7's default is spelled `*`, but its own example lists
			// `Materials/I.mat` from a call that names no Glob, so an omitted Glob is `**`
			// in effect: a pattern the caller spelled out is matched by the letter, and the
			// default is "everything under the folder".
			const std::string glob = params.contains("Glob") ? params.at("Glob").get<std::string>() : std::string("**");
			const bool includeSubAssets = params.contains("IncludeSubAssets") ? params.at("IncludeSubAssets").get<bool>() : true;
			const bool includeEngine = params.contains("IncludeEngine") ? params.at("IncludeEngine").get<bool>() : false;

			// Sorted by path, which is what the section asks for and what makes two calls
			// diffable. The registry is keyed by handle, so the sort is the collection.
			std::vector<const AssetMetadata*> chosen;
			for (const auto& [handle, metadata] : assets->GetAllMetadata())
			{
				(void)handle;
				const bool builtin = metadata.Path.starts_with("engine://");
				if (builtin != includeEngine) continue;
				if (!includeSubAssets && metadata.Parent != AssetHandle(0)) continue;
				if (!builtin && !InFolder(metadata.Path, folder)) continue;
				if (!type.empty() && std::string(AssetTypeToString(metadata.Type)) != type) continue;
				if (!MatchAssetGlob(glob, metadata.Path)) continue;
				chosen.push_back(&metadata);
			}
			std::sort(chosen.begin(), chosen.end(),
				[](const AssetMetadata* left, const AssetMetadata* right) { return left->Path < right->Path; });

			Json::Document entries = Json::Document::array();
			for (const AssetMetadata* metadata : chosen)
			{
				Json::Document entry = Json::Document::object();
				entry["Handle"] = AssetHandleToString(metadata->Handle);
				entry["Path"] = metadata->Path;
				entry["Type"] = AssetTypeToString(metadata->Type);
				entry["Loaded"] = assets->IsAssetLoaded(metadata->Handle);
				// Section 11.4.7: `Parent` is null unless this is a sub-asset, and the
				// registry says so with an invalid handle rather than a key.
				entry["Parent"] = metadata->Parent == AssetHandle(0) ? Json::Document() : Json::FromUUID(metadata->Parent);
				entries.push_back(std::move(entry));
			}

			Json::Document result = Json::Document::object();
			result["Assets"] = std::move(entries);
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult AssetInfo(EditorContext& context, const Json::Document& params)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const Result<AssetHandle> handle = ResolveAssetRef(*assets, params.at("Asset").get<std::string>(), "Asset");
			if (handle.IsError()) return RpcHandlerResult::Failed(handle.GetError());

			const AssetMetadata* metadata = assets->GetMetadata(handle.GetValue());
			if (metadata == nullptr) return RpcHandlerResult::FailedWith(RpcNotFound("Asset", params.at("Asset").get<std::string>()));

			Json::Document result = Json::Document::object();
			result["Handle"] = AssetHandleToString(metadata->Handle);
			result["Path"] = metadata->Path;
			result["Type"] = AssetTypeToString(metadata->Type);
			result["ImporterVersion"] = static_cast<int32_t>(metadata->ImporterVersion);
			result["Settings"] = metadata->Settings.is_null() ? Json::Document::object() : metadata->Settings;

			// Section 11.4.7's `SubAssets`, keyed by the sub-asset key the reference
			// syntax uses. The registry keys entries by handle and records the parent, so
			// the children are the entries that name this handle as their parent.
			Json::Document subAssets = Json::Document::object();
			for (const auto& [child, childMetadata] : assets->GetAllMetadata())
			{
				if (childMetadata.Parent == metadata->Handle) subAssets[childMetadata.SubAssetKey] = Json::FromUUID(child);
			}
			result["SubAssets"] = std::move(subAssets);

			Json::Document dependencies = Json::Document::array();
			for (const AssetHandle dependency : assets->GetDependencies(metadata->Handle))
				dependencies.push_back(Json::FromUUID(dependency));
			result["Dependencies"] = std::move(dependencies);

			Json::Document dependents = Json::Document::array();
			for (const AssetHandle dependent : assets->GetDependents(metadata->Handle))
				dependents.push_back(Json::FromUUID(dependent));
			result["Dependents"] = std::move(dependents);

			result["Loaded"] = assets->IsAssetLoaded(metadata->Handle);
			result["ImportStatus"] = ImportStatusOf(metadata->State);
			result["ImportError"] = metadata->LastError.empty() ? Json::Document() : Json::Document(metadata->LastError);
			return RpcHandlerResult::Ok(std::move(result));
		}

		// Section 11.4.7: the file content with defaults filled in. A Material is read and
		// written back through the codec that fills what the file omits, so a file that
		// names one field answers with all of them.
		Result<Json::Document> ReadMaterialData(const EditorAssetManager& assets, const std::string& path)
		{
			const Result<std::string> text = FileSystem::ReadText(assets.GetAssetsDirectory() / std::filesystem::path(path));
			if (text.IsError()) return MakeError(text.GetError().Code, "cannot read '{}'", path);

			const Result<Json::Document> parsed = Json::Parse(text.GetValue(), path);
			if (parsed.IsError()) return MakeError(parsed.GetError().Code, "{}", parsed.GetError().Message);

			const Result<MaterialParameters> parameters = AssetSerializer::MaterialParametersFrom(parsed.GetValue());
			if (parameters.IsError()) return MakeError(parameters.GetError().Code, "{}", parameters.GetError().Message);

			Json::Document document = Json::Document::object();
			document["Data"] = AssetSerializer::MaterialDocument(parameters.GetValue());
			return document;
		}

		// A scene file is JSON as it stands, so "defaults filled in" is the header the
		// reader needs: a document that names no format is a scene of the current version,
		// which is what `SceneSerializer` assumes anyway.
		Result<Json::Document> ReadSceneData(const EditorAssetManager& assets, const std::string& path)
		{
			const Result<std::string> text = FileSystem::ReadText(assets.GetAssetsDirectory() / std::filesystem::path(path));
			if (text.IsError()) return MakeError(text.GetError().Code, "cannot read '{}'", path);

			const Result<Json::Document> parsed = Json::Parse(text.GetValue(), path);
			if (parsed.IsError()) return MakeError(parsed.GetError().Code, "{}", parsed.GetError().Message);
			if (!parsed.GetValue().is_object()) return MakeError(ErrorCode::CorruptAsset, "'{}' is not a scene document", path);

			Json::Document document = parsed.GetValue();
			if (!document.contains("Format")) document["Format"] = "Scene";
			if (!document.contains("Version")) document["Version"] = SceneSerializer::CurrentVersion;

			Json::Document result = Json::Document::object();
			result["Data"] = std::move(document);
			return result;
		}

		RpcHandlerResult AssetGetData(EditorContext& context, const Json::Document& params)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const Result<AssetHandle> handle = ResolveAssetRef(*assets, params.at("Asset").get<std::string>(), "Asset");
			if (handle.IsError()) return RpcHandlerResult::Failed(handle.GetError());

			const AssetMetadata* metadata = assets->GetMetadata(handle.GetValue());
			if (metadata == nullptr) return RpcHandlerResult::FailedWith(RpcNotFound("Asset", params.at("Asset").get<std::string>()));

			switch (metadata->Type)
			{
				case AssetType::Material:
				{
					const Result<Json::Document> data = ReadMaterialData(*assets, metadata->Path);
					if (data.IsError()) return RpcHandlerResult::Failed(data.GetError());
					return RpcHandlerResult::Ok(data.GetValue());
				}
				case AssetType::Scene:
				{
					const Result<Json::Document> data = ReadSceneData(*assets, metadata->Path);
					if (data.IsError()) return RpcHandlerResult::Failed(data.GetError());
					return RpcHandlerResult::Ok(data.GetValue());
				}
				case AssetType::Prefab:
					// Prefab documents arrive with prefab authoring (section 5.6), which has no
					// reader yet, so there is no way to answer with the content of a file the
					// engine cannot itself create.
					return RpcHandlerResult::Failed(MakeError(ErrorCode::Unsupported, "prefab documents are not supported yet"));
				default:
					return RpcHandlerResult::Failed(
						MakeError(ErrorCode::ValidationFailed, "'{}' is a {} asset; asset.getData reads a Material, a Prefab or a Scene",
							metadata->Path, AssetTypeToString(metadata->Type)));
			}
		}

		// Section 11.4.7: the thumbnail's path. The cache builds at most two per frame, so
		// an asset that has no thumbnail yet is waited for across frames -- which is why the
		// command carries the F flag -- rather than answered with "not yet".
		RpcHandlerResult AssetThumbnail(EditorContext& context, const Json::Document& params)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));
			// The section answers InvalidState under --null-gpu: a mesh, material, prefab or
			// environment map thumbnail is rendered, and there is nothing to render it with.
			if (context.GetDevice() == nullptr)
				return RpcHandlerResult::Failed(
					MakeError(ErrorCode::InvalidState, "asset.thumbnail needs a GPU, and this editor was started with --null-gpu"));

			const Result<AssetHandle> handle = ResolveAssetRef(*assets, params.at("Asset").get<std::string>(), "Asset");
			if (handle.IsError()) return RpcHandlerResult::Failed(handle.GetError());

			const AssetMetadata* metadata = assets->GetMetadata(handle.GetValue());
			if (metadata == nullptr) return RpcHandlerResult::FailedWith(RpcNotFound("Asset", params.at("Asset").get<std::string>()));
			if (!ThumbnailCache::CanRender(metadata->Type))
			{
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "'{}' is a {} asset, which has no thumbnail",
					metadata->Path, AssetTypeToString(metadata->Type)));
			}

			const uint32_t size =
				params.contains("Size") ? static_cast<uint32_t>(params.at("Size").get<int32_t>()) : ThumbnailCache::ThumbnailSize;
			ThumbnailCache& cache = context.GetThumbnails();
			cache.Request(*assets, *metadata);

			const std::filesystem::path existing = cache.ThumbnailPathOf(*assets, *metadata);
			if (!existing.empty() && size == ThumbnailCache::ThumbnailSize)
			{
				return RpcHandlerResult::Ok(ThumbnailAnswer(existing));
			}

			const auto started = std::chrono::steady_clock::now();
			const AssetHandle wanted = metadata->Handle;
			return RpcHandlerResult::Deferred(
				[wanted, size, started](EditorContext& waiting) -> ContinuationAnswer
				{
					EditorAssetManager* current = waiting.GetAssetManager();
					if (current == nullptr)
						return ContinuationAnswer::FailedAnswer(
							MakeRpcError(RpcErrorCode::InvalidState, "the project closed while the thumbnail was built"));
					const AssetMetadata* entry = current->GetMetadata(wanted);
					if (entry == nullptr) return ContinuationAnswer::FailedAnswer(RpcNotFound("Asset", AssetHandleToString(wanted)));

					// Not `cache`: the enclosing call has one of those and shadowing it is
					// -Wshadow, which is an error here.
					ThumbnailCache& waitingThumbnails = waiting.GetThumbnails();
					waitingThumbnails.Request(*current, *entry);
					// The queue is the panel that builds it, and in a headless editor there
					// is no panel: the request drives the cache itself, which keeps the
					// section 10.3.5 limit of two per frame.
					waitingThumbnails.Update(*current);

					const std::filesystem::path path = waitingThumbnails.ThumbnailPathOf(*current, *entry);
					if (path.empty())
					{
						const auto elapsedMs =
							std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
						if (elapsedMs > ThumbnailWaitMs)
						{
							return ContinuationAnswer::FailedAnswer(
								RpcTimeout(fmt::format("the thumbnail of '{}' was not built within {} ms", entry->Path, ThumbnailWaitMs)));
						}
						return ContinuationAnswer::PendingAnswer();
					}

					if (size != ThumbnailCache::ThumbnailSize)
					{
						const std::filesystem::path scaled = waitingThumbnails.WriteScaledCopy(path, size);
						if (scaled.empty())
						{
							return ContinuationAnswer::FailedAnswer(
								MakeRpcError(RpcErrorCode::IoError, "the thumbnail of '" + entry->Path + "' cannot be rescaled"));
						}
						return ContinuationAnswer::ValueAnswer(ThumbnailAnswer(scaled));
					}
					return ContinuationAnswer::ValueAnswer(ThumbnailAnswer(path));
				});
		}

		// Section 11.4.7's shared shape of an asset entry, which `asset.list` answers with.
		Json::Document AssetEntrySchema()
		{
			Json::Document schema = Json::Document::object();
			schema["type"] = "object";
			schema["properties"] = Json::Document::object();
			schema["properties"]["Handle"] = Schema::Uuid();
			schema["properties"]["Path"] = Schema::String();
			schema["properties"]["Type"] = Schema::String();
			schema["properties"]["Loaded"] = Schema::Boolean();
			schema["properties"]["Parent"] = Schema::Nullable(Schema::Uuid());
			return schema;
		}
	} // namespace

	void RegisterAssetReadCommands(CommandRegistry& registry)
	{
		const std::vector<std::string> typeNames = AssetTypeNames();

		RpcCommandInfo info;
		info.Method = "asset.list";
		info.Description = "The project's assets, filtered by type, folder, glob, sub-assets and built-ins.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder()
								.Enum("Type", typeNames)
								.AssetsPath("Folder")
								.String("Glob")
								.Boolean("IncludeSubAssets")
								.Boolean("IncludeEngine")
								.Build();
		info.Example = Json::Document::object();
		info.Example["Type"] = "Material";
		Json::Document listResult = Json::Document::object();
		listResult["type"] = "object";
		listResult["properties"] = Json::Document::object();
		listResult["properties"]["Assets"] = Schema::List(AssetEntrySchema());
		info.ResultSchema = std::move(listResult);
		registry.Register(info, &AssetList);

		info = RpcCommandInfo{};
		info.Method = "asset.info";
		info.Description = "One asset's identity, import settings, sub-assets and dependency edges.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder().Asset("Asset", true).Build();
		info.Example = Json::Document::object();
		info.Example["Asset"] = "Models/Helmet.glb";
		Json::Document infoResult = Json::Document::object();
		infoResult["type"] = "object";
		infoResult["properties"] = Json::Document::object();
		infoResult["properties"]["Handle"] = Schema::Uuid();
		infoResult["properties"]["Path"] = Schema::String();
		infoResult["properties"]["Type"] = Schema::String();
		infoResult["properties"]["ImporterVersion"] = Schema::Integer(0, 1000);
		infoResult["properties"]["Settings"] = Schema::FreeFormObject();
		infoResult["properties"]["SubAssets"] = Schema::FreeFormObject();
		infoResult["properties"]["Dependencies"] = Schema::List(Schema::Uuid());
		infoResult["properties"]["Dependents"] = Schema::List(Schema::Uuid());
		infoResult["properties"]["Loaded"] = Schema::Boolean();
		infoResult["properties"]["ImportStatus"] = Schema::Enum({ "Ok", "Failed", "Pending" });
		infoResult["properties"]["ImportError"] = Schema::Nullable(Schema::String());
		info.ResultSchema = std::move(infoResult);
		registry.Register(info, &AssetInfo);

		info = RpcCommandInfo{};
		info.Method = "asset.getData";
		info.Description = "The content of a Material, Prefab or Scene asset with its defaults filled in.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder().Asset("Asset", true).Build();
		info.Example = Json::Document::object();
		info.Example["Asset"] = "Materials/I.mat";
		Json::Document dataResult = Json::Document::object();
		dataResult["type"] = "object";
		dataResult["properties"] = Json::Document::object();
		dataResult["properties"]["Data"] = Schema::FreeFormObject();
		info.ResultSchema = std::move(dataResult);
		registry.Register(info, &AssetGetData);

		info = RpcCommandInfo{};
		info.Method = "asset.thumbnail";
		info.Description = "The PNG of an asset's thumbnail. Spans frames while the cache builds it.";
		info.Flags = static_cast<RpcCommandFlags>(
			static_cast<uint32_t>(RpcCommandFlag::RequiresProject) | static_cast<uint32_t>(RpcCommandFlag::FrameSpanning));
		info.ParamsSchema = ParamsSchemaBuilder().Asset("Asset", true).Integer("Size", 32, 1024).Build();
		info.Example = Json::Document::object();
		info.Example["Asset"] = "Prefabs/Block.prefab";
		Json::Document thumbResult = Json::Document::object();
		thumbResult["type"] = "object";
		thumbResult["properties"] = Json::Document::object();
		thumbResult["properties"]["PngPath"] = Schema::String();
		info.ResultSchema = std::move(thumbResult);
		registry.Register(info, &AssetThumbnail);
	}
} // namespace Basalt::Editor
