// Scene, docs/design/05-ECS-Scene.md section 5.1.2.
//
// The scene owns the EnTT registry (all component data), the UUID map, the
// root list and the creation counter. It is not copyable; scenes are owned
// by Ref<Scene> (the editor holds the edit scene and the play copy).
//
// NOTE (M3.8): the destructor must call OnRuntimeStop() first when the
// scene is Running or Paused (section 5.1.2); the runtime update skeleton
// adds that then, together with the state machine and the runtime context.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Scene/Entity.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Basalt
{
	class Scene
	{
	public:
		// The name defaults to "Untitled" (section 5.1.2).
		explicit Scene(std::string name = "Untitled");

		Scene(const Scene&) = delete;
		Scene& operator=(const Scene&) = delete;

		// --- Creation (section 5.7.1) ---

		// Creates an entity with a new random UUID, adds the always-present
		// components (section 5.2.1) and wires it under `parent`, or to the
		// roots when `parent` is invalid. Creation is immediate: the entity
		// exists and can be queried as soon as the call returns.
		Entity CreateEntity(std::string_view name = "Entity", Entity parent = {});

		// As CreateEntity, with a caller-chosen UUID; asserts the UUID is
		// non-zero and unused (section 5.1.2).
		Entity CreateEntityWithUUID(UUID uuid, std::string_view name = "Entity", Entity parent = {});

		// --- Copy and duplicate (section 5.4) ---

		// A deep copy for play mode (section 5.4.1): the same entities with the
		// same UUIDs, names, hierarchy and component values, so that
		// SceneSerializer::Serialize of the copy equals the source's byte for
		// byte. The source is left untouched.
		// NOTE (M3.8): section 5.4.1 asserts the source is in Edit; the scene
		// state machine arrives with the runtime update skeleton.
		// NOTE (M3.6): section 5.1.2's SceneSettings is copied as well once it
		// exists.
		[[nodiscard]] static Ref<Scene> Copy(const Ref<Scene>& source);

		// A deep copy of `entity`'s subtree with its internal entity references
		// remapped to the new UUIDs, inserted as the sibling directly after the
		// original and named by the section 5.4.2 step 6 rule. `forcedIds` are
		// the pre-order UUIDs to give the created entities, so that redoing a
		// command recreates the same IDs; an invalid entity when the copy failed.
		Entity DuplicateEntity(Entity entity, std::span<const UUID> forcedIds = {});

		// --- Queries (section 5.1.2) ---

		// Invalid if not found.
		Entity FindEntityByUUID(UUID uuid) const;

		// The first match in pre-order from the roots; invalid if none.
		Entity FindEntityByName(std::string_view name);

		// Every match, in pre-order (section 5.1.2).
		std::vector<Entity> FindEntitiesByName(std::string_view name);
		std::vector<Entity> FindEntitiesByTag(std::string_view tag);

		const std::vector<UUID>& GetRootEntities() const; // in root order

		// Every entity ordered by IDComponent::CreationIndex (section 5.8.2):
		// the deterministic order the engine iterates in. Unlike a raw EnTT view
		// this one is stable across component additions.
		std::vector<Entity> GetEntitiesInCreationOrder();

		uint32_t GetEntityCount() const;

		const std::string& GetName() const;
		void SetName(std::string_view name);

		// --- Hierarchy and transforms (section 5.3) ---

		// Reparents `child` under `newParent`; an invalid `newParent` makes the
		// child a root. With `keepWorldTransform` the child's local transform is
		// re-solved (section 5.3.2 step 3) so its world pose is unchanged. An
		// invalid child, a parent from another scene, self-parenting and
		// parenting under one's own descendant return ValidationFailed.
		Result<void> SetParent(Entity child, Entity newParent, bool keepWorldTransform = true);

		// The world matrix, multiplying the local matrices up the parent chain
		// (section 5.3.4); always current between TransformSystem::Update passes.
		// Asserts the entity belongs to this scene.
		glm::mat4 GetWorldTransform(Entity entity);

		// Called by every code path that writes a TransformComponent from
		// outside physics (section 5.3.5). In Edit this does nothing; when
		// Running or Paused it forwards to PhysicsSystem::NotifyTransformChanged.
		void NotifyTransformChanged(Entity entity);

		// --- Destruction (section 5.7.2) ---

		// Marks `entity` and every descendant with PendingDestroyTag, so
		// IsValid() turns false at once and the flush removes the whole
		// subtree, then queues the entity's UUID for FlushDestroyQueue.
		// Destroying an entity that is invalid or already pending does nothing
		// and logs one Warn.
		// NOTE (M3.8): section 5.7.2 destroys immediately in Edit and defers
		// only when Running or Paused; the state machine that tells the two
		// apart arrives with the runtime update skeleton, so until then
		// destruction is always deferred.
		void DestroyEntity(Entity entity);

		// Removes every entity queued by DestroyEntity, descendants included,
		// from its parent's Children (or the root list), the UUID map and the
		// registry.
		// NOTE (M3.8/M11-M13): the spec's fixed per-entity order -- coroutines,
		// OnDisable, OnDestroy, physics body, audio -- and the 16-round cascade
		// arrive with the runtime update skeleton, whose stage bodies stay empty
		// until M11-M13; a flush that re-enters DestroyEntity then drains in
		// rounds. With no callbacks yet, one pass is enough.
		void FlushDestroyQueue();

	private:
		friend class Entity;

		// Walks the hierarchy in pre-order from the roots, root order then
		// child order, and calls `visit` per entity; stops the whole walk
		// when `visit` returns false. UUIDs the map no longer resolves are
		// skipped (the destroy flow keeps them consistent, section 5.7.2).
		void ForEachPreOrder(const std::function<bool(const Entity&)>& visit);

		// Removes `root` and its whole subtree from the parent's Children (or
		// the root list), the UUID map and the registry, deepest entity first.
		void RemoveSubtree(entt::entity root);

		// Moves `duplicate` in its parent's Children, or in the root list, so
		// that it sits directly after `after` (section 5.4.2 step 5). Does
		// nothing when `after` is no longer a sibling.
		void PlaceAfter(Entity duplicate, Entity after);

		// The section 5.4.2 step 6 name for a copy of `original`: its own name
		// with a trailing " (<n>)" stripped, plus the smallest " (<k>)", k >= 2,
		// that no sibling already uses. The original counts as a sibling of its
		// own copy, so duplicating "Box (2)" never produces "Box (2)" again.
		std::string DuplicateName(Entity original);

		entt::registry m_Registry;
		std::unordered_map<UUID, entt::entity> m_UUIDMap;
		std::vector<UUID> m_RootOrder;
		std::vector<UUID> m_DestroyQueue; // UUIDs pending destroy (section 5.7.2)
		uint64_t m_NextCreationIndex = 1; // starts at 1, never reused (section 5.1.2)
		std::string m_Name;

		// What the last load did not recognise, per entity (section 5.5.3):
		// component name -> its raw value for a component this build does not
		// know, or component name -> object of field name -> raw value for a
		// field the component does not have. Loading moves those items out of
		// the document and saving writes them back unchanged. The serializer is
		// the only reader and writer, which is why it is a friend instead.
		std::unordered_map<UUID, Json::Document> m_UnknownEntityData;

		friend class SceneSerializer;
	};
}

// The templated member functions of Entity reach into the scene's registry,
// so they are defined once Scene is complete (Entity.h explains why).
#include "Basalt/Scene/EntityInl.h"
