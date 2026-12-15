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

#include "Basalt/Scene/Entity.h"

#include <entt/entt.hpp>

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

	private:
		friend class Entity;

		// Walks the hierarchy in pre-order from the roots, root order then
		// child order, and calls `visit` per entity; stops the whole walk
		// when `visit` returns false. UUIDs the map no longer resolves are
		// skipped (the destroy flow keeps them consistent, section 5.7.2).
		void ForEachPreOrder(const std::function<bool(const Entity&)>& visit);

		entt::registry m_Registry;
		std::unordered_map<UUID, entt::entity> m_UUIDMap;
		std::vector<UUID> m_RootOrder;
		uint64_t m_NextCreationIndex = 1; // starts at 1, never reused (section 5.1.2)
		std::string m_Name;
	};
}

// The templated member functions of Entity reach into the scene's registry,
// so they are defined once Scene is complete (Entity.h explains why).
#include "Basalt/Scene/EntityInl.h"
