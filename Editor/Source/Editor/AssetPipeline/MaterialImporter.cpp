#include "MaterialImporter.h"

#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Serialization/JsonMigrations.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		constexpr std::string_view Extensions[] = { ".mat" };

		// Section 4.4.9: for a Material the dependencies are its five map fields.
		std::vector<AssetHandle> DependenciesOf(const MaterialParameters& parameters)
		{
			std::vector<AssetHandle> dependencies;
			const AssetHandle maps[] = { parameters.BaseColorMap, parameters.MetallicRoughnessMap, parameters.NormalMap,
				parameters.OcclusionMap, parameters.EmissiveMap };
			for (const AssetHandle map : maps)
			{
				if (map.IsValid()) dependencies.push_back(map);
			}
			return dependencies;
		}
	} // namespace

	std::span<const std::string_view> MaterialImporter::GetExtensions() const
	{
		return Extensions;
	}

	Json::Document MaterialImporter::GetDefaultSettings() const
	{
		return Json::Document::object();
	}

	Result<void> MaterialImporter::ValidateSettings(const Json::Document& settings) const
	{
		// Section 4.4.1 gives a Material no settings at all, so any key here is a
		// mistake in a `.meta` file. It is reported and ignored rather than
		// failing the import, as section 4.4 asks for unknown keys.
		for (const auto& [key, value] : settings.items())
		{
			BS_CORE_WARN_TAG("Asset", "the material importer has no setting '{}'; ignored", key);
			(void)value;
		}
		return {};
	}

	Result<ImportResult> MaterialImporter::Import(const ImportContext& context)
	{
		const Result<std::vector<uint8_t>> source = FileSystem::ReadBytes(context.SourcePath);
		if (source.IsError()) return MakeError(source.GetError().Code, "{}", source.GetError().Message);

		const std::string text(source.GetValue().begin(), source.GetValue().end());
		const Result<Json::Document> parsed = Json::Parse(text, context.AssetsRelativePath);
		if (parsed.IsError()) return MakeError(ErrorCode::ParseError, "{}", parsed.GetError().Message);

		Json::Document document = parsed.GetValue();
		// Section 4.4.5: the format is checked here and the migrations run before
		// anything reads a field, so an older file loads and a newer one fails
		// with the message of 03-CoreSystems.md section 3.11.3.
		const Result<void> upgraded = JsonMigrations::Upgrade(document, MaterialFileFormat);
		if (upgraded.IsError()) return MakeError(upgraded.GetError().Code, "{}", upgraded.GetError().Message);

		const Result<MaterialParameters> parameters = AssetSerializer::MaterialParametersFrom(document);
		if (parameters.IsError()) return MakeError(parameters.GetError().Code, "{}", parameters.GetError().Message);

		ImportResult result;

		// A key the material does not define is a typo in a file an agent or a
		// human wrote, so it warns and is ignored (section 4.4's rule for unknown
		// keys). The known keys are the ones the document writer emits, which is
		// what keeps this list from drifting away from the format.
		const Json::Document known = AssetSerializer::MaterialDocument(MaterialParameters{});
		for (const auto& [key, value] : document.items())
		{
			if (known.contains(key)) continue;
			(void)value;
			result.Warnings.push_back("unknown key '" + key + "'; ignored");
		}

		auto material = CreateRef<Material>();
		// SetParameters rather than the load-only setter: a hand-edited file gets
		// the same clamping and the same one Warn per field that a runtime edit
		// gets, so the object in the editor and the object the renderer builds are
		// the same object.
		material->SetParameters(parameters.GetValue());

		const Result<std::vector<uint8_t>> blob = AssetSerializer::Serialize(*material);
		if (blob.IsError()) return MakeError(blob.GetError().Code, "{}", blob.GetError().Message);

		result.Blob = blob.GetValue();
		result.Dependencies = DependenciesOf(material->GetParameters());
		return result;
	}
} // namespace Basalt::Editor
