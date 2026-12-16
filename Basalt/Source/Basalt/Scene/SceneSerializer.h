// SceneSerializer, docs/design/05-ECS-Scene.md section 5.5.
//
// Turns a Scene into the `.scene` document and back. It reaches into Scene's
// registry through friendship, the way Entity does, so no file outside Scene/
// ever names entt:: (AGENTS.md).
//
// NOTE (M3.6): three rules of section 5.5.3 are still open and marked at their
// site: the `_path` readability hint next to asset handles, the `_unknown` bag
// that preserves unknown components and fields, and the JsonMigrations step
// together with the one-field-at-a-time retry of a rejected patch. M3.5 needs
// the serializer as the mechanism Scene::DuplicateEntity remaps through, not
// as the finished file format.

#pragma once

#include "Basalt/Core/Result.h"
#include "Basalt/Scene/Entity.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Basalt
{
	class Scene;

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
	};
}
