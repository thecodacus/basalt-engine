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

#include "Basalt/Core/Result.h"
#include "Basalt/Scene/Entity.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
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

		// --- Queries (section 5.1.2) ---

		// Invalid if not found.
		Entity FindEntityByUUID(UUID uuid);

		// The first match in pre-order from the roots; invalid if none.
		Entity FindEntityByName(std::string_view name);

		// Every match, in pre-order (section 5.1.2).
		std::vector<Entity> FindEntitiesByName(std::string_view name);
		std::vector<Entity> FindEntitiesByTag(std::string_view tag);

		const std::vector<UUID>& GetRootEntities() const; // in root order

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

		entt::registry m_Registry;
		std::unordered_map<UUID, entt::entity> m_UUIDMap;
		std::vector<UUID> m_RootOrder;
		std::vector<UUID> m_DestroyQueue; // UUIDs pending destroy (section 5.7.2)
		uint64_t m_NextCreationIndex = 1; // starts at 1, never reused (section 5.1.2)
		std::string m_Name;
	};
}

// The templated member functions of Entity reach into the scene's registry,
// so they are defined once Scene is complete (Entity.h explains why).
#include "Basalt/Scene/EntityInl.h"
