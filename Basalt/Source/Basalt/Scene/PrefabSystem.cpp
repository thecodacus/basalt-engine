// Prefab overrides and propagation, docs/design/05-ECS-Scene.md sections 5.6.4
// and 5.6.5.
#include "Basalt/Scene/PrefabSystem.h"

#include "Basalt/Asset/Asset.h"
#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/Prefab.h"
#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Entity.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <memory>
#include <unordered_map>
#include <vector>

namespace Basalt
{
	namespace
	{
		// The entity object's `ID`, or Invalid when it has none or does not parse.
		UUID ParseEntityId(const Json::Document& entity)
		{
			const Json::Document* id = Json::FindMember(entity, "ID");
			if (id == nullptr) return UUID::Invalid();
			const Result<UUID> parsed = Json::ToUUID(*id, "/Entities/ID");
			return parsed.IsOk() ? parsed.GetValue() : UUID::Invalid();
		}

		// A nested lookup that answers nullptr rather than throwing on the first
		// missing key.
		const Json::Document* Member(const Json::Document& object, std::string_view key)
		{
			return Json::FindMember(object, key);
		}

		// An entity's `Components` object, or nullptr when it has none.
		const Json::Document* ComponentsOf(const Json::Document& entity)
		{
			const Json::Document* components = Member(entity, "Components");
			return components != nullptr && components->is_object() ? components : nullptr;
		}

		// The prefab entity a PrefabComponent points at, or nullptr.
		const Json::Document* FindPrefabEntity(const Json::Document& entities, UUID sourceEntity)
		{
			if (!entities.is_array()) return nullptr;
			for (const Json::Document& entry : entities)
			{
				if (!entry.is_object() || ParseEntityId(entry) != sourceEntity) continue;
				return &entry;
			}
			return nullptr;
		}

		Ref<Prefab> LoadPrefab(AssetManagerBase& assets, AssetHandle handle)
		{
			Ref<Asset> asset = assets.GetAsset(handle);
			auto prefab = std::dynamic_pointer_cast<Prefab>(asset);
			if (prefab == nullptr || prefab->HasFlag(AssetFlags::Error)) return nullptr;
			return prefab;
		}

		// The path the log line of section 5.6.5 step 4 names; the handle stands in
		// when the registry holds no metadata for it.
		std::string DescribePrefab(AssetManagerBase& assets, AssetHandle handle)
		{
			const AssetMetadata* metadata = assets.GetMetadata(handle);
			if (metadata != nullptr && !metadata->Path.empty()) return metadata->Path;
			return handle.ToString();
		}

		// Section 5.6.4's "instance root" is the top of the instance, which is not
		// necessarily the scene root: an instance can be dropped under an ordinary
		// entity. It is the entity with a Prefab component that has no other instance
		// entity above it.
		Entity InstanceRootOf(Entity entity);

		bool IsInstanceRoot(Entity entity)
		{
			if (entity.TryGetComponent<PrefabComponent>() == nullptr) return false;
			return InstanceRootOf(entity) == entity;
		}

		// The entity the chain tops out at: walking up past the ordinary entities a
		// prefab instance may be dropped under, the first one that is itself an
		// instance. Invalid when `entity` is not one.
		Entity InstanceRootOf(Entity entity)
		{
			if (entity.TryGetComponent<PrefabComponent>() == nullptr) return {};
			Entity top = entity;
			Entity parent = entity.GetParent();
			while (parent.IsValid() && parent.TryGetComponent<PrefabComponent>() != nullptr)
			{
				top = parent;
				parent = parent.GetParent();
			}
			return top;
		}

		// Section 5.6.5's apply runs the propagation remap backwards: a UUID written
		// into the prefab document names the prefab's own entity. One with no match
		// references an entity outside the instance and the section writes it as it
		// stands, with a Warn.
		void RemapValueToPrefab(Json::Document& value, FieldType type, const std::unordered_map<UUID, UUID>& back, std::string_view context)
		{
			auto translate = [&back, &context](const Json::Document& entry) -> Json::Document
			{
				const Result<UUID> uuid = Json::ToUUID(entry, context);
				if (!uuid.IsOk()) return entry;
				const auto found = back.find(uuid.GetValue());
				if (found == back.end())
				{
					BS_CORE_WARN_TAG("Scene", "{}: {} references '{}' outside the instance and is written as it stands", context, "value",
						uuid.GetValue().ToString());
					return entry;
				}
				return Json::Document(found->second.ToString());
			};
			switch (type)
			{
				case FieldType::EntityRef:
					value = translate(value);
					break;
				case FieldType::UUIDList:
					if (value.is_array())
						for (Json::Document& entry : value)
							entry = translate(entry);
					break;
				default:
					break;
			}
		}

