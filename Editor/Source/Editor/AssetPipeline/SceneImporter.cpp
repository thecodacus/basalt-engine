#include "SceneImporter.h"

#include "AssetDependencies.h"
#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/SceneAsset.h"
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
		constexpr std::string_view Extensions[] = { ".scene" };
	} // namespace

	std::span<const std::string_view> SceneImporter::GetExtensions() const
	{
		return Extensions;
	}

	Json::Document SceneImporter::GetDefaultSettings() const
	{
		return Json::Document::object();
	}

	Result<void> SceneImporter::ValidateSettings(const Json::Document& settings) const
	{
		// Section 4.4.1 gives a Scene no settings at all, so any key here is a
		// mistake in a `.meta` file: reported and ignored, as section 4.4 asks
		// for unknown keys.
		for (const auto& [key, value] : settings.items())
		{
			BS_CORE_WARN_TAG("Asset", "the scene importer has no setting '{}'; ignored", key);
			(void)value;
		}
		return {};
	}

	Result<ImportResult> SceneImporter::Import(const ImportContext& context)
	{
		const Result<std::vector<uint8_t>> source = FileSystem::ReadBytes(context.SourcePath);
		if (source.IsError()) return MakeError(source.GetError().Code, "{}", source.GetError().Message);

		const std::string text(source.GetValue().begin(), source.GetValue().end());
		const Result<Json::Document> parsed = Json::Parse(text, context.AssetsRelativePath);
		if (parsed.IsError()) return MakeError(ErrorCode::ParseError, "{}", parsed.GetError().Message);

		Json::Document document = parsed.GetValue();
		// The format and the version are checked here, as section 4.4.5 has every
		// JSON importer do; the migrations themselves run when the document becomes
		// a Scene, because a scene file is also read straight from disk by the
		// editor's own scene loader.
		if (!document.is_object()) return MakeError(ErrorCode::ParseError, "a scene file is a JSON object");
		const auto format = document.find("Format");
		if (format == document.end() || !format->is_string() || format->get<std::string>() != "Scene")
			return MakeError(ErrorCode::ParseError, "a scene file's Format is not \"Scene\"");
		const auto version = document.find("Version");
		if (version == document.end() || !version->is_number_integer())
			return MakeError(ErrorCode::ParseError, "a scene file has no integer Version");
		if (version->get<long long>() > SceneSerializer::CurrentVersion)
			return MakeError(ErrorCode::VersionTooNew, "scene file version {} is newer than this build reads",
				static_cast<long long>(version->get<long long>()));

		auto scene = CreateRef<SceneAsset>();
		scene->SetData(std::move(document));

		ImportResult result;
		const Result<std::vector<uint8_t>> blob = AssetSerializer::Serialize(*scene);
		if (blob.IsError()) return MakeError(blob.GetError().Code, "{}", blob.GetError().Message);

		result.Blob = blob.GetValue();
		// Section 4.4.9: the handles the document names are the scene's
		// dependencies, read from the file rather than from the loaded asset.
		result.Dependencies = ScanJsonDependencies(AssetType::Scene, context.SourcePath);
		return result;
	}
} // namespace Basalt::Editor
