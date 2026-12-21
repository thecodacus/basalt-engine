#include "PrefabImporter.h"

#include "AssetDependencies.h"
#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/Prefab.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		constexpr std::string_view Extensions[] = { ".prefab" };

		// The prefab root (05 section 5.6.1): the ID the document states, or the one
		// entity that has no Parent. Read here rather than from the loaded asset
		// because the importer is what fills it in.
		UUID RootOf(const Json::Document& document)
		{
			if (const auto root = document.find("Root"); root != document.end() && root->is_string())
			{
				if (const Result<UUID> parsed = Json::ToUUID(*root, "/Root"); parsed.IsOk()) return parsed.GetValue();
			}
			const auto entities = document.find("Entities");
			if (entities == document.end() || !entities->is_array()) return UUID(0);
			for (const Json::Document& entity : *entities)
			{
				if (!entity.is_object() || entity.contains("Parent")) continue;
				if (const Result<UUID> parsed = Json::ToUUID(entity, "/Entities/ID"); parsed.IsOk()) return parsed.GetValue();
			}
			return UUID(0);
		}
	} // namespace

	std::span<const std::string_view> PrefabImporter::GetExtensions() const
	{
		return Extensions;
	}

	Json::Document PrefabImporter::GetDefaultSettings() const
	{
		return Json::Document::object();
	}

	Result<void> PrefabImporter::ValidateSettings(const Json::Document& settings) const
	{
		// Section 4.4.1 gives a Prefab no settings, so any key here is a mistake in
		// a `.meta` file: reported and ignored, as section 4.4 asks for unknown keys.
		for (const auto& [key, value] : settings.items())
		{
			BS_CORE_WARN_TAG("Asset", "the prefab importer has no setting '{}'; ignored", key);
			(void)value;
		}
		return {};
	}

	Result<ImportResult> PrefabImporter::Import(const ImportContext& context)
	{
		const Result<std::vector<uint8_t>> source = FileSystem::ReadBytes(context.SourcePath);
		if (source.IsError()) return MakeError(source.GetError().Code, "{}", source.GetError().Message);

		const std::string text(source.GetValue().begin(), source.GetValue().end());
		const Result<Json::Document> parsed = Json::Parse(text, context.AssetsRelativePath);
		if (parsed.IsError()) return MakeError(ErrorCode::ParseError, "{}", parsed.GetError().Message);

		Json::Document document = parsed.GetValue();
		if (!document.is_object()) return MakeError(ErrorCode::ParseError, "a prefab file is a JSON object");
		const auto format = document.find("Format");
		if (format == document.end() || !format->is_string() || format->get<std::string>() != "Prefab")
			return MakeError(ErrorCode::ParseError, "a prefab file's Format is not \"Prefab\"");
		const auto version = document.find("Version");
		if (version == document.end() || !version->is_number_integer())
			return MakeError(ErrorCode::ParseError, "a prefab file has no integer Version");
		if (version->get<long long>() > SceneSerializer::CurrentVersion)
			return MakeError(ErrorCode::VersionTooNew, "prefab file version {} is newer than this build reads",
				static_cast<long long>(version->get<long long>()));

		auto prefab = CreateRef<Prefab>();
		prefab->SetData(std::move(document), RootOf(prefab->GetDocument()));

		ImportResult result;
		const Result<std::vector<uint8_t>> blob = AssetSerializer::Serialize(*prefab);
		if (blob.IsError()) return MakeError(blob.GetError().Code, "{}", blob.GetError().Message);

		result.Blob = blob.GetValue();
		// Section 4.4.9: the handles the document names are the prefab's
		// dependencies, read from the file rather than from the loaded asset.
		result.Dependencies = ScanJsonDependencies(AssetType::Prefab, context.SourcePath);
		return result;
	}
} // namespace Basalt::Editor