		// Section 5.6.4: the root's Transform and Parent are always instance-local and
		// are never written into Overrides.
		bool AlwaysOverriddenPath(Entity entity, std::string_view path)
		{
			if (!IsInstanceRoot(entity)) return false;
			return path == "Parent" || path == "Transform" || path.starts_with("Transform.");
		}

		// One field's value as JSON. A Custom field has no FieldValue, so both the
		// instance and the prefab go through its own serializer.
		Json::Document FieldValueJson(const FieldDescriptor& field, const void* component)
		{
			if (field.Type == FieldType::Custom) return field.CustomSerialize(component);
			return ComponentRegistry::EncodeField(field, field.Get(component));
		}

		// The value the prefab asserts for a field. An omitted field means the default,
		// because section 5.5.2 omits defaults on write, so the default is a value the
		// prefab does state.
		Json::Document FieldDefaultJson(const FieldDescriptor& field)
		{
			if (field.Type == FieldType::Custom) return field.CustomSerialize(field.DefaultValue);
			if (field.DefaultValue == nullptr) return Json::Document();
			return ComponentRegistry::EncodeField(field, field.GetDefault());
		}

		void SetOverride(std::vector<std::string>& overrides, std::string_view path, bool instanceLocal)
		{
			auto found = std::find(overrides.begin(), overrides.end(), path);
			if (instanceLocal)
			{
				if (found == overrides.end()) overrides.emplace_back(path);
				return;
			}
			if (found != overrides.end()) overrides.erase(found);
		}

		void EraseOverridesStartingWith(std::vector<std::string>& overrides, const std::string& prefix)
		{
			overrides.erase(std::remove_if(overrides.begin(), overrides.end(),
								[&prefix](const std::string& entry) { return entry.starts_with(prefix); }),
				overrides.end());
		}

		void EraseOverride(std::vector<std::string>& overrides, std::string_view path)
		{
			overrides.erase(std::remove(overrides.begin(), overrides.end(), path), overrides.end());
		}

		// Section 5.6.5 step 3.4: a UUID written into an instance names the instance's
		// own entity rather than the prefab's, so every entity reference in a propagated
		// value goes through `instanceOf`. A value with no match references an entity
		// outside the instance and is copied as it stands.
		void RemapValueToInstance(Json::Document& value, FieldType type, const std::unordered_map<UUID, Entity>& instanceOf)
		{
			auto translate = [&instanceOf](const Json::Document& entry) -> Json::Document
			{
				const Result<UUID> uuid = Json::ToUUID(entry, "/propagated");
				if (!uuid.IsOk()) return entry;
				const auto found = instanceOf.find(uuid.GetValue());
				if (found == instanceOf.end()) return entry;
				return Json::Document(found->second.GetUUID().ToString());
			};
			switch (type)
			{
				case FieldType::EntityRef:
					value = translate(value);
					break;
				case FieldType::UUIDList:
					if (value.is_array())
						for (Json::Document& entry : value)
							entry = translate(entry);
					break;
				default:
					break;
			}
		}

		// `root` and its whole subtree in pre-order. Entity hands out children in the
		// order the section wants, so this needs none of SceneSerializer's friendship.
		void CollectSubtree(Entity root, std::vector<Entity>& out)
		{
			if (!root.IsValid()) return;
			out.push_back(root);
			for (Entity child : root.GetChildren())
				CollectSubtree(child, out);
		}

		// True when a script property holds an entity reference and therefore needs the
		// instance remap like every other reference does.
		bool IsEntityProperty(const Ref<ScriptAsset>& script, std::string_view name)
		{
			if (script == nullptr) return false;
			for (const ScriptPropertyDesc& property : script->GetProperties())
			{
				if (property.Name == name) return property.Type == ScriptPropertyType::Entity;
			}
			return false;
		}

		// Section 5.6.5 step 3.4's Script.Properties rule: every property the prefab
		// states lands on the instance unless the instance claimed the path, and a
		// property the prefab dropped leaves the instance the same way.
		void PropagateScriptProperties(Entity instance, const Json::Document* prefabComponents, AssetManagerBase& assets,
			const std::unordered_map<UUID, Entity>& instanceOf)
		{
			ScriptComponent* script = instance.TryGetComponent<ScriptComponent>();
			if (script == nullptr) return;
			const Json::Document* prefabScript = prefabComponents == nullptr ? nullptr : Member(*prefabComponents, "Script");
			const Json::Document* prefabProperties = prefabScript == nullptr ? nullptr : Member(*prefabScript, "Properties");
			const bool prefabHasProperties = prefabProperties != nullptr && prefabProperties->is_object();
			Ref<ScriptAsset> asset;
			if (script->Script.IsValid())
			{
				Ref<Asset> resolved = assets.GetAsset(script->Script);
				asset = std::dynamic_pointer_cast<ScriptAsset>(resolved);
			}
			if (prefabHasProperties)
			{
				for (const auto& [name, stated] : prefabProperties->items())
				{
					if (PrefabSystem::IsOverridden(instance, "Script.Properties." + name)) continue;
					Json::Document copy = stated;
					if (IsEntityProperty(asset, name)) RemapValueToInstance(copy, FieldType::EntityRef, instanceOf);
					script->Properties[name] = std::move(copy);
				}
			}
			for (auto it = script->Properties.begin(); it != script->Properties.end();)
			{
				const bool statedByPrefab = prefabHasProperties && prefabProperties->contains(it->first);
				if (statedByPrefab || PrefabSystem::IsOverridden(instance, "Script.Properties." + it->first))
				{
					++it;
					continue;
				}
				it = script->Properties.erase(it);
			}
		}

