// SceneSerializer, docs/design/05-ECS-Scene.md section 5.5.
//
// Turns a Scene into the `.scene` document and back. It reaches into Scene's
// registry through friendship, the way Entity does, so no file outside Scene/
// ever names entt:: (AGENTS.md).
//
// NOTE (M4): the `_path` readability hint that section 5.5.3 writes next to
// every asset handle needs the asset manager to turn a handle back into a
// path, so it arrives with the asset system; until then a handle is written
// alone.

#pragma once

#include "Basalt/Core/Result.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Entity.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Basalt
{
	class Scene;
	// Only named by pointer here; defined in Asset/AssetManagerBase.h.
	class AssetManagerBase;

	class SceneSerializer
	{
	public:
		// The scene format version this build writes (section 5.5.1).
		static constexpr int32_t CurrentVersion = 1;

		// True for the components that are not entries of the `Components` object:
		// ID, Name and Relationship are the entity object's header keys,
		// WorldTransform is a runtime cache and Inactive is the entity's `Active`
		// key (section 5.2.7). Scene::Copy excludes the same set (section 5.4.1
		// step 4), which is why the rule lives here.
		static bool IsEntityLevelComponent(std::string_view name);

		// `root` and its whole subtree in pre-order: the root first, then each
		// child subtree in child order (section 5.4.2 step 1).
		static void CollectSubtree(Entity root, std::vector<Entity>& out);

		// The whole scene as a `.scene` document (section 5.5.1): entities in
		// pre-order, components in registration order, fields in reflection
		// order, default-valued fields omitted.
		[[nodiscard]] static Json::Document Serialize(const Scene& scene);

		// The `Entities` array of `root` and its subtree, in pre-order -- the
		// same entity objects a scene file holds (section 5.4.2 step 3).
		[[nodiscard]] static Json::Document SerializeEntities(const Scene& scene, Entity root);

		// One entity object, the entry a scene file holds for it (section 5.5.1).
		// `scene.dump` with IncludeChildren false asks for exactly this (11-AgentControl.md
		// section 11.4.4).
		[[nodiscard]] static Json::Document SerializeEntity(const Scene& scene, Entity entity);

		// Rebuilds a scene from a `.scene` document (section 5.5.3). Entities
		// the scene already holds are kept; this only adds.
		[[nodiscard]] static Result<void> Deserialize(const Json::Document& document, Scene& scene);

		// Deserializes an `Entities` array into `scene` and returns the
		// entities it created, in file order. Scene::DuplicateEntity
		// (section 5.4.2) and prefab instantiation (section 5.6.3) build on
		// it, which is why it is public.
		[[nodiscard]] static Result<std::vector<Entity>> DeserializeEntities(const Json::Document& entities, Scene& scene);

		// Rewrites the entity IDs held by an `Entities` array: each entity's
		// `ID` and `Parent`, plus every EntityRef and UUIDList field of every
		// component. Ids `remap` does not cover are left alone, so references
		// to entities outside the subtree survive (section 5.4.2 step 4).
		static void RemapEntityUuids(Json::Document& entities, const std::unordered_map<UUID, UUID>& remap);

		// The second half of section 5.4.2 step 4 and section 5.6.3 step 3: the
		// `Script.Properties` values whose schema type is `Entity` are rewritten
		// through `remap` too. The schema comes from each entity's Script asset, so
		// `assets` resolves the handle; an entity whose script cannot be loaded, or
		// a null `assets`, leaves its properties alone (there is no schema to read).
		static void RemapScriptEntityProperties(
			Json::Document& entities, const std::unordered_map<UUID, UUID>& remap, AssetManagerBase* assets);

	private:
		// Section 5.1.2's `Settings` object: the three per-scene values with the
		// ranges the section gives. A scene whose Settings does not parse is refused
		// whole, because a scene whose gravity silently became the default would run
		// differently from the one its author wrote.
		[[nodiscard]] static Result<void> LoadSettings(const Json::Document& settings, Scene& scene);

		// Steps 2 to 6 of section 5.5.3. `unknownData` receives what this build
		// does not recognise, per entity UUID, and `unknownNames` collects those
		// items for the one Warn a file gets; both may be null when the caller
		// wants neither, which is the duplicate path.
		[[nodiscard]] static Result<std::vector<Entity>> DeserializeEntitiesImpl(const Json::Document& entities, Scene& scene,
			std::unordered_map<UUID, Json::Document>* unknownData, std::vector<std::string>* unknownNames);

		// One file: the format and version check with the migrations, the name and
		// then the entities (section 5.5.3).
		[[nodiscard]] static Result<void> LoadDocument(const Json::Document& document, Scene& scene,
			std::unordered_map<UUID, Json::Document>* unknownData, std::vector<std::string>* unknownNames);

		// Moves the items of `fields` this component has no reflection for into
		// the entity's `_unknown` bag (section 5.5.3 rule 4.1) and returns the
		// rest, so that one unreadable field cannot cost the component the rest
		// of its data.
		[[nodiscard]] static Json::Document SplitKnownFields(const ComponentDescriptor& descriptor, const Json::Document& fields,
			const std::string& componentKey, Json::Document& unknown, std::vector<std::string>* unknownNames);
	};
}
