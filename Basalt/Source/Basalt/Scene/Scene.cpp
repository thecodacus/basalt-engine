// Scene, docs/design/05-ECS-Scene.md section 5.1.2.

#include "Basalt/Scene/Scene.h"

#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Scene/NameRules.h"
#include "Basalt/Scene/TransformSystem.h"

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <utility>

namespace Basalt
{
	Scene::Scene(std::string name) : m_Name(std::move(name))
	{
	}

	Entity Scene::CreateEntity(std::string_view name, Entity parent)
	{
		return CreateEntityWithUUID(UUID(), name, parent); // a new random UUID (section 5.1.2)
	}

	Entity Scene::CreateEntityWithUUID(UUID uuid, std::string_view name, Entity parent)
	{
		BS_CORE_ASSERT(uuid.IsValid(), "CreateEntityWithUUID requires a non-zero UUID");
		BS_CORE_ASSERT(!m_UUIDMap.contains(uuid), "CreateEntityWithUUID: the UUID is already in use");
		if (parent.IsValid())
		{
			BS_CORE_ASSERT(parent.GetScene() == this, "the parent belongs to another scene");
		}

		// Section 5.7.1 steps 1-2: the registry entity and the always-present
		// components (section 5.2.1).
		entt::entity handle = m_Registry.create();
		m_Registry.emplace<IDComponent>(handle, uuid, m_NextCreationIndex);
		++m_NextCreationIndex;
		m_Registry.emplace<NameComponent>(handle, SanitizeName(name));
		m_Registry.emplace<TransformComponent>(handle);
		auto& relationship = m_Registry.emplace<RelationshipComponent>(handle);
		if (parent.IsValid())
		{
			relationship.Parent = parent.GetUUID();
		}
		m_Registry.emplace<WorldTransformComponent>(handle);

		// Section 5.7.1 step 3: the UUID map, then the parent's Children or
		// the root list.
		m_UUIDMap.emplace(uuid, handle);
		if (parent.IsValid())
		{
			// Re-fetch: adding components invalidates every component
			// reference, including any held on the parent (AGENTS.md,
			// Scene/ECS).
			m_Registry.get<RelationshipComponent>(parent.GetHandle()).Children.push_back(uuid);
		}
		else
		{
			m_RootOrder.push_back(uuid);
		}
		return Entity(handle, this);
	}

	Entity Scene::FindEntityByUUID(UUID uuid)
	{
		auto it = m_UUIDMap.find(uuid);
		if (it == m_UUIDMap.end() || !m_Registry.valid(it->second))
		{
			return Entity(); // invalid if not found (section 5.1.2)
		}
		return Entity(it->second, this);
	}

	Entity Scene::FindEntityByName(std::string_view name)
	{
		Entity found;
		ForEachPreOrder(
			[&found, &name](const Entity& entity)
			{
				if (entity.GetName() == name)
				{
					found = entity;
					return false; // the first match in pre-order (section 5.1.2)
				}
				return true;
			});
		return found;
	}

	std::vector<Entity> Scene::FindEntitiesByName(std::string_view name)
	{
		std::vector<Entity> result;
		ForEachPreOrder(
			[&result, &name](const Entity& entity)
			{
				if (entity.GetName() == name)
				{
					result.push_back(entity);
				}
				return true;
			});
		return result;
	}

	std::vector<Entity> Scene::FindEntitiesByTag(std::string_view tag)
	{
		std::vector<Entity> result;
		ForEachPreOrder(
			[&result, &tag](const Entity& entity)
			{
				if (entity.HasComponent<TagComponent>() && entity.GetComponent<TagComponent>().Tag == tag)
				{
					result.push_back(entity);
				}
				return true;
			});
		return result;
	}

	const std::vector<UUID>& Scene::GetRootEntities() const
	{
		return m_RootOrder; // in root order (section 5.1.2)
	}

