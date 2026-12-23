// Editor/Source/Editor/Rpc/Handlers/AssetDocument.h: reading an asset file back into the
// document the `asset` RPC namespace answers with.

#include "AssetDocument.h"

#include "../../AssetPipeline/EditorAssetManager.h"
#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/SceneSerializer.h"

namespace Basalt::Editor
{
	bool HasReadableDocument(const AssetType type)
	{
		return type == AssetType::Material || type == AssetType::Scene || type == AssetType::Prefab;
	}

	namespace
	{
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

		// A prefab file is JSON as it stands too, and section 11.4.7's `asset.setData`
		// names Prefab beside Material, so the same "read what a write would patch" rule
		// applies: the file's own document, with the two header keys a reader needs.
		Result<Json::Document> ReadPrefabData(const EditorAssetManager& assets, const std::string& path)
		{
			const Result<std::string> text = FileSystem::ReadText(assets.GetAssetsDirectory() / std::filesystem::path(path));
			if (text.IsError()) return MakeError(text.GetError().Code, "cannot read '{}'", path);

			const Result<Json::Document> parsed = Json::Parse(text.GetValue(), path);
			if (parsed.IsError()) return MakeError(parsed.GetError().Code, "{}", parsed.GetError().Message);
			if (!parsed.GetValue().is_object()) return MakeError(ErrorCode::CorruptAsset, "'{}' is not a prefab document", path);

			Json::Document document = parsed.GetValue();
			if (!document.contains("Format")) document["Format"] = "Prefab";
			if (!document.contains("Version")) document["Version"] = SceneSerializer::CurrentVersion;

			Json::Document result = Json::Document::object();
			result["Data"] = std::move(document);
			return result;
		}
	} // namespace

	Result<Json::Document> ReadAssetDocument(const EditorAssetManager& assets, const AssetMetadata& metadata)
	{
		switch (metadata.Type)
		{
			case AssetType::Material:
				return ReadMaterialData(assets, metadata.Path);
			case AssetType::Scene:
				return ReadSceneData(assets, metadata.Path);
			case AssetType::Prefab:
				return ReadPrefabData(assets, metadata.Path);
			default:
				return MakeError(ErrorCode::ValidationFailed,
					"'{}' is a {} asset; only a Material, a Prefab or a Scene has content to read", metadata.Path,
					AssetTypeToString(metadata.Type));
		}
	}
} // namespace Basalt::Editor