		// Section 5.6.5's apply, for one component: the instance's whole component as
		// the prefab would state it, with its entity references mapped back.
		Json::Document SerializeComponentBack(const ComponentDescriptor& descriptor, const void* storage,
			const std::unordered_map<UUID, UUID>& back, std::string_view context)
		{
			Json::Document value = ComponentRegistry::Serialize(descriptor, storage, true);
			for (const FieldDescriptor& field : descriptor.Fields)
			{
				if (field.Type != FieldType::EntityRef && field.Type != FieldType::UUIDList) continue;
				const Json::Document* held = Member(value, field.Name);
				if (held == nullptr) continue;
				Json::Document copy = *held;
				RemapValueToPrefab(copy, field.Type, back, context);
				value[field.Name] = std::move(copy);
			}
			return value;
		}

		// Section 5.6.5's apply step 2, for one entity: every path it claims is written
		// into the prefab entity it came from. Overrides are sorted, so a bare component
		// name lands before the "<Component>.*" paths that refine it.
		void WriteOverridesInto(
			Json::Document& prefabEntity, Entity instance, const std::unordered_map<UUID, UUID>& back, AssetManagerBase& assets)
		{
			const PrefabComponent* marker = instance.TryGetComponent<PrefabComponent>();
			if (marker == nullptr) return;
			for (const std::string& path : marker->Overrides)
			{
				if (path == "Name")
				{
					prefabEntity["Name"] = instance.GetName();
					continue;
				}
				if (path == "Active")
				{
					prefabEntity["Active"] = instance.IsActiveSelf();
					continue;
				}
				const std::size_t dot = path.find('.');
				const std::string head = path.substr(0, dot);
				const bool hasField = dot != std::string::npos;
				const std::string tail = hasField ? path.substr(dot + 1) : std::string();

				if (head == "Script" && tail.starts_with("Properties."))
				{
					const std::string property = tail.substr(std::strlen("Properties."));
					const ScriptComponent* script = instance.TryGetComponent<ScriptComponent>();
					if (script == nullptr) continue;
					Json::Document& prefabScript = prefabEntity["Components"]["Script"];
					const auto found = script->Properties.find(property);
					if (found == script->Properties.end())
					{
						if (prefabScript.contains("Properties")) prefabScript["Properties"].erase(property);
						continue;
					}
					Json::Document value = found->second;
					Ref<Asset> resolved = assets.GetAsset(script->Script);
					Ref<ScriptAsset> asset = std::dynamic_pointer_cast<ScriptAsset>(resolved);
					if (IsEntityProperty(asset, property)) RemapValueToPrefab(value, FieldType::EntityRef, back, path);
					prefabScript["Properties"][property] = std::move(value);
					continue;
				}

				const ComponentDescriptor* descriptor = ComponentRegistry::FindByName(head);
				if (descriptor == nullptr) continue;
				void* storage = descriptor->TryGet(instance);
				if (!hasField)
				{
					// The presence claim: the instance's component whole, or none.
					if (storage == nullptr)
					{
						if (prefabEntity.contains("Components") && prefabEntity["Components"].contains(head))
							prefabEntity["Components"].erase(head);
					}
					else
					{
						prefabEntity["Components"][head] = SerializeComponentBack(*descriptor, storage, back, path);
					}
					continue;
				}
				const FieldDescriptor* field = descriptor->FindField(tail);
				if (field == nullptr || storage == nullptr) continue;
				Json::Document value = FieldValueJson(*field, storage);
				RemapValueToPrefab(value, field->Type, back, path);
				prefabEntity["Components"][head][tail] = std::move(value);
			}
		}