	uint32_t Scene::GetEntityCount() const
	{
		// The UUID map holds every created entity until its destroy flush
		// (section 5.7.2), so its size is the entity count.
		return static_cast<uint32_t>(m_UUIDMap.size());
	}

	const std::string& Scene::GetName() const
	{
		return m_Name;
	}

	void Scene::SetName(std::string_view name)
	{
		m_Name = std::string(name);
	}

	Result<void> Scene::SetParent(Entity child, Entity newParent, bool keepWorldTransform)
	{
		// Validation (section 5.3.2 step 1). Everything below assumes the new
		// edge cannot close a cycle and both entities live in this scene.
		if (!child.IsValid())
		{
			return MakeError(ErrorCode::ValidationFailed, "SetParent: the child entity is invalid");
		}
		if (child.GetScene() != this)
		{
			return MakeError(ErrorCode::ValidationFailed, "SetParent: the child belongs to another scene");
		}
		if (newParent.IsValid())
		{
			if (newParent.GetScene() != this)
			{
				return MakeError(ErrorCode::ValidationFailed, "SetParent: the new parent belongs to another scene");
			}
			if (newParent == child)
			{
				return MakeError(ErrorCode::ValidationFailed, "SetParent: an entity cannot be parented to itself");
			}
			// The new parent must not be a descendant of the child: walking up
			// from the new parent through the current (acyclic) hierarchy and
			// finding the child would close a cycle.
			for (Entity ancestor = newParent.GetParent(); ancestor.IsValid(); ancestor = ancestor.GetParent())
			{
				if (ancestor == child)
				{
					return MakeError(
						ErrorCode::ValidationFailed, "Cannot parent '{}' to its descendant '{}'", child.GetName(), newParent.GetName());
				}
			}
		}

		const UUID childUuid = child.GetUUID();
		const UUID oldParentUuid = m_Registry.get<RelationshipComponent>(child.GetHandle()).Parent;
		const UUID newParentUuid = newParent.IsValid() ? newParent.GetUUID() : UUID::Invalid();
		if (oldParentUuid == newParentUuid)
		{
			return {}; // the parent does not change, so nothing is reordered (section 5.3.2 step 2)
		}

		if (keepWorldTransform)
		{
			// Section 5.3.2 step 3: re-solve the local transform so the world
			// pose is unchanged. W is read while the child still hangs under its
			// old parent, before the hierarchy is rewired below.
			const glm::mat4 world = GetWorldTransform(child);
			const glm::mat4 parentWorld = newParent.IsValid() ? GetWorldTransform(newParent) : glm::mat4{ 1.0f };
			const glm::mat4 local = glm::inverse(parentWorld) * world;
			glm::vec3 scale;
			glm::quat rotation;
			glm::vec3 translation;
			glm::vec3 skew;
			glm::vec4 perspective;
			if (glm::decompose(local, scale, rotation, translation, skew, perspective))
			{
				TransformComponent& transform = m_Registry.get<TransformComponent>(child.GetHandle());
				transform.Translation = translation;
				transform.Rotation = glm::normalize(rotation);
				transform.Scale = scale;
				if (glm::length(skew) > 1e-4f)
				{
					BS_CORE_WARN_TAG(
						"Scene", "Reparenting '{}' under a non-uniformly scaled, rotated parent; shear was dropped", child.GetName());
				}
			}
		}

		// Section 5.3.2 step 4: rewire the hierarchy. Remove the child UUID from
		// the old parent's Children (or the root list), append it to the new
		// parent's Children (or the root list), and set Relationship.Parent.
		if (oldParentUuid.IsValid())
		{
			auto it = m_UUIDMap.find(oldParentUuid);
			if (it != m_UUIDMap.end() && m_Registry.valid(it->second))
			{
				std::erase(m_Registry.get<RelationshipComponent>(it->second).Children, childUuid);
			}
		}
		else
		{
			std::erase(m_RootOrder, childUuid);
		}
		if (newParent.IsValid())
		{
			m_Registry.get<RelationshipComponent>(newParent.GetHandle()).Children.push_back(childUuid);
		}
		else
		{
			m_RootOrder.push_back(childUuid);
		}
		m_Registry.get<RelationshipComponent>(child.GetHandle()).Parent = newParentUuid;

		// Section 5.3.2 step 5: the world pose may have changed, so physics and
		// anything else listening for transform changes must be told.
		NotifyTransformChanged(child);

		// NOTE (M3.8): section 5.3.2 step 6 fires OnEnable/OnDisable when the
		// active state of the child changes between the old and new ancestors;
		// that needs the scene state machine and the activation flow of
		// section 5.7.3.

		return {};
	}

