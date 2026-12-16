#include "AssetDependencies.h"

#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <string>

namespace Basalt::Editor
{
	std::vector<AssetHandle> MaterialMapDependencies(const MaterialParameters& parameters)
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

	namespace
	{
		// One component's properties, as the scene document holds them: an object
		// whose keys are the reflected field names.
		void ScanComponent(const ComponentDescriptor& descriptor, const Json::Document& properties, std::vector<AssetHandle>& out)
		{
			if (!properties.is_object()) return;

			for (const FieldDescriptor& field : descriptor.Fields)
			{
				const auto found = properties.find(field.Name);
				if (found == properties.end()) continue;

				// Section 4.4.9 names the reflected AssetHandle fields and nothing
				// else, so the walk asks reflection which fields those are rather
				// than knowing the component layouts here.
				if (field.Type == FieldType::AssetHandle)
				{
					const Result<UUID> handle = Json::ToUUID(*found, field.Name);
					if (handle.IsOk() && handle.GetValue() != UUID::Invalid()) out.emplace_back(handle.GetValue());
				}
				else if (field.Type == FieldType::AssetHandleList)
				{
					const Result<std::vector<UUID>> handles = Json::ToUUIDList(*found, field.Name);
					if (!handles.IsOk()) continue;
					for (const UUID handle : handles.GetValue())
					{
						if (handle != UUID::Invalid()) out.emplace_back(handle);
					}
				}
			}
		}

		// Section 4.4.9 for a Scene or a Prefab document: every asset-handle field
		// of every component of every entity. A component the registry does not
		// know contributes nothing; the scene importer reports it (05 section
		// 5.5.3), and a scan has no business failing the same file twice.
		std::vector<AssetHandle> SceneDocumentDependencies(const Json::Document& document)
		{
			std::vector<AssetHandle> dependencies;
			if (!document.is_object()) return dependencies;
			const auto entities = document.find("Entities");
			if (entities == document.end() || !entities->is_array()) return dependencies;

			for (const Json::Document& entity : *entities)
			{
				const auto components = entity.find("Components");
				if (components == entity.end() || !components->is_object()) continue;

				for (const auto& [name, properties] : components->items())
				{
					const ComponentDescriptor* descriptor = ComponentRegistry::FindByName(name);
					if (descriptor == nullptr) continue;
					ScanComponent(*descriptor, properties, dependencies);
				}
			}
			return dependencies;
		}
	} // namespace

	std::vector<AssetHandle> ScanJsonDependencies(AssetType type, const std::filesystem::path& sourcePath)
	{
		if (type != AssetType::Material && type != AssetType::Scene && type != AssetType::Prefab)
		{
			// Scripts and textures have none (section 4.4.9), and an asset type
			// with no document at all is not scanned.
			return {};
		}

		const Result<Json::Document> parsed = Json::ParseFile(sourcePath);
		if (parsed.IsError()) return {};

		const Json::Document& document = parsed.GetValue();
		if (type == AssetType::Material)
		{
			const Result<MaterialParameters> parameters = AssetSerializer::MaterialParametersFrom(document);
			return parameters.IsOk() ? MaterialMapDependencies(parameters.GetValue()) : std::vector<AssetHandle>{};
		}
		return SceneDocumentDependencies(document);
	}
} // namespace Basalt::Editor