		// The patch section 5.6.5 step 3.4 allows for one component: every Serialize
		// field the instance has not claimed. `exemptTransform` is the instance root's
		// Transform, which section 5.6.4 keeps instance-local without storing a path.
		Json::Document BuildPatch(const ComponentDescriptor& descriptor, const Json::Document& prefabFields, Entity instance,
			bool exemptTransform, const std::unordered_map<UUID, Entity>& instanceOf)
		{
			Json::Document patch = Json::Document::object();
			if (exemptTransform) return patch;
			for (const FieldDescriptor& field : descriptor.Fields)
			{
				if ((field.Flags & FieldFlags::Serialize) == FieldFlags::None) continue;
				if (PrefabSystem::IsOverridden(instance, descriptor.Name + "." + field.Name)) continue;
				const Json::Document* prefabValue = Member(prefabFields, field.Name);
				Json::Document value = prefabValue != nullptr ? *prefabValue : FieldDefaultJson(field);
				RemapValueToInstance(value, field.Type, instanceOf);
				patch[field.Name] = std::move(value);
			}
			return patch;
		}
	} // namespace

	// Section 5.6.5 step 3.5: the instance children take the prefab's child order and
	// are written back into the slots they already hold, so the children the user
	// added keep their positions.
	void PrefabSystem::ReorderChildren(Scene& scene, const Json::Document& entities, Entity root)
	{
		const std::vector<Entity> children = root.GetChildren();
		std::vector<uint32_t> slots;
		std::vector<Entity> occupants;
		for (uint32_t index = 0; index < children.size(); ++index)
		{
			const PrefabComponent* marker = children[index].TryGetComponent<PrefabComponent>();
			if (marker != nullptr)
			{
				slots.push_back(index);
				occupants.push_back(children[index]);
			}
		}
		if (occupants.size() < 2) return;
		auto rankOf = [&entities](Entity child) -> uint32_t
		{
			const PrefabComponent* marker = child.TryGetComponent<PrefabComponent>();
			const UUID local = marker == nullptr ? UUID::Invalid() : marker->SourceEntity;
			uint32_t rank = 0;
			for (const Json::Document& entry : entities)
			{
				if (entry.is_object() && ParseEntityId(entry) == local) return rank;
				++rank;
			}
			return rank;
		};
		std::stable_sort(occupants.begin(), occupants.end(), [&rankOf](Entity left, Entity right) { return rankOf(left) < rankOf(right); });
		for (size_t i = 0; i < slots.size(); ++i)
		{
			const Result<void> moved = scene.SetSiblingIndex(occupants[i], slots[i]);
			if (!moved.IsOk()) BS_CORE_WARN_TAG("Scene", "Prefab propagation could not reorder a child of '{}'", root.GetName());
		}
	}

