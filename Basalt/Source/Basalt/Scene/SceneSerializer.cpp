// SceneSerializer, docs/design/05-ECS-Scene.md section 5.5.

#include "Basalt/Scene/SceneSerializer.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Basalt/Serialization/JsonMigrations.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Basalt
{
	namespace
	{
		// The scene format's version, registered before main: 03-CoreSystems.md
		// section 3.11.2 fills the registry at startup on the main thread, and a
		// version set later -- by a test that installs its own chain -- must win.
		// NOTE (M3.6): the engine's own steps register here, oldest first, as the
		// format grows past version 1 (section 5.5.4); there are none yet.
		[[maybe_unused]] const bool SceneFormatRegistered = []
		{
			JsonMigrations::SetCurrentVersion("Scene", SceneSerializer::CurrentVersion);
			return true;
		}();
		// The components section 5.4.1 step 4 keeps out of the `Components`
		// object: ID, Name and Relationship are the entity object's header keys,
		// WorldTransform is a runtime cache, and Inactive is written as the
		// entity's `Active` key (section 5.2.7). PendingDestroyTag is a runtime
		// tag that is never registered, so it cannot reach a file at all.
		// The `_unknown` bag key of section 5.5.3 rule 3.1: the component name on
		// its own for a component this build does not know, "<Component>.<Field>"
		// for a field the component does not have.
		std::string UnknownKey(std::string_view component, std::string_view field)
		{
			std::string key(component);
			if (!field.empty())
			{
				key += '.';
				key += field;
			}
			return key;
		}

		// Section 5.5.3 rule 4.3: a rejected component is retried one field at a
		// time. Each invalid field keeps its default and logs one Error; the rest
		// of the component still loads, so this never fails the load.
		void ApplyFieldByField(const ComponentDescriptor& descriptor, void* component, const Json::Document& fields,
			const std::string& context, const UUID& entityUuid, const std::string& componentName)
		{
			for (const auto& [fieldName, value] : fields.items())
			{
				Json::Document single = Json::Document::object();
				single[fieldName] = value;
				const Result<PatchResult> patched = ComponentRegistry::ApplyPatch(descriptor, component, single, PatchSource::Internal);
				if (!patched)
				{
					// NOTE (M3.6): the message of section 5.5.3 rule 4.3 starts with
					// the file's name, which Deserialize never sees; the entity path
					// stands in for it.
					BS_CORE_ERROR_TAG("Scene", "{}: entity {} {}.{}: {}", context, entityUuid.ToString(), componentName, fieldName,
						patched.GetError().Message);
				}
			}
		}

		// The path segment of the error messages of section 5.5.3.
		std::string EntityContext(size_t index)
		{
			return "/Entities/" + std::to_string(index);
		}

		// One entity object of section 5.5.1. `unknown` is the entity's bag from
		// the last load, or null; it is written back unchanged so that data this
		// build does not understand survives a load and save (section 5.5.3).
		Json::Document SerializeEntityObject(Entity entity, const Json::Document* unknown)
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
			if (unknown != nullptr && !unknown->empty())
			{
				object["_unknown"] = *unknown;
			}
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
					// Script.Properties Entity values are remapped by
					// RemapScriptEntityProperties, which reads the schema from the
					// Script asset; this field loop has no asset manager.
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
		// Section 5.5.1: omitted keys are defaults, so a scene at the defaults
		// writes an empty object and a scene that overrides something writes only
		// the keys it overrides.
		document["Settings"] = SettingsToJson(scene.GetSettings());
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
				const auto it = scene.m_UnknownEntityData.find(entity.GetUUID());
				document["Entities"].push_back(
					SerializeEntityObject(entity, it == scene.m_UnknownEntityData.end() ? nullptr : &it->second));
			}
		}
		return document;
	}

	Json::Document SceneSerializer::SerializeEntity(const Scene& scene, Entity entity)
	{
		const auto it = scene.m_UnknownEntityData.find(entity.GetUUID());
		return SerializeEntityObject(entity, it == scene.m_UnknownEntityData.end() ? nullptr : &it->second);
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
			const auto it = scene.m_UnknownEntityData.find(entity.GetUUID());
			entities.push_back(SerializeEntityObject(entity, it == scene.m_UnknownEntityData.end() ? nullptr : &it->second));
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

	void SceneSerializer::RemapScriptEntityProperties(
		Json::Document& entities, const std::unordered_map<UUID, UUID>& remap, AssetManagerBase* assets)
	{
		if (remap.empty() || assets == nullptr || !entities.is_array())
		{
			return;
		}
		for (Json::Document& object : entities)
		{
			if (!object.is_object() || !object.contains("Components") || !object["Components"].is_object())
			{
				continue;
			}
			Json::Document& components = object["Components"];
			if (!components.contains("Script") || !components["Script"].is_object())
			{
				continue;
			}
			Json::Document& scriptComponent = components["Script"];
			// The Script asset handle names the schema; without one, or with one
			// that cannot be loaded, there is no type to read and nothing to remap.
			if (!scriptComponent.contains("Script"))
			{
				continue;
			}
			const Result<UUID> handle = Json::ToUUID(scriptComponent["Script"], "/Components/Script/Script");
			if (!handle || !handle.GetValue().IsValid())
			{
				continue;
			}
			const auto scriptAsset = std::dynamic_pointer_cast<ScriptAsset>(assets->GetAsset(handle.GetValue()));
			if (scriptAsset == nullptr)
			{
				continue;
			}
			if (!scriptComponent.contains("Properties") || !scriptComponent["Properties"].is_object())
			{
				continue;
			}
			Json::Document& properties = scriptComponent["Properties"];
			for (auto& [name, value] : properties.items())
			{
				const ScriptPropertyDesc* schema = nullptr;
				for (const ScriptPropertyDesc& property : scriptAsset->GetProperties())
				{
					if (property.Name == name)
					{
						schema = &property;
						break;
					}
				}
				if (schema == nullptr || schema->Type != ScriptPropertyType::Entity)
				{
					continue;
				}
				// An unset reference is null, which ToUUID answers as Invalid; that
				// is never in the remap, so it is left alone.
				const Result<UUID> referenced = Json::ToUUID(value, "/Components/Script/Properties");
				if (!referenced)
				{
					continue;
				}
				const auto it = remap.find(referenced.GetValue());
				if (it != remap.end())
				{
					value = it->second.ToString();
				}
			}
		}
	}

	Result<void> SceneSerializer::Deserialize(const Json::Document& document, Scene& scene)
	{
		std::vector<std::string> unknownNames;
		Result<void> result = LoadDocument(document, scene, &scene.m_UnknownEntityData, &unknownNames);

		// One Scene error per failed load; the caller still gets the Result, and
		// an expected failure is declared with ExpectLogError rather than left to
		// look like a bug (13-Testing.md section 13.2.1).
		if (!result)
		{
			BS_CORE_ERROR_TAG("Scene", "{}", result.GetError().Message);
			return result;
		}

		// One Warn per file lists everything that was preserved but not
		// understood (section 5.5.3 rule 3.1).
		if (!unknownNames.empty())
		{
			std::string listed;
			for (size_t index = 0; index < unknownNames.size(); ++index)
			{
				if (index != 0)
				{
					listed += ", ";
				}
				listed += unknownNames[index];
			}
			BS_CORE_WARN_TAG("Scene", "Preserved {} unknown item(s) for a later build: {}", unknownNames.size(), listed);
		}
		return {};
	}

	Result<std::vector<Entity>> SceneSerializer::DeserializeEntities(const Json::Document& entities, Scene& scene)
	{
		// The duplicate and prefab paths work on documents this process wrote, so
		// there is nothing to preserve; NOTE (M13): prefab instantiation reads
		// asset files and will need the bag.
		return DeserializeEntitiesImpl(entities, scene, nullptr, nullptr);
	}

	Result<void> SceneSerializer::LoadDocument(const Json::Document& document, Scene& scene,
		std::unordered_map<UUID, Json::Document>* unknownData, std::vector<std::string>* unknownNames)
	{
		// Section 5.5.4: the format check, the version check and the migration
		// steps are one job, so JsonMigrations does all three. Migration steps
		// edit the document in place and the specified signature takes it by const
		// reference, so they run on a copy; the file on disk is never rewritten
		// either way (03-CoreSystems.md section 3.11.2).
		Json::Document migrated = document;
		if (Result<void> upgraded = JsonMigrations::Upgrade(migrated, "Scene"); !upgraded)
		{
			return upgraded;
		}

		const Json::Document* nameValue = Json::FindMember(migrated, "Name");
		if (nameValue != nullptr)
		{
			const Result<std::string> name = Json::ToString(*nameValue, "/Name");
			if (!name)
			{
				return name.GetError();
			}
			scene.SetName(name.GetValue());
		}

		// Section 5.1.2's per-scene values. A malformed one is a ValidationFailed for
		// the whole file rather than a default: a scene whose gravity does not parse
		// is a scene whose simulation would be wrong in a way nobody would notice.
		if (const Json::Document* settingsValue = Json::FindMember(migrated, "Settings"); settingsValue != nullptr)
		{
			if (Result<void> settings = LoadSettings(*settingsValue, scene); !settings)
			{
				return settings.GetError();
			}
		}

		const Json::Document* entitiesValue = Json::FindMember(migrated, "Entities");
		if (entitiesValue == nullptr)
		{
			return MakeError(ErrorCode::ValidationFailed, "Scene file has no Entities");
		}
		if (const Result<std::vector<Entity>> created = DeserializeEntitiesImpl(*entitiesValue, scene, unknownData, unknownNames); !created)
		{
			return created.GetError();
		}
		return {};
	}

	Result<void> SceneSerializer::LoadSettings(const Json::Document& document, Scene& scene)
	{
		SceneSettings settings;
		// The ranges and the error messages belong to the values themselves
		// (Scene.h), not to the file format: the RPC of 11-AgentControl.md section
		// 11.4.4 holds the same three values.
		if (Result<void> decoded = SettingsFromJson(document, settings); !decoded)
		{
			return decoded.GetError();
		}
		scene.SetSettings(settings);
		return {};
	}

	Result<std::vector<Entity>> SceneSerializer::DeserializeEntitiesImpl(const Json::Document& entities, Scene& scene,
		std::unordered_map<UUID, Json::Document>* unknownData, std::vector<std::string>* unknownNames)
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
			if (!id.GetValue().IsValid())
			{
				// The all-zero UUID is not a valid entity (03-CoreSystems.md
				// section 3.1.2), and CreateEntityWithUUID would assert on it.
				return MakeError(ErrorCode::ValidationFailed, "{}/ID: {} is not a valid entity UUID", context, id.GetValue().ToString());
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
			// Section 5.5.3 rule 5: an ID the scene already holds gets a fresh one,
			// because dropping the entity would break every reference the rest of
			// the file makes to it.
			UUID entityUuid = id.GetValue();
			if (scene.FindEntityByUUID(entityUuid).IsValid())
			{
				const UUID fresh = UUID();
				BS_CORE_WARN_TAG(
					"Scene", "{}: entity ID {} already exists; the entity became {}", context, entityUuid.ToString(), fresh.ToString());
				entityUuid = fresh;
			}
			created.push_back(scene.CreateEntityWithUUID(entityUuid, name.GetValue()));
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
					// Section 5.5.3 rule 4.2: the components that are the entity
					// object's own keys are not entries of the Components object.
					// A file that carries one anyway has it ignored rather than
					// applied a second time.
					if (SceneSerializer::IsEntityLevelComponent(componentName))
					{
						continue;
					}

					const ComponentDescriptor* descriptor = ComponentRegistry::FindByName(componentName);
					// A tag component has no value to patch, so its hooks are all
					// null; whatever the file wrote for one is preserved rather
					// than applied to nothing.
					const bool hasNoValue = descriptor != nullptr && (descriptor->Add == nullptr || descriptor->TryGet == nullptr);
					if (descriptor == nullptr || hasNoValue || !fields.is_object())
					{
						// Section 5.5.3 rule 4.1: a component this build does not
						// know, one it cannot hold a value for, or one whose value
						// is not a field object, is preserved verbatim for the
						// build that does.
						if (unknownData != nullptr)
						{
							(*unknownData)[created[index].GetUUID()][UnknownKey(componentName, "")] = fields;
						}
						if (unknownNames != nullptr)
						{
							unknownNames->push_back(componentName);
						}
						continue;
					}
					// Everything this component has no reflection for goes to the
					// bag first, so ApplyPatch only ever sees fields it knows.
					Json::Document entityUnknown = Json::Document::object();
					const Json::Document knownFields = SplitKnownFields(*descriptor, fields, componentName, entityUnknown, unknownNames);

					if (unknownData != nullptr && !entityUnknown.empty())
					{
						(*unknownData)[created[index].GetUUID()] = std::move(entityUnknown);
					}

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
					// Add asserts when the component is already present (03
					// section 3.10.3), and a file may name one of the components
					// every entity always carries (section 5.2.1), so those are
					// fetched rather than added.
					if (component == nullptr)
					{
						continue; // a tag component carries no fields
					}
					if (const Result<PatchResult> patched =
							ComponentRegistry::ApplyPatch(*descriptor, component, knownFields, PatchSource::Internal);
						!patched)
					{
						// Section 5.5.3 rule 4.3: a whole component is rejected as
						// one unit, so it is retried field by field; one field this
						// build cannot read must not cost the entity the rest.
						ApplyFieldByField(*descriptor, component, knownFields, context, created[index].GetUUID(), componentName);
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

	Json::Document SceneSerializer::SplitKnownFields(const ComponentDescriptor& descriptor, const Json::Document& fields,
		const std::string& componentKey, Json::Document& unknown, std::vector<std::string>* unknownNames)
	{
		Json::Document known = Json::Document::object();
		for (const auto& [fieldName, value] : fields.items())
		{
			if (descriptor.FindField(fieldName) != nullptr)
			{
				known[fieldName] = value;
				continue;
			}
			const std::string key = UnknownKey(componentKey, fieldName);
			unknown[key] = value;
			if (unknownNames != nullptr)
			{
				unknownNames->push_back(key);
			}
		}
		return known;
	}
}