	glm::mat4 Scene::GetWorldTransform(Entity entity)
	{
		BS_CORE_ASSERT(entity.IsValid(), "GetWorldTransform on an invalid entity");
		BS_CORE_ASSERT(entity.GetScene() == this, "GetWorldTransform: the entity belongs to another scene");

		// Section 5.3.4: multiply the local matrices up the parent chain so the
		// result is current between TransformSystem::Update passes. Collect the
		// chain from the entity up to its root, then multiply from the root down.
		std::vector<entt::entity> chain;
		entt::entity current = entity.GetHandle();
		while (true)
		{
			chain.push_back(current);
			const UUID parentUuid = m_Registry.get<RelationshipComponent>(current).Parent;
			if (!parentUuid.IsValid())
			{
				break; // this entity is a root
			}
			auto it = m_UUIDMap.find(parentUuid);
			if (it == m_UUIDMap.end() || !m_Registry.valid(it->second))
			{
				break; // a stale parent UUID ends the chain here
			}
			current = it->second;
		}

		glm::mat4 world = LocalMatrix(m_Registry.get<TransformComponent>(chain.back()));
		for (size_t i = chain.size() - 1; i-- > 0;)
		{
			world = world * LocalMatrix(m_Registry.get<TransformComponent>(chain[i]));
		}
		return world;
	}

	void Scene::NotifyTransformChanged(Entity entity)
	{
		// Section 5.3.5: in Edit this does nothing. When Running or Paused it
		// forwards to PhysicsSystem::NotifyTransformChanged, which queues a
		// teleport for the entity's body on the next fixed step.
		// NOTE (M3.8/M12): the scene state machine (M3.8) and PhysicsSystem
		// (M12) do not exist yet, so there is nothing to forward to.
		(void)entity;
	}

	void Scene::DestroyEntity(Entity entity)
	{
		// Section 5.7.2 step 1: destroying an invalid or already-pending entity
		// is a no-op that logs one Warn. IsValid() is false for both -- it
		// checks the PendingDestroyTag -- and an entity of another scene is not
		// valid here either, so its handle is never used against this registry.
		// GetUUID() reads an id the registry no longer holds as Invalid(), so
		// the message can still name the entity.
		if (!entity.IsValid() || entity.GetScene() != this)
		{
			BS_CORE_WARN_TAG("Scene", "Entity {} is already destroyed", entity.GetUUID().ToString());
			return;
		}

		// Section 5.7.2 step 2: tag the entity and every descendant, so
		// IsValid() turns false immediately across the whole subtree. The
		// explicit stack keeps a deep hierarchy off the call stack
		// (section 5.3.4).
		std::vector<entt::entity> stack;
		stack.push_back(entity.GetHandle());
		while (!stack.empty())
		{
			const entt::entity current = stack.back();
			stack.pop_back();
			m_Registry.emplace_or_replace<PendingDestroyTag>(current);
			const std::vector<UUID>& children = m_Registry.get<RelationshipComponent>(current).Children;
			for (UUID childUuid : children)
			{
				auto it = m_UUIDMap.find(childUuid);
				if (it != m_UUIDMap.end() && m_Registry.valid(it->second))
				{
					stack.push_back(it->second);
				}
			}
		}

		// Section 5.7.2 step 3: queue the entity for the flush. NOTE (M3.8):
		// in Edit this destroys immediately instead; that path arrives with
		// the scene state machine.
		m_DestroyQueue.push_back(entity.GetUUID());
	}