	// Section 5.6.5 steps 3.2 to 3.5 for one instance root.
	void PrefabSystem::PropagateInstance(
		Scene& scene, AssetManagerBase& assets, AssetHandle prefabHandle, Entity root, const Prefab& prefab)
	{
		const Json::Document* entitiesValue = Member(prefab.GetDocument(), "Entities");
		if (entitiesValue == nullptr || !entitiesValue->is_array()) return;
		const Json::Document& entities = *entitiesValue;
		const UUID rootLocal = prefab.GetRootEntity();
		std::unordered_map<UUID, const Json::Document*> prefabEntities;
		for (const Json::Document& entry : entities)
		{
			if (!entry.is_object()) continue;
			const UUID local = ParseEntityId(entry);
			if (local.IsValid()) prefabEntities.emplace(local, &entry);
		}

		// Step 3.1: prefab-local id -> the entity of this instance.
		std::vector<Entity> subtree;
		CollectSubtree(root, subtree);
		std::unordered_map<UUID, Entity> instanceOf;
		for (Entity entity : subtree)
		{
			const PrefabComponent* marker = entity.TryGetComponent<PrefabComponent>();
			if (marker == nullptr || marker->Prefab != prefabHandle) continue;
			instanceOf.emplace(marker->SourceEntity, entity);
		}

		// Step 3.2: entities the prefab no longer holds. Pre-order, so a parent is
		// destroyed before the children its own flush would take, and each entity is
		// checked again because destroying the parent already took it.
		for (Entity entity : subtree)
		{
			if (!entity.IsValid()) continue;
			const PrefabComponent* marker = entity.TryGetComponent<PrefabComponent>();
			if (marker == nullptr || marker->Prefab != prefabHandle || prefabEntities.contains(marker->SourceEntity)) continue;
			scene.DestroyEntity(entity);
		}
		for (auto it = instanceOf.begin(); it != instanceOf.end();)
			it = prefabEntities.contains(it->first) ? std::next(it) : instanceOf.erase(it);

		// Step 3.3: entities the prefab gained. The array is in pre-order, so a parent
		// is always considered before its children, and an entity whose parent the user
		// deleted is skipped together with everything under it.
		const bool wasRunning = scene.IsRunning();
		// The same suppression section 5.6.3 step 3 uses: deserialization adds the
		// components one at a time, and a hook would build runtime state for an
		// entity that is not finished. The state is built below, once it is.
		const bool restoreSuppression = scene.m_SuppressRuntimeHooks;
		scene.m_SuppressRuntimeHooks = true;
		scene.BeginDeferredScriptCreate();
		for (const Json::Document& entry : entities)
		{
			if (!entry.is_object()) continue;
			const UUID local = ParseEntityId(entry);
			if (!local.IsValid() || instanceOf.contains(local)) continue;
			const Json::Document* parentValue = Member(entry, "Parent");
			if (parentValue == nullptr) continue;
			const Result<UUID> parentLocal = Json::ToUUID(*parentValue, "/Entities/Parent");
			if (!parentLocal.IsOk()) continue;
			const auto parentFound = instanceOf.find(parentLocal.GetValue());
			if (parentFound == instanceOf.end()) continue;
			Json::Document single = Json::Document::array();
			single.push_back(entry);
			std::unordered_map<UUID, UUID> remap;
			remap.emplace(local, UUID());
			remap.emplace(parentLocal.GetValue(), parentFound->second.GetUUID());
			SceneSerializer::RemapEntityUuids(single, remap);
			SceneSerializer::RemapScriptEntityProperties(single, remap, &assets);
			const Result<std::vector<Entity>> created = SceneSerializer::DeserializeEntities(single, scene);
			if (!created.IsOk())
			{
				BS_CORE_ERROR_TAG("Scene", "Prefab propagation could not create an entity of '{}': {}",
					DescribePrefab(assets, prefabHandle), created.GetError().Message);
				continue;
			}
			for (Entity entity : created.GetValue())
			{
				if (!entity.IsValid()) continue;
				PrefabComponent& marker = entity.AddComponent<PrefabComponent>();
				marker.Prefab = prefabHandle;
				marker.SourceEntity = local;
				instanceOf.emplace(local, entity);
				// Section 5.6.3 step 5: the component hooks were suppressed while the
				// entity was built, so its runtime state is built here, once the
				// subtree is complete.
				if (wasRunning) scene.CreateRuntimeStateFor(entity);
			}
		}
		scene.EndDeferredScriptCreate();
		scene.m_SuppressRuntimeHooks = restoreSuppression;

		// Step 3.4: names, activity, components and script properties.
		for (const Json::Document& entry : entities)
		{
			if (!entry.is_object()) continue;
			const UUID local = ParseEntityId(entry);
			const auto found = instanceOf.find(local);
			if (found == instanceOf.end()) continue;
			Entity instance = found->second;
			if (!instance.IsValid()) continue;
			const bool isRoot = local == rootLocal;
			if (!isRoot && !PrefabSystem::IsOverridden(instance, "Name")) instance.SetName(entry.value("Name", std::string()));
			// Only on a change: SetActive adds or removes the Inactive tag, which
			// would invalidate every component reference the rest of this loop holds.
			const bool prefabActive = entry.value("Active", true);
			if (instance.IsActiveSelf() != prefabActive && !PrefabSystem::IsOverridden(instance, "Active"))
				instance.SetActive(prefabActive);
			const Json::Document* prefabComponents = ComponentsOf(entry);
			for (const ComponentDescriptor& descriptor : ComponentRegistry::GetAll())
			{
				if (SceneSerializer::IsEntityLevelComponent(descriptor.Name) || descriptor.Name == "Prefab") continue;
				const bool statedByPrefab = prefabComponents != nullptr && prefabComponents->contains(descriptor.Name);
				const bool instanceHas = descriptor.Has(instance);
				if (!statedByPrefab && !instanceHas) continue;
				// A bare component name claims the presence, and with it every field.
				if (PrefabSystem::IsOverridden(instance, descriptor.Name)) continue;
				if (!instanceHas)
				{
					if (descriptor.Add == nullptr || descriptor.Add(instance) == nullptr) continue;
					scene.HandleComponentAdded(descriptor, instance);
					continue;
				}
				if (!statedByPrefab)
				{
					// The last rule of step 3.4: a component the instance holds and the
					// prefab does not.
					if (descriptor.Remove == nullptr) continue;
					descriptor.Remove(instance);
					scene.HandleComponentRemoved(descriptor, instance);
					continue;
				}
				void* member = descriptor.TryGet(instance);
				if (member == nullptr) continue;
				const Json::Document* prefabFields = Member(*prefabComponents, descriptor.Name);
				if (prefabFields == nullptr) continue;
				const Json::Document patch =
					BuildPatch(descriptor, *prefabFields, instance, isRoot && descriptor.Name == "Transform", instanceOf);
				if (patch.empty()) continue;
				[[maybe_unused]] const Result<PatchResult> applied =
					ComponentRegistry::ApplyPatch(descriptor, member, patch, PatchSource::Internal);
			}
			PropagateScriptProperties(instance, prefabComponents, assets, instanceOf);
		}

		// Step 3.5.
		ReorderChildren(scene, entities, root);
	}

