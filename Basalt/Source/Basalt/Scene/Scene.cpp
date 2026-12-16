// Scene, docs/design/05-ECS-Scene.md section 5.1.2.

#include "Basalt/Scene/Scene.h"

#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/NameRules.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Scene/TransformSystem.h"

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <algorithm>
#include <memory>
#include <unordered_map>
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

	Entity Scene::FindEntityByUUID(UUID uuid) const
	{
		auto it = m_UUIDMap.find(uuid);
		if (it == m_UUIDMap.end() || !m_Registry.valid(it->second))
		{
			return Entity(); // invalid if not found (section 5.1.2)
		}
		// Entity holds a non-owning Scene* because it mutates the scene through
		// it; the lookup itself changes nothing, so the const of the query is
		// shed for the handle it hands out. Entity's own const GetComponent does
		// the same (section 5.1.1).
		return Entity(it->second, const_cast<Scene*>(this));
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

	std::vector<Entity> Scene::GetEntitiesInCreationOrder()
	{
		// The UUID map holds every live entity, so it is the starting set; the
		// registry filters out the ones a destroy flush has not reached yet.
		std::vector<Entity> entities;
		entities.reserve(m_UUIDMap.size());
		for (const auto& [uuid, handle] : m_UUIDMap)
		{
			if (m_Registry.valid(handle))
			{
				entities.push_back(Entity(handle, this));
			}
		}
		std::sort(entities.begin(), entities.end(),
			[this](const Entity& left, const Entity& right) {
				return m_Registry.get<IDComponent>(left.GetHandle()).CreationIndex <
					m_Registry.get<IDComponent>(right.GetHandle()).CreationIndex;
			});
		return entities;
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
			m_UnknownEntityData.erase(uuid);
			m_Registry.destroy(current);
		}
	}

	Ref<Scene> Scene::Copy(const Ref<Scene>& source)
	{
		BS_CORE_ASSERT(source != nullptr, "Scene::Copy needs a source scene");

		auto copy = std::make_shared<Scene>(source->GetName());
		// NOTE (M3.6): section 5.4.1 step 1 also copies the scene settings; they
		// arrive with the SceneSettings of section 5.1.2.

		const std::vector<Entity> sourceEntities = source->GetEntitiesInCreationOrder();

		// Step 2: every entity in creation order, with the source's UUID, name and
		// CreationIndex and no parent yet.
		for (const Entity& entity : sourceEntities)
		{
			Entity created = copy->CreateEntityWithUUID(entity.GetUUID(), entity.GetName());
			created.GetComponent<IDComponent>().CreationIndex = entity.GetComponent<IDComponent>().CreationIndex;
		}
		copy->m_NextCreationIndex = source->m_NextCreationIndex;
		// Data the last load preserved without understanding belongs to the entity,
		// so the copy carries it too (section 5.5.3 rule 4.1).
		copy->m_UnknownEntityData = source->m_UnknownEntityData;

		// Step 3: the hierarchy verbatim. Both RelationshipComponent fields hold
		// UUIDs, which the loop above preserved, so the component copies over as
		// is; the root list keeps the source's order.
		copy->m_RootOrder = source->m_RootOrder;
		for (const Entity& entity : sourceEntities)
		{
			Entity created = copy->FindEntityByUUID(entity.GetUUID());
			created.GetComponent<RelationshipComponent>() = entity.GetComponent<RelationshipComponent>();

			// Step 4 copies InactiveTag too. It is a tag with no value, so it
			// travels through the entity's active state rather than a value copy.
			if (source->m_Registry.all_of<InactiveTag>(entity.GetHandle()))
			{
				created.SetActive(false);
			}
		}

		// Step 4: every other registered component type, in registration order,
		// through the descriptor's CopyTo hook. The excluded ones are the header the
		// loop above already wrote (ID, Name, Relationship), the runtime cache
		// (WorldTransform) and the tag (Inactive).
		for (const ComponentDescriptor& descriptor : ComponentRegistry::GetAll())
		{
			if (descriptor.CopyTo == nullptr || SceneSerializer::IsEntityLevelComponent(descriptor.Name))
			{
				continue;
			}
			for (const Entity& entity : sourceEntities)
			{
				if (descriptor.Has != nullptr && descriptor.Has(entity))
				{
					descriptor.CopyTo(entity, copy->FindEntityByUUID(entity.GetUUID()));
				}
			}
		}

		// Step 5.
		TransformSystem::Update(*copy);
		return copy;
	}

	Entity Scene::DuplicateEntity(Entity entity, std::span<const UUID> forcedIds)
	{
		BS_CORE_ASSERT(entity.IsValid(), "DuplicateEntity on an invalid entity");
		BS_CORE_ASSERT(entity.GetScene() == this, "DuplicateEntity: the entity belongs to another scene");

		// Steps 1 and 2: the subtree in pre-order, and the UUID each of its
		// entities gets in the copy. A forced ID is what a command recorded on its
		// first execution, so a redo recreates the same entities.
		std::vector<Entity> subtree;
		SceneSerializer::CollectSubtree(entity, subtree);
		std::unordered_map<UUID, UUID> remap;
		remap.reserve(subtree.size());
		for (size_t index = 0; index < subtree.size(); ++index)
		{
			const UUID forced = index < forcedIds.size() ? forcedIds[index] : UUID();
			remap.emplace(subtree[index].GetUUID(), forced.IsValid() ? forced : UUID());
		}

		// Steps 3 and 4: serialize the subtree, then rewrite only the IDs the
		// remap covers. A reference to an entity outside the subtree is left as it
		// is, which is what keeps it pointing at the same entity.
		Json::Document entities = SceneSerializer::SerializeEntities(*this, entity);
		SceneSerializer::RemapEntityUuids(entities, remap);

		// Step 5.
		const Result<std::vector<Entity>> created = SceneSerializer::DeserializeEntities(entities, *this);
		if (!created)
		{
			BS_CORE_ERROR_TAG("Scene", "Duplicating '{}' failed: {}", entity.GetName(), created.GetError().Message);
			return {};
		}
		Entity duplicateRoot = created.GetValue().front();
		PlaceAfter(duplicateRoot, entity);

		// Step 6.
		duplicateRoot.SetName(DuplicateName(entity));

		// NOTE (M3.8/M11-M13): step 8 creates the runtime state of the new
		// entities when the scene is running. That needs the runtime update
		// skeleton and the script, physics and audio stages of M11-M13.
		return duplicateRoot;
	}

	void Scene::PlaceAfter(Entity duplicate, Entity after)
	{
		BS_CORE_ASSERT(duplicate.IsValid() && after.IsValid(), "PlaceAfter needs two valid entities");
		const UUID duplicateUuid = duplicate.GetUUID();
		const UUID afterUuid = after.GetUUID();

		// Out of wherever the load appended it, then back in directly after
		// `after`. Nothing is added in between, so the references below stay valid.
		const UUID parentUuid = m_Registry.get<RelationshipComponent>(duplicate.GetHandle()).Parent;
		if (parentUuid.IsValid())
		{
			const auto parentIt = m_UUIDMap.find(parentUuid);
			if (parentIt == m_UUIDMap.end() || !m_Registry.valid(parentIt->second))
			{
				return;
			}
			std::vector<UUID>& siblings = m_Registry.get<RelationshipComponent>(parentIt->second).Children;
			std::erase(siblings, duplicateUuid);
			const auto position = std::find(siblings.begin(), siblings.end(), afterUuid);
			if (position != siblings.end())
			{
				siblings.insert(position + 1, duplicateUuid);
			}
		}
		else
		{
			std::erase(m_RootOrder, duplicateUuid);
			const auto position = std::find(m_RootOrder.begin(), m_RootOrder.end(), afterUuid);
			if (position != m_RootOrder.end())
			{
				m_RootOrder.insert(position + 1, duplicateUuid);
			}
		}
	}

	std::string Scene::DuplicateName(Entity original)
	{
		// Strip a trailing " (<n>)" to get the base name, so that duplicating an
		// already-duplicated entity does not stack the suffixes (section 5.4.2
		// step 6).
		std::string name = original.GetName();
		const size_t open = name.rfind(" (");
		if (open != std::string::npos && name.back() == ')')
		{
			// The digits between the " (" and the ')', taken in place: a substring
			// view would outlive the string it was cut from.
			const size_t digitsStart = open + 2;
			const size_t digitsEnd = name.size() - 1;
			const bool allDigits = digitsEnd > digitsStart &&
				std::all_of(name.begin() + static_cast<long>(digitsStart), name.begin() + static_cast<long>(digitsEnd),
					[](char character) { return character >= '0' && character <= '9'; });
			if (allDigits)
			{
				name = name.substr(0, open);
			}
		}

		// The names the siblings already use. The original is one of them: it is
		// the sibling its own copy is inserted next to, and duplicating "Box (2)"
		// must not produce "Box (2)" again.
		std::vector<std::string> used;
		const UUID parentUuid = m_Registry.get<RelationshipComponent>(original.GetHandle()).Parent;
		if (parentUuid.IsValid())
		{
			const auto parentIt = m_UUIDMap.find(parentUuid);
			if (parentIt != m_UUIDMap.end() && m_Registry.valid(parentIt->second))
			{
				for (UUID siblingUuid : m_Registry.get<RelationshipComponent>(parentIt->second).Children)
				{
					used.push_back(FindEntityByUUID(siblingUuid).GetName());
				}
			}
		}
		else
		{
			for (UUID siblingUuid : m_RootOrder)
			{
				used.push_back(FindEntityByUUID(siblingUuid).GetName());
			}
		}

		for (uint32_t candidate = 2;; ++candidate)
		{
			const std::string generated = name + " (" + std::to_string(candidate) + ")";
			if (std::find(used.begin(), used.end(), generated) == used.end())
			{
				return generated;
			}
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
