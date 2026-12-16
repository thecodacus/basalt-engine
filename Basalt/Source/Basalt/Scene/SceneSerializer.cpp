// SceneSerializer, docs/design/05-ECS-Scene.md section 5.5.

#include "Basalt/Scene/SceneSerializer.h"

#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Basalt
{
	namespace
	{
		// The components section 5.4.1 step 4 keeps out of the `Components`
		// object: ID, Name and Relationship are the entity object's header keys,
		// WorldTransform is a runtime cache, and Inactive is written as the
		// entity's `Active` key (section 5.2.7). PendingDestroyTag is a runtime
		// tag that is never registered, so it cannot reach a file at all.
		// The path segment of the error messages of section 5.5.3.
		std::string EntityContext(size_t index)
		{
			return "/Entities/" + std::to_string(index);
		}

		// One entity object of section 5.5.1.
		Json::Document SerializeEntity(Entity entity)
		{
			Json::Document object = Json::Document::object();
			object["ID"] = entity.GetUUID().ToString();
			object["Name"] = entity.GetName();
			if (!entity.IsActiveSelf())
			{
				object["Active"] = false; // omitted when true (section 5.5.1)
			}
			const Entity parent = entity.GetParent();
			if (parent.IsValid())
			{
				object["Parent"] = parent.GetUUID().ToString();
			}

			// Components in registration order, which is the row order of
			// section 5.2.1 (section 5.5.3).
			Json::Document components = Json::Document::object();
			for (const ComponentDescriptor& descriptor : ComponentRegistry::GetAll())
			{
				if (SceneSerializer::IsEntityLevelComponent(descriptor.Name))
				{
					continue;
				}
				if (descriptor.Has == nullptr || !descriptor.Has(entity))
				{
					continue;
				}
				void* const component = descriptor.TryGet(entity);
				BS_CORE_ASSERT(component != nullptr, "component '{}' reported Has() but TryGet() returned null", descriptor.Name);
				components[descriptor.Name] = ComponentRegistry::Serialize(descriptor, component, true);
			}
			object["Components"] = std::move(components);
			return object;
		}

		// Rewrites the entity IDs of one entity object: `ID`, `Parent` and every
		// EntityRef or UUIDList field of every component that `remap` covers.
		void RemapEntityObject(Json::Document& object, const std::unordered_map<UUID, UUID>& remap)
		{
			auto remapOne = [&remap](const Json::Document& value) -> std::optional<UUID>
			{
				const Result<UUID> id = Json::ToUUID(value, "/ID");
				if (!id)
				{
					return std::nullopt;
				}
				const auto it = remap.find(id.GetValue());
				return it == remap.end() ? std::nullopt : std::optional{ it->second };
			};

			const Json::Document* idValue = Json::FindMember(object, "ID");
			if (idValue != nullptr)
			{
				if (const std::optional<UUID> replaced = remapOne(*idValue); replaced)
				{
					object["ID"] = replaced->ToString();
				}
			}
			const Json::Document* parentValue = Json::FindMember(object, "Parent");
			if (parentValue != nullptr && !parentValue->is_null())
			{
				if (const std::optional<UUID> replaced = remapOne(*parentValue); replaced)
				{
					object["Parent"] = replaced->ToString();
				}
			}

			if (!object.contains("Components") || !object["Components"].is_object())
			{
				return;
			}
			// Taken by reference rather than through FindMember: the rewrite has to
			// reach the values, and FindMember hands out a const pointer.
			Json::Document& componentsValue = object["Components"];
			for (auto& [componentName, fields] : componentsValue.items())
			{
				const ComponentDescriptor* descriptor = ComponentRegistry::FindByName(componentName);
				if (descriptor == nullptr)
				{
					continue; // an unknown component has no reflected fields to remap
				}
				if (!fields.is_object())
				{
					continue;
				}
				for (auto& [fieldName, value] : fields.items())
				{
					const FieldDescriptor* field = descriptor->FindField(fieldName);
					if (field == nullptr)
					{
						continue;
					}
					// Prefab.SourceEntity names an entity inside the prefab asset,
					// not one in this scene, so duplication leaves it alone
					// (section 5.2.6).
					if (componentName == "Prefab" && fieldName == "SourceEntity")
					{
						continue;
					}

					if (field->Type == FieldType::EntityRef)
					{
						if (const std::optional<UUID> replaced = remapOne(value); replaced)
						{
							value = replaced->ToString();
						}
					}
					else if (field->Type == FieldType::UUIDList)
					{
						std::string context = "/";
						context += componentName;
						context += "/";
						context += fieldName;
						const Result<std::vector<UUID>> decoded = Json::ToUUIDList(value, context);
						if (!decoded)
						{
							continue;
						}
						std::vector<UUID> ids = decoded.GetValue();
						bool changed = false;
						for (UUID& id : ids)
						{
							const auto it = remap.find(id);
							if (it != remap.end())
							{
								id = it->second;
								changed = true;
							}
						}
						if (changed)
						{
							value = Json::FromUUIDList(ids);
						}
					}
					// NOTE (M11): the values of Script.Properties whose schema type
					// is Entity are remapped too (section 5.4.2 step 4); the
					// property schema arrives with the scripting milestone.
				}
			}
		}
	} // namespace

	bool SceneSerializer::IsEntityLevelComponent(std::string_view name)
	{
		return name == "ID" || name == "Name" || name == "Relationship" || name == "WorldTransform" || name == "Inactive";
	}

	void SceneSerializer::CollectSubtree(Entity root, std::vector<Entity>& out)
	{
		out.push_back(root);
		for (Entity child : root.GetChildren())
		{
			CollectSubtree(child, out);
		}
	}

	Json::Document SceneSerializer::Serialize(const Scene& scene)
	{
		Json::Document document = Json::Document::object();
		document["Format"] = "Scene";
		document["Version"] = CurrentVersion;
		document["Name"] = scene.GetName();
		// NOTE (M3.6): the `Settings` object of section 5.5.1 is written here
		// once SceneSettings exists; section 5.1.2 defines it and no milestone
		// before M3.6 needs it.
		document["Entities"] = Json::Document::array();
		for (UUID rootUuid : scene.GetRootEntities())
		{
			const Entity root = scene.FindEntityByUUID(rootUuid);
			if (!root.IsValid())
			{
				continue; // a stale root UUID
			}
			std::vector<Entity> subtree;
			CollectSubtree(root, subtree);
			for (const Entity& entity : subtree)
			{
				document["Entities"].push_back(SerializeEntity(entity));
			}
		}
		return document;
	}

	Json::Document SceneSerializer::SerializeEntities(const Scene& scene, Entity root)
	{
		Json::Document entities = Json::Document::array();
		if (!root.IsValid() || root.GetScene() != &scene)
		{
			return entities;
		}
		std::vector<Entity> subtree;
		CollectSubtree(root, subtree);
		for (const Entity& entity : subtree)
		{
			entities.push_back(SerializeEntity(entity));
		}
		return entities;
	}

	void SceneSerializer::RemapEntityUuids(Json::Document& entities, const std::unordered_map<UUID, UUID>& remap)
	{
		if (remap.empty() || !entities.is_array())
		{
			return;
		}
		for (Json::Document& object : entities)
		{
			if (object.is_object())
			{
				RemapEntityObject(object, remap);
			}
		}
	}

	Result<void> SceneSerializer::Deserialize(const Json::Document& document, Scene& scene)
	{
		const Json::Document* formatValue = Json::FindMember(document, "Format");
		if (formatValue == nullptr || !formatValue->is_string() || formatValue->get<std::string>() != "Scene")
		{
			return MakeError(ErrorCode::ValidationFailed, "Not a scene file");
		}

		const Json::Document* versionValue = Json::FindMember(document, "Version");
		if (versionValue == nullptr)
		{
			return MakeError(ErrorCode::ValidationFailed, "Scene file has no Version");
		}
		const Result<int32_t> version = Json::ToInt32(*versionValue, "/Version");
		if (!version)
		{
			return version.GetError();
		}
		if (version.GetValue() > CurrentVersion)
		{
			return MakeError(ErrorCode::VersionTooNew, "Scene format version {} is newer than {}", version.GetValue(), CurrentVersion);
		}
		// NOTE (M3.6): JsonMigrations::Upgrade runs the registered steps from an
		// older version up to CurrentVersion and reports VersionUnsupported when
		// a step is missing; version 1 is the only one this build knows.

		const Json::Document* nameValue = Json::FindMember(document, "Name");
		if (nameValue != nullptr)
		{
			const Result<std::string> name = Json::ToString(*nameValue, "/Name");
			if (!name)
			{
				return name.GetError();
			}
			scene.SetName(name.GetValue());
		}

		const Json::Document* entitiesValue = Json::FindMember(document, "Entities");
		if (entitiesValue == nullptr)
		{
			return MakeError(ErrorCode::ValidationFailed, "Scene file has no Entities");
		}
		if (const Result<std::vector<Entity>> created = DeserializeEntities(*entitiesValue, scene); !created)
		{
			return created.GetError();
		}
		return {};
	}

	Result<std::vector<Entity>> SceneSerializer::DeserializeEntities(const Json::Document& entities, Scene& scene)
	{
		if (!entities.is_array())
		{
			return MakeError(ErrorCode::ValidationFailed, "Entities must be an array");
		}

		// Section 5.5.3 step 2: create every entity with its ID and Name, in
		// file order; that order is what stamps CreationIndex.
		std::vector<Entity> created;
		created.reserve(entities.size());
		for (size_t index = 0; index < entities.size(); ++index)
		{
			const Json::Document& object = entities[index];
			const std::string context = EntityContext(index);
			if (!object.is_object())
			{
				return MakeError(ErrorCode::ValidationFailed, "{}: an entity must be an object", context);
			}
			const Json::Document* idValue = Json::FindMember(object, "ID");
			if (idValue == nullptr)
			{
				return MakeError(ErrorCode::ValidationFailed, "{}: an entity has no ID", context);
			}
			const Result<UUID> id = Json::ToUUID(*idValue, context + "/ID");
			if (!id)
			{
				return id.GetError();
			}
			const Json::Document* nameValue = Json::FindMember(object, "Name");
			if (nameValue == nullptr)
			{
				return MakeError(ErrorCode::ValidationFailed, "{}: an entity has no Name", context);
			}
			const Result<std::string> name = Json::ToString(*nameValue, context + "/Name");
			if (!name)
			{
				return name.GetError();
			}
			// NOTE (M3.6): section 5.5.3 step 5 gives a duplicate ID a fresh one
			// and logs a Warn; until then a collision is reported instead, since
			// silently reusing it would lose the reference the file holds.
			if (scene.FindEntityByUUID(id.GetValue()).IsValid())
			{
				return MakeError(ErrorCode::AlreadyExists, "{}: entity ID {} already exists", context, id.GetValue().ToString());
			}
			created.push_back(scene.CreateEntityWithUUID(id.GetValue(), name.GetValue()));
		}

		// Section 5.5.3 step 3: resolve the parents. A second pass over the
		// created entities is what lets a parent appear after its child in the
		// file.
		for (size_t index = 0; index < entities.size(); ++index)
		{
			const Json::Document& object = entities[index];
			const std::string context = EntityContext(index);
			const Json::Document* parentValue = Json::FindMember(object, "Parent");
			if (parentValue == nullptr || parentValue->is_null())
			{
				continue; // a root
			}
			const Result<UUID> parentUuid = Json::ToUUID(*parentValue, context + "/Parent");
			if (!parentUuid)
			{
				return parentUuid.GetError();
			}
			const Entity parent = scene.FindEntityByUUID(parentUuid.GetValue());
			if (!parent.IsValid())
			{
				BS_CORE_WARN_TAG("Scene", "Entity {} has a parent {} that the file does not define; it becomes a root",
					created[index].GetUUID().ToString(), parentUuid.GetValue().ToString());
				continue;
			}
			if (const Result<void> parented = scene.SetParent(created[index], parent); !parented)
			{
				return parented.GetError();
			}
		}

		// Section 5.5.3 step 3.2 and the `Active` key of section 5.5.1.
		for (size_t index = 0; index < entities.size(); ++index)
		{
			const Json::Document& object = entities[index];
			const std::string context = EntityContext(index);
			const Json::Document* componentsValue = Json::FindMember(object, "Components");
			if (componentsValue != nullptr)
			{
				if (!componentsValue->is_object())
				{
					return MakeError(ErrorCode::ValidationFailed, "{}: Components must be an object", context);
				}
				for (const auto& [componentName, fields] : componentsValue->items())
				{
					const ComponentDescriptor* descriptor = ComponentRegistry::FindByName(componentName);
					if (descriptor == nullptr)
					{
						// NOTE (M3.6): section 5.5.3 step 3.1 moves unknown
						// component names into the entity's `_unknown` bag and
						// re-emits them on save, with one Warn per file.
						BS_CORE_WARN_TAG("Scene", "Unknown component '{}' on entity {}", componentName, created[index].GetName());
						continue;
					}
					// Add asserts when the component is already present (03
					// section 3.10.3), and a file may name one of the components
					// every entity always carries (section 5.2.1), so those are
					// fetched rather than added.
					void* component = nullptr;
					if (descriptor->Has != nullptr && descriptor->Has(created[index]))
					{
						component = descriptor->TryGet(created[index]);
					}
					else
					{
						BS_CORE_ASSERT(descriptor->Add != nullptr, "component '{}' has no Add hook", componentName);
						component = descriptor->Add(created[index]);
					}
					if (component == nullptr)
					{
						continue; // a tag component carries no fields
					}
					if (const Result<PatchResult> patched =
							ComponentRegistry::ApplyPatch(*descriptor, component, fields, PatchSource::Internal);
						!patched)
					{
						// NOTE (M3.6): section 5.5.3 step 3.3 retries a rejected
						// patch one field at a time, so one invalid field cannot
						// cost the entity the rest of its component data.
						return MakeError(ErrorCode::ValidationFailed, "{}: {}: {}", context, componentName, patched.GetError().Message);
					}
				}
			}

			const Json::Document* activeValue = Json::FindMember(object, "Active");
			if (activeValue != nullptr)
			{
				const Result<bool> active = Json::ToBool(*activeValue, context + "/Active");
				if (!active)
				{
					return active.GetError();
				}
				created[index].SetActive(active.GetValue());
			}
		}

		// Section 5.5.3 step 6.
		TransformSystem::Update(scene);
		return created;
	}
}