	bool PrefabSystem::IsOverridden(Entity entity, std::string_view path)
	{
		if (AlwaysOverriddenPath(entity, path)) return true;
		const PrefabComponent* prefab = entity.TryGetComponent<PrefabComponent>();
		if (prefab == nullptr) return false;
		return std::find(prefab->Overrides.begin(), prefab->Overrides.end(), path) != prefab->Overrides.end();
	}

	void PrefabSystem::RecordChanges(AssetManagerBase& assets, Entity entity, std::span<const std::string> touched)
	{
		PrefabComponent* prefabComponent = entity.TryGetComponent<PrefabComponent>();
		if (prefabComponent == nullptr || touched.empty()) return;
		const Ref<Prefab> prefab = LoadPrefab(assets, prefabComponent->Prefab);
		if (prefab == nullptr) return;
		const Json::Document* entitiesValue = Member(prefab->GetDocument(), "Entities");
		if (entitiesValue == nullptr) return;
		const Json::Document* source = FindPrefabEntity(*entitiesValue, prefabComponent->SourceEntity);
		if (source == nullptr) return;

		std::vector<std::string> overrides = prefabComponent->Overrides;
		for (const std::string& path : touched)
		{
			// The root's Transform and Parent are instance-local by definition and the
			// section stores no path for them.
			if (AlwaysOverriddenPath(entity, path)) continue;
			const std::size_t dot = path.find('.');
			const std::string head = path.substr(0, dot);
			const bool hasField = dot != std::string::npos;
			const std::string tail = hasField ? path.substr(dot + 1) : std::string();

			if (path == "Name" || path == "Active")
			{
				const bool differs = path == "Name" ? entity.GetName() != source->value("Name", std::string())
													: entity.IsActiveSelf() != source->value("Active", true);
				SetOverride(overrides, path, differs);
				continue;
			}
			if (path.starts_with("Script.Properties."))
			{
				const std::string property = path.substr(std::strlen("Script.Properties."));
				const ScriptComponent* script = entity.TryGetComponent<ScriptComponent>();
				const Json::Document* prefabComponents = ComponentsOf(*source);
				const Json::Document* prefabScript = prefabComponents == nullptr ? nullptr : Member(*prefabComponents, "Script");
				const Json::Document* prefabProperties = prefabScript == nullptr ? nullptr : Member(*prefabScript, "Properties");
				bool differs = true;
				if (script != nullptr && prefabProperties != nullptr && prefabProperties->is_object())
				{
					const auto found = script->Properties.find(property);
					const Json::Document* prefabValue = Member(*prefabProperties, property);
					differs = found == script->Properties.end() || prefabValue == nullptr || found->second != *prefabValue;
				}
				SetOverride(overrides, path, differs);
				continue;
			}
			const ComponentDescriptor* descriptor = ComponentRegistry::FindByName(head);
			if (descriptor == nullptr) continue;
			const Json::Document* prefabComponents = ComponentsOf(*source);
			if (!hasField)
			{
				// A bare component name claims the presence: either the instance has it
				// or the prefab does, and matching again drops the field paths with it.
				const bool instanceHas = descriptor->Has(entity);
				const bool prefabHas = prefabComponents != nullptr && prefabComponents->contains(head);
				SetOverride(overrides, path, instanceHas != prefabHas);
				EraseOverridesStartingWith(overrides, head + ".");
				continue;
			}
			const FieldDescriptor* field = descriptor->FindField(tail);
			void* component = descriptor->TryGet(entity);
			if (field == nullptr || component == nullptr || prefabComponents == nullptr)
			{
				EraseOverride(overrides, path);
				continue;
			}
			const Json::Document* prefabFields = Member(*prefabComponents, head);
			const Json::Document* prefabValue = prefabFields == nullptr ? nullptr : Member(*prefabFields, tail);
			const Json::Document expected = prefabValue != nullptr ? *prefabValue : FieldDefaultJson(*field);
			SetOverride(overrides, path, FieldValueJson(*field, component) != expected);
		}

		std::sort(overrides.begin(), overrides.end());
		overrides.erase(std::unique(overrides.begin(), overrides.end()), overrides.end());
		prefabComponent->Overrides = std::move(overrides);
	}