	void Scene::FlushDestroyQueue()
	{
		// Drain the queue before walking it: a flush that re-enters
		// DestroyEntity (from a script callback, once those exist) appends to
		// the fresh queue instead of invalidating the one being walked.
		std::vector<UUID> queue;
		queue.swap(m_DestroyQueue);

		// NOTE (M3.8/M11-M13): section 5.7.2 fixes a per-entity order --
		// coroutines, OnDisable, OnDestroy, physics body, audio, registry
		// destroy -- and drains in up to 16 rounds when a callback destroys
		// further entities. Those stage bodies are empty until M11-M13, so
		// nothing can re-enter DestroyEntity here and one pass always empties
		// the queue; the round loop lands with the runtime update skeleton.
		for (UUID rootUuid : queue)
		{
			auto it = m_UUIDMap.find(rootUuid);
			if (it == m_UUIDMap.end() || !m_Registry.valid(it->second))
			{
				continue; // already removed as part of an earlier subtree
			}
			RemoveSubtree(it->second);
		}
	}

	void Scene::RemoveSubtree(entt::entity root)
	{
		// Collect the subtree, then remove it deepest-first (post-order) so a
		// child leaves its parent's Children before the parent is touched. The
		// stack walk is iterative for deep hierarchies (section 5.3.4).
		std::vector<entt::entity> stack;
		stack.push_back(root);
		std::vector<entt::entity> collected;
		while (!stack.empty())
		{
			const entt::entity current = stack.back();
			stack.pop_back();
			collected.push_back(current);
			const std::vector<UUID>& children = m_Registry.get<RelationshipComponent>(current).Children;
			for (UUID childUuid : children)
			{
				auto it = m_UUIDMap.find(childUuid);
				if (it != m_UUIDMap.end() && m_Registry.valid(it->second))
				{
					stack.push_back(it->second);
				}
			}
		}

		// `collected` is root-first; walked backwards it is post-order.
		for (size_t i = collected.size(); i-- > 0;)
		{
			const entt::entity current = collected[i];
			const UUID uuid = m_Registry.get<IDComponent>(current).ID;

			// Detach from the parent's Children, or from the root list.
			const UUID parentUuid = m_Registry.get<RelationshipComponent>(current).Parent;
			if (parentUuid.IsValid())
			{
				auto parentIt = m_UUIDMap.find(parentUuid);
				if (parentIt != m_UUIDMap.end() && m_Registry.valid(parentIt->second))
				{
					std::erase(m_Registry.get<RelationshipComponent>(parentIt->second).Children, uuid);
				}
			}
			else
			{
				std::erase(m_RootOrder, uuid);
			}

			m_UUIDMap.erase(uuid);
			m_Registry.destroy(current);
		}
	}

	void Scene::ForEachPreOrder(const std::function<bool(const Entity&)>& visit)
	{
		// The recursion over one entity's children; returns false when the
		// walk must stop.
		std::function<bool(const Entity&)> walk = [&](const Entity& entity) -> bool
		{
			if (!visit(entity))
			{
				return false;
			}
			const std::vector<UUID>& children = m_Registry.get<RelationshipComponent>(entity.GetHandle()).Children;
			for (UUID childUuid : children)
			{
				auto it = m_UUIDMap.find(childUuid);
				if (it == m_UUIDMap.end() || !m_Registry.valid(it->second))
				{
					continue; // a stale child UUID
				}
				if (!walk(Entity(it->second, this)))
				{
					return false;
				}
			}
			return true;
		};
		for (UUID rootUuid : m_RootOrder)
		{
			auto it = m_UUIDMap.find(rootUuid);
			if (it == m_UUIDMap.end() || !m_Registry.valid(it->second))
			{
				continue; // a stale root UUID
			}
			if (!walk(Entity(it->second, this)))
			{
				return;
			}
		}
	}
}