	int PrefabSystem::Propagate(Scene& scene, AssetManagerBase& assets, AssetHandle prefabHandle, Entity only)
	{
		const Ref<Prefab> prefab = LoadPrefab(assets, prefabHandle);
		if (prefab == nullptr) return 0;
		const Json::Document* entitiesValue = Member(prefab->GetDocument(), "Entities");
		if (entitiesValue == nullptr || !entitiesValue->is_array()) return 0;
		const Json::Document& entities = *entitiesValue;
		const UUID rootLocal = prefab->GetRootEntity();

		// Step 1: index the prefab by its local ids, in the pre-order the array holds.
		std::unordered_map<UUID, const Json::Document*> prefabEntities;
		for (const Json::Document& entry : entities)
		{
			if (!entry.is_object()) continue;
			const UUID local = ParseEntityId(entry);
			if (local.IsValid()) prefabEntities.emplace(local, &entry);
		}

		// Step 2: the instance roots, in creation order. `only` narrows the run to one
		// instance, which is what section 5.6.5's revert asks for.
		std::vector<Entity> roots;
		if (only.IsValid())
		{
			const PrefabComponent* marker = only.TryGetComponent<PrefabComponent>();
			if (marker != nullptr && marker->Prefab == prefabHandle && marker->SourceEntity == rootLocal) roots.push_back(only);
		}
		else
		{
			for (Entity entity : scene.GetEntitiesInCreationOrder())
			{
				const PrefabComponent* marker = entity.TryGetComponent<PrefabComponent>();
				if (marker != nullptr && marker->Prefab == prefabHandle && marker->SourceEntity == rootLocal) roots.push_back(entity);
			}
		}
		if (roots.empty()) return 0;

		int instances = 0;
		for (Entity root : roots)
		{
			if (!root.IsValid()) continue;
			PropagateInstance(scene, assets, prefabHandle, root, *prefab);
			++instances;
		}
		BS_CORE_INFO_TAG(
			"Scene", "Propagated prefab '{}' to {} instances in '{}'", DescribePrefab(assets, prefabHandle), instances, scene.GetName());
		return instances;
	}
	void PrefabSystem::CollectPrefabSubtree(Entity root, std::vector<Entity>& out)
	{
		CollectSubtree(root, out);
	}

	// Section 5.6.2 step 1. The file write of step 2 is the caller's, and so is the
	// instance marking of step 3.
	Result<Json::Document> PrefabSystem::CreatePrefabDocument(Scene& scene, Entity root)
	{
		if (!root.IsValid()) return MakeError(ErrorCode::ValidationFailed, "Cannot create a prefab from an invalid entity");

		// Section 5.6.6: nesting is not supported in 1.0, so an instance inside the
		// subtree is unpacked into the new prefab. Section 5.6.1's rule follows from
		// this -- a document written here never holds a Prefab component. One Warn per
		// nested instance, naming its root, because the instance is what was unpacked
		// and not each of its entities.
		std::vector<Entity> subtree;
		CollectSubtree(root, subtree);
		for (Entity entity : subtree)
		{
			if (!IsInstanceRoot(entity)) continue;
			BS_CORE_WARN_TAG("Scene", "Nested prefab instance '{}' was unpacked into the new prefab", entity.GetName());
			std::vector<Entity> nested;
			CollectSubtree(entity, nested);
			for (Entity member : nested)
			{
				if (member.TryGetComponent<PrefabComponent>() != nullptr) member.RemoveComponent<PrefabComponent>();
			}
		}

		Json::Document document = Json::Document::object();
		document["Format"] = "Prefab";
		document["Version"] = SceneSerializer::CurrentVersion;
		document["Root"] = root.GetUUID().ToString();
		document["Entities"] = SceneSerializer::SerializeEntities(scene, root);
		return document;
	}

	Result<Json::Document> PrefabSystem::CreateEmptyPrefabDocument(const std::string_view rootName)
	{
		// A scene of one entity, because 5.6.2's document is written from a subtree and
		// the empty prefab is the smallest subtree there is.
		Scene scratch;
		const Entity root = scratch.CreateEntity(rootName);
		return CreatePrefabDocument(scratch, root);
	}

	void PrefabSystem::CreatePrefabInstance(Scene& scene, Entity root, AssetHandle prefab)
	{
		std::vector<Entity> subtree;
		CollectSubtree(root, subtree);
		for (Entity entity : subtree)
		{
			// Added here rather than held: adding a component anywhere invalidates
			// every component reference the caller holds.
			PrefabComponent& marker = entity.GetOrAddComponent<PrefabComponent>();
			marker.Prefab = prefab;
			marker.SourceEntity = entity.GetUUID();
			marker.Overrides.clear();
		}
	}

	Result<Json::Document> PrefabSystem::ApplyOverrides(Scene& scene, AssetManagerBase& assets, AssetHandle prefabHandle, Entity entity)
	{
		const Ref<Prefab> prefab = LoadPrefab(assets, prefabHandle);
		if (prefab == nullptr)
			return MakeError(
				ErrorCode::ValidationFailed, "Cannot apply overrides: prefab {} is missing or failed to load", prefabHandle.ToString());
		if (entity.TryGetComponent<PrefabComponent>() == nullptr)
			return MakeError(ErrorCode::ValidationFailed, "Cannot apply overrides: '{}' is not a prefab instance", entity.GetName());

		const Entity root = InstanceRootOf(entity);
		Json::Document document = prefab->GetDocument();
		Json::Document* entitiesValue = document.contains("Entities") ? &document["Entities"] : nullptr;
		if (entitiesValue == nullptr || !entitiesValue->is_array())
			return MakeError(
				ErrorCode::ValidationFailed, "Cannot apply overrides: prefab {} has no Entities array", prefabHandle.ToString());

		// Step 1's map and its inverse, so a value written into the prefab names the
		// prefab's own entity rather than the instance's.
		std::vector<Entity> subtree;
		CollectSubtree(root, subtree);
		std::unordered_map<UUID, UUID> back;
		for (Entity instance : subtree)
		{
			const PrefabComponent* marker = instance.TryGetComponent<PrefabComponent>();
			if (marker != nullptr) back.emplace(instance.GetUUID(), marker->SourceEntity);
		}

		std::vector<Entity> adopted;
		for (Entity instance : subtree)
		{
			const PrefabComponent* marker = instance.TryGetComponent<PrefabComponent>();
			// Step 3: an entity the user added inside the instance is not part of the
			// prefab yet. It joins at the end, so the loop above sees no PrefabComponent
			// on it and it never claims a path of its own.
			if (marker == nullptr)
			{
				adopted.push_back(instance);
				continue;
			}
			const UUID source = marker->SourceEntity;
			Json::Document* target = nullptr;
			for (Json::Document& entry : *entitiesValue)
			{
				if (entry.is_object() && ParseEntityId(entry) == source) target = &entry;
			}
			if (target == nullptr) continue;
			WriteOverridesInto(*target, instance, back, assets);
		}

		for (Entity instance : adopted)
		{
			const PrefabComponent* parentMarker = instance.GetParent().TryGetComponent<PrefabComponent>();
			const UUID newLocal = UUID();
			Json::Document entry = SceneSerializer::SerializeEntity(scene, instance);
			entry["ID"] = newLocal.ToString();
			if (parentMarker != nullptr) entry["Parent"] = parentMarker->SourceEntity.ToString();
			entitiesValue->push_back(std::move(entry));
			// The instance now carries the Prefab component the section gives it, so a
			// later apply or revert treats it as part of the instance.
			PrefabComponent& marker = instance.GetOrAddComponent<PrefabComponent>();
			marker.Prefab = prefabHandle;
			marker.SourceEntity = newLocal;
			marker.Overrides.clear();
		}

		// Step 4's claim clearing: the prefab now states what the instance held.
		for (Entity instance : subtree)
		{
			PrefabComponent* marker = instance.TryGetComponent<PrefabComponent>();
			if (marker != nullptr) marker->Overrides.clear();
		}
		return document;
	}

	int PrefabSystem::RevertOverrides(
		Scene& scene, AssetManagerBase& assets, AssetHandle prefabHandle, Entity entity, std::span<const std::string> paths)
	{
		if (entity.TryGetComponent<PrefabComponent>() == nullptr) return 0;
		const Entity root = InstanceRootOf(entity);
		if (!root.IsValid()) return 0;

		std::vector<Entity> subtree;
		CollectSubtree(root, subtree);
		std::vector<Entity> foreign;
		for (Entity instance : subtree)
		{
			PrefabComponent* marker = instance.TryGetComponent<PrefabComponent>();
			if (marker == nullptr)
			{
				foreign.push_back(instance);
				continue;
			}
			if (paths.empty())
			{
				marker->Overrides.clear();
				continue;
			}
			// One field's claim comes off and the rest of the instance's stay: the list
			// stays sorted and unique because nothing is added to it.
			std::erase_if(marker->Overrides,
				[&paths](const std::string& path) { return std::find(paths.begin(), paths.end(), path) != paths.end(); });
		}
		// The section destroys them after clearing, so a claim never decides their fate.
		for (const Entity& instance : foreign)
		{
			if (instance.IsValid()) scene.DestroyEntity(instance);
		}
		return Propagate(scene, assets, prefabHandle, root);
	}

	void PrefabSystem::Unpack(Entity root)
	{
		std::vector<Entity> subtree;
		CollectSubtree(root, subtree);
		for (Entity entity : subtree)
		{
			if (entity.TryGetComponent<PrefabComponent>() == nullptr) continue;
			entity.RemoveComponent<PrefabComponent>();
		}
	}
} // namespace Basalt
