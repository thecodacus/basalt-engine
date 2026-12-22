// Scene, docs/design/05-ECS-Scene.md section 5.1.2.

#include "Basalt/Scene/Scene.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/Prefab.h"
#include "Basalt/Audio/AudioSourceInstance.h"
#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Clock.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Physics/PhysicsSystem.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/NameRules.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Basalt/Scripting/ScriptEngine.h"

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <unordered_map>
#include <utility>

namespace Basalt
{
	namespace
	{
		// Section 5.8.1 step 3.1: the ceiling on fixed steps per frame. The
		// scene's own Settings.Physics.MaxFixedStepsPerFrame (range 1-16,
		// default 5) overrides it once SceneSettings exists.
		// NOTE (M3.6): SceneSettings arrives with the scene settings.
		constexpr uint32_t MaxFixedStepsPerFrame = 5;

		// Section 5.8.1 step 3.2: the "falling behind" warning is throttled to
		// one per five wall seconds. This is a log throttle, not simulation, so
		// reading the steady clock here does not break section 5.8.2 rule 7.
		constexpr double FallingBehindWarnInterval = 5.0;

		// Section 5.7.2: a destroy cascade that needs more rounds than this is
		// a bug in whatever destroys from a callback; the rest is destroyed
		// without callbacks rather than looping forever.
		constexpr uint32_t MaxDestroyRounds = 16;
	}

	Scene::Scene(std::string name) : m_Name(std::move(name))
	{
	}

	Scene::~Scene()
	{
		// Section 5.1.2: a scene that is still running is stopped first, so
		// OnSceneStop still runs while everything the scripts can query is
		// alive. OnRuntimeStop does nothing in Edit.
		OnRuntimeStop();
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

	Entity Scene::FindPrimaryCamera()
	{
		// Section 6.4.4 step 1: the entity marked primary that was created first,
		// among the active ones. Creation order rather than hierarchy order, because
		// that is the order the frame iterates in and so the one "first" means here.
		for (Entity& entity : GetEntitiesInCreationOrder())
		{
			if (!entity.IsValid() || !entity.IsActive() || !entity.HasComponent<CameraComponent>()) continue;
			if (entity.GetComponent<CameraComponent>().Primary) return entity;
		}
		return {};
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

	Result<void> Scene::SetSiblingIndex(Entity entity, uint32_t index)
	{
		BS_CORE_ASSERT(entity.IsValid(), "SetSiblingIndex on an invalid entity");
		BS_CORE_ASSERT(entity.GetScene() == this, "SetSiblingIndex: the entity belongs to another scene");

		const UUID uuid = entity.GetUUID();
		const UUID parentUuid = m_Registry.get<RelationshipComponent>(entity.GetHandle()).Parent;

		// Section 5.5.1: the parent's Children and the root list are in child
		// order, and the serializer writes entities in that order, so the index is
		// the position in the list the entity is already in.
		if (parentUuid.IsValid())
		{
			const auto it = m_UUIDMap.find(parentUuid);
			if (it == m_UUIDMap.end() || !m_Registry.valid(it->second))
			{
				return MakeError(ErrorCode::InvalidState, "SetSiblingIndex: the parent of '{}' is gone", entity.GetName());
			}
			std::vector<UUID>& siblings = m_Registry.get<RelationshipComponent>(it->second).Children;
			return ReorderSibling(siblings, uuid, index);
		}
		return ReorderSibling(m_RootOrder, uuid, index);
	}

	Result<void> Scene::ReorderSibling(std::vector<UUID>& order, UUID uuid, uint32_t index)
	{
		const auto current = std::find(order.begin(), order.end(), uuid);
		if (current == order.end())
		{
			return MakeError(ErrorCode::InvalidState, "SetSiblingIndex: the entity is not in its sibling list");
		}

		// Take it out first: an index past the end means last, and clamping it to
		// size - 1 of the list *without* the entity would place it before the
		// siblings that follow it.
		order.erase(current);
		const size_t clamped = std::min<size_t>(index, order.size());
		order.insert(order.begin() + static_cast<ptrdiff_t>(clamped), uuid);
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
		if (m_Physics != nullptr) m_Physics->NotifyTransformChanged(entity);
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

		// Section 5.7.2 step 3: in Edit the subtree is removed straight away;
		// only a running scene defers it to the end-of-frame flush, because
		// scripts, physics and audio still have to see the entity this frame.
		if (m_State == SceneState::Edit)
		{
			RemoveSubtree(entity.GetHandle());
			return;
		}
		m_DestroyQueue.push_back(entity.GetUUID());
	}

	void Scene::FlushDestroyQueue()
	{
		// NOTE (M11-M13): section 5.7.2 fixes a per-entity order -- coroutines,
		// OnDisable, OnDestroy, physics body, audio, registry destroy -- and
		// every one of those stages is empty until its subsystem exists, so
		// nothing can re-enter DestroyEntity here yet. The round loop is in
		// place for the day one does.
		for (uint32_t round = 0; round < MaxDestroyRounds && !m_DestroyQueue.empty(); ++round)
		{
			// Drain the queue before walking it: a flush that re-enters
			// DestroyEntity appends to the fresh queue instead of invalidating
			// the one being walked.
			std::vector<UUID> queue;
			queue.swap(m_DestroyQueue);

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

		if (!m_DestroyQueue.empty())
		{
			BS_CORE_ERROR_TAG(
				"Scene", "Destroy cascade exceeded {} rounds; remaining entities destroyed without callbacks", MaxDestroyRounds);
			std::vector<UUID> queue;
			queue.swap(m_DestroyQueue);
			for (UUID rootUuid : queue)
			{
				auto it = m_UUIDMap.find(rootUuid);
				if (it != m_UUIDMap.end() && m_Registry.valid(it->second))
				{
					RemoveSubtree(it->second);
				}
			}
		}
	}

	void Scene::NotifyActiveChanged(const Entity& entity)
	{
		if (!entity.IsValid()) return;
		// Section 7.3.7: the entity's body leaves the simulation when the entity
		// goes inactive. Told once for the whole subtree here rather than per
		// entity: the system walks the subtree itself, in the same order. A copy,
		// because reading the active flag goes through the registry.
		Entity self = entity;
		if (m_Physics != nullptr) m_Physics->OnEntityActiveChanged(self, self.IsActive());
		if (m_RuntimeContext.Scripts == nullptr) return;
		// Pre-order, so a parent is told before its children (section 5.8.2 rule 1).
		// Not a const walk: an Entity's active state and its children are read
		// through the scene's registry, which is not const. Children go on the
		// stack reversed so they come off in order, which makes this a depth-first
		// pre-order walk: a parent, then its first child's whole subtree, then its
		// second child's.
		std::vector<Entity> stack{ entity };
		while (!stack.empty())
		{
			Entity current = stack.back();
			stack.pop_back();
			m_RuntimeContext.Scripts->OnEntityActiveChanged(current, current.IsActive());
			const std::vector<Entity> children = current.GetChildren();
			for (size_t index = children.size(); index-- > 0;)
			{
				stack.push_back(children[index]);
			}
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

			// Section 5.7.2's per-entity order: the script teardown of this entity
			// runs before its components go, deepest first, so an OnDestroy can
			// still query what the entity holds.
			// The handle is used directly rather than through FindEntityByUUID:
			// the entity carries PendingDestroyTag by now, so the Entity that
			// lookup builds would report itself invalid.
			if (m_RuntimeContext.Scripts != nullptr && m_Registry.any_of<ScriptComponent>(current))
			{
				m_RuntimeContext.Scripts->DestroyInstance(Entity{ current, this });
			}

			// Section 5.7.2 step 4: the body goes next, and it is
			// PhysicsSystem::DestroyBody that synthesises the Exit events of the
			// pairs this entity took part in (section 7.3.5). A character's inner
			// body goes with its character. Null in Edit state, where no body was
			// ever created.
			if (m_Physics != nullptr) m_Physics->DestroyBody(Entity{ current, this });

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
		BS_CORE_ASSERT(source->GetState() == SceneState::Edit, "Scene::Copy needs the source scene in Edit");

		// The component walk below reads the registry, and a scene copied while the
		// registry is empty would lose every component without a word about it. The
		// application initializes the registry at startup and a test that builds a
		// scene by hand does so explicitly, but the call is idempotent and cheap, so
		// asking here costs a pointer check and turns a silent divergence into a
		// stated one.
		ComponentRegistry::Initialize();

		auto copy = std::make_shared<Scene>(source->GetName());
		// Section 5.4.1 step 1: the settings come along, or the running scene would
		// simulate under different values than the edit scene it was copied from.
		copy->SetSettings(source->GetSettings());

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
		// is, which is what keeps it pointing at the same entity. The Entity-typed
		// script properties are rewritten through the same remap (section 5.4.2
		// step 4), reading their schema from the Script assets.
		Json::Document entities = SceneSerializer::SerializeEntities(*this, entity);
		SceneSerializer::RemapEntityUuids(entities, remap);
		SceneSerializer::RemapScriptEntityProperties(entities, remap, m_RuntimeContext.Assets);

		// Step 5. The hooks are suppressed while the subtree deserializes; step 8
		// below builds the runtime state once it is complete.
		m_SuppressRuntimeHooks = true;
		const Result<std::vector<Entity>> created = SceneSerializer::DeserializeEntities(entities, *this);
		m_SuppressRuntimeHooks = false;
		if (!created)
		{
			BS_CORE_ERROR_TAG("Scene", "Duplicating '{}' failed: {}", entity.GetName(), created.GetError().Message);
			return {};
		}
		Entity duplicateRoot = created.GetValue().front();
		PlaceAfter(duplicateRoot, entity);

		// Step 6.
		duplicateRoot.SetName(DuplicateName(entity));

		// Step 8: the runtime state of the new entities, as in section 5.6.3 step
		// 5, when the scene is running. The deferred-script-create depth is not
		// raised -- a duplicate is one self-contained subtree, and a script
		// instance is created by the end-of-frame ReconcileInstances either way
		// (09-Scripting.md section 9.3.5's runtime-creation note).
		if (IsRunning() || GetState() == SceneState::Paused)
		{
			for (const Entity& newEntity : created.GetValue())
			{
				CreateRuntimeStateFor(newEntity);
			}
		}
		return duplicateRoot;
	}

	Entity Scene::InstantiatePrefab(AssetHandle prefab, const PrefabSpawnParams& params, std::span<const UUID> forcedIds)
	{
		// Step 1: load the Prefab asset. A missing or error asset is the one logged
		// failure of the section, never a crash; the scene keeps going without the
		// subtree.
		Ref<Prefab> prefabAsset = nullptr;
		if (m_RuntimeContext.Assets != nullptr)
		{
			prefabAsset = std::dynamic_pointer_cast<Prefab>(m_RuntimeContext.Assets->GetAsset(prefab));
		}
		if (prefabAsset == nullptr || prefabAsset->HasFlag(AssetFlags::Error))
		{
			BS_CORE_ERROR_TAG("Scene", "Cannot instantiate prefab {}: the prefab asset is missing or failed to load", prefab.ToString());
			return {};
		}

		const Json::Document& document = prefabAsset->GetDocument();
		if (!document.contains("Entities") || !document["Entities"].is_array())
		{
			BS_CORE_ERROR_TAG("Scene", "Cannot instantiate prefab {}: the prefab document has no Entities array", prefab.ToString());
			return {};
		}
		const Json::Document& entitiesJson = document["Entities"];

		// Step 2: build the remap, prefab-local UUID -> new (or forced) UUID, for
		// every entity in prefab pre-order. The Entities array is written in
		// pre-order (section 5.6.1), so the array index is the pre-order index and
		// matches the order DeserializeEntities answers.
		std::unordered_map<UUID, UUID> remap;
		std::vector<UUID> localIds;
		remap.reserve(entitiesJson.size());
		localIds.reserve(entitiesJson.size());
		for (size_t index = 0; index < entitiesJson.size(); ++index)
		{
			const Json::Document& entityDoc = entitiesJson[index];
			UUID local = UUID::Invalid();
			if (entityDoc.is_object() && entityDoc.contains("ID"))
			{
				const Result<UUID> parsed = Json::ToUUID(entityDoc["ID"], "/Entities/ID");
				if (parsed)
				{
					local = parsed.GetValue();
				}
			}
			if (!local.IsValid())
			{
				BS_CORE_ERROR_TAG("Scene", "Cannot instantiate prefab {}: an entity has no valid ID", prefab.ToString());
				return {};
			}
			const UUID forced = index < forcedIds.size() ? forcedIds[index] : UUID();
			remap.emplace(local, forced.IsValid() ? forced : UUID());
			localIds.push_back(local);
		}

		// Step 3: raise the deferred-script-create depth, rewrite the IDs and the
		// Entity-typed script properties through the remap, then deserialize. The
		// document is copied because the prefab asset's own document is const.
		Json::Document entities = entitiesJson;
		SceneSerializer::RemapEntityUuids(entities, remap);
		SceneSerializer::RemapScriptEntityProperties(entities, remap, m_RuntimeContext.Assets);

		BeginDeferredScriptCreate();
		m_SuppressRuntimeHooks = true;
		const Result<std::vector<Entity>> createdResult = SceneSerializer::DeserializeEntities(entities, *this);
		m_SuppressRuntimeHooks = false;
		if (!createdResult)
		{
			EndDeferredScriptCreate();
			BS_CORE_ERROR_TAG("Scene", "Cannot instantiate prefab {}: {}", prefab.ToString(), createdResult.GetError().Message);
			return {};
		}
		std::vector<Entity> created = createdResult.GetValue();

		// The SourceEntity assignment below indexes `created` by the document's entity
		// index and the spawn params read its front, so a document that answered a
		// different number of entities -- an empty `Entities` array, which section
		// 5.6.1 forbids -- is refused here rather than walked out of bounds.
		if (created.empty() || created.size() != entitiesJson.size())
		{
			EndDeferredScriptCreate();
			BS_CORE_ERROR_TAG("Scene", "Cannot instantiate prefab {}: the subtree does not match the document", prefab.ToString());
			return {};
		}

		// Every created entity is an instance of this prefab: PrefabComponent with
		// the prefab handle, the entity's own prefab-local ID, and no overrides.
		for (size_t index = 0; index < created.size(); ++index)
		{
			PrefabComponent& component = created[index].AddComponent<PrefabComponent>();
			component.Prefab = prefab;
			component.SourceEntity = localIds[index];
			component.Overrides.clear();
		}

		// Step 4: the root goes under params.Parent (or stays at the scene roots)
		// and carries the spawn params. keepWorldTransform is false so the prefab
		// root's local transform stays, as the section asks, and the spawn params
		// then override the fields they set.
		Entity root = created.front();
		if (params.Parent.IsValid())
		{
			(void)SetParent(root, params.Parent, false);
		}
		TransformComponent& transform = root.GetComponent<TransformComponent>();
		if (params.Translation.has_value())
		{
			transform.Translation = *params.Translation;
		}
		if (params.Rotation.has_value())
		{
			transform.Rotation = *params.Rotation;
		}
		if (params.Scale.has_value())
		{
			transform.Scale = *params.Scale;
		}
		if (params.Name.has_value())
		{
			root.SetName(*params.Name);
		}

		// Step 5: the runtime state of each new entity, in pre-order. Script
		// instances are queued while the depth is above zero (step 6 drains them).
		if (IsRunning() || GetState() == SceneState::Paused)
		{
			for (Entity& entity : created)
			{
				CreateRuntimeStateFor(entity);
			}
		}

		// Step 6: lower the depth; the outermost call drains the queued instances.
		EndDeferredScriptCreate();
		return root;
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

	// ---------------------------------------------------------------------------
	// Runtime (sections 5.7.4, 5.8)
	// ---------------------------------------------------------------------------

	Result<void> Scene::OnRuntimeStart(const RuntimeContext& context)
	{
		BS_CORE_ASSERT(m_State == SceneState::Edit, "Scene::OnRuntimeStart needs a scene in Edit");

		// Step 1: the context is copied, not borrowed: the scene keeps working
		// while the session that handed it over is replaced (section 5.1.2).
		m_RuntimeContext = context;

		// Step 2: PreloadDependencies loads every referenced asset, so a load
		// never stalls on an import mid-frame. Its failures are already logged
		// and resolve to error assets.
		// NOTE (M4): the asset manager does not exist yet.

		// Step 3: physics comes up before a script sees the scene, so the first
		// OnCreate can already query it. The settings start from the project's
		// `Settings.Physics` when the session handed one over (section 7.9, so a
		// project's gravity, fixed rate, layers and collision matrix reach the
		// running simulation), and the scene's own `Settings.Gravity` overrides the
		// project's gravity on top (section 5.1.2). A scene with no project runs with
		// the engine defaults plus its gravity override.
		{
			PhysicsSettings settings = context.Physics != nullptr ? *context.Physics : PhysicsSettings{};
			// A scene's own gravity overrides the project's (section 5.1.2); with no
			// scene gravity the project's gravity applies.
			if (m_Settings.Gravity.has_value())
			{
				settings.Gravity = *m_Settings.Gravity;
			}
			m_Physics = std::make_unique<PhysicsSystem>(this, settings);
			// Section 7.3.3's mesh collider reads a mesh through the session's
			// asset manager, which the context hands over.
			m_Physics->SetAssetManager(m_RuntimeContext.Assets);
			// Section 7.2.3: a failed initialise leaves the scene without physics
			// and logs. It is not a reason to refuse to run the scene.
			if (m_Physics->Initialize().IsOk())
			{
				m_Physics->CreateBodiesForScene();
			}
		}

		// Step 4: one audio source instance per AudioSource entity, each
		// PlayOnStart one already playing (08-Audio.md section 8.3.2). The scene
		// borrows the engine and the asset manager from the context; without an
		// audio engine the scene simply runs without sources.
		if (m_RuntimeContext.Audio != nullptr && m_RuntimeContext.Assets != nullptr)
		{
			for (Entity& entity : GetEntitiesInCreationOrder())
			{
				if (!entity.IsValid() || !entity.IsActive())
				{
					continue;
				}
				const AudioSourceComponent* component = entity.TryGetComponent<AudioSourceComponent>();
				if (component == nullptr)
				{
					continue;
				}
				m_AudioSources.emplace_back(entity,
					std::make_unique<AudioSourceInstance>(*m_RuntimeContext.Audio, *m_RuntimeContext.Assets, *component, entity.GetName()));
			}
		}

		// Step 5: the scene is running from here on, and its clock starts at
		// zero with a clean accumulator. The fixed rate is the project's
		// `Settings.Physics.FixedRate` (section 7.9) unless the scene overrides its
		// own `Settings.FixedDeltaTime` (section 5.1.2), which wins.
		m_Time = TimeState{};
		if (m_Physics != nullptr)
		{
			m_Time.FixedDeltaTime = 1.0F / static_cast<float>(m_Physics->GetSettings().FixedRate);
		}
		if (m_Settings.FixedDeltaTime.has_value())
		{
			m_Time.FixedDeltaTime = *m_Settings.FixedDeltaTime;
		}
		m_Time.Deterministic = context.Deterministic;
		m_FixedStepAccumulator = 0.0f;
		m_LastBehindWarning = 0.0;
		m_State = SceneState::Running;

		// Step 6: script instances for every Script in creation order, then
		// OnCreate for all of them and OnEnable for the active ones.
		// NOTE (M11.4): the instances exist with their properties assigned
		// (09-Scripting.md section 9.2.3); section 9.3.4's callbacks are the next
		// task, so only the first half of this step runs.
		if (context.Scripts != nullptr) context.Scripts->OnSceneStart(*this);

		// Step 7: the world matrices are current before the first frame.
		TransformSystem::Update(*this);
		return {};
	}

	void Scene::OnRuntimeStop()
	{
		if (m_State == SceneState::Edit)
		{
			return;
		}

		// The stop order is the start order reversed, so a callback still runs
		// while everything it can query is alive.
		// NOTE (M11.4): Scripts->OnSceneStop, in reverse creation order, once there
		// is an order to reverse; for now every instance is dropped.
		if (m_RuntimeContext.Scripts != nullptr) m_RuntimeContext.Scripts->OnSceneStop();
		// Every audio source instance is stopped and destroyed here (08-Audio.md
		// section 8.1.4 step 3), after the scripts above have had OnDestroy: a script
		// that stops a source from its own OnDestroy still has a live source to stop.
		m_AudioSources.clear();

		// Step 4: entities the destroy queue still holds never see a callback;
		// they are removed as they would be with every stage empty.
		FlushDestroyQueue();

		// The system is shut down and destroyed together: nothing outside the
		// scene owns one (section 7.2.2), and a second scene starting in the same
		// process gets its own.
		if (m_Physics != nullptr)
		{
			m_Physics->Shutdown();
			m_Physics.reset();
		}

		m_FixedStepAccumulator = 0.0f;
		m_PendingSceneLoad = UUID(0);
		m_Stepping = false;
		m_State = SceneState::Edit;
	}

	void Scene::OnUpdateRuntime(Timestep ts)
	{
		// An Edit scene has no runtime state to advance; the editor calls
		// OnUpdateEditor for those (section 5.1.2).
		if (m_State == SceneState::Edit)
		{
			return;
		}

		if (m_StageTracing)
		{
			m_StageTrace.clear();
		}
		RecordStage({ RuntimeStage::Time, {} });

		// Step 1: the clock. A paused scene freezes DeltaTime by way of the
		// TimeScale of section 3.7, so TimeSinceStart and FrameCount still
		// advance exactly as the formula says and only the delta is zero.
		const float savedTimeScale = m_Time.TimeScale;
		if (m_State == SceneState::Paused && !m_Stepping)
		{
			m_Time.TimeScale = 0.0f;
		}
		m_Time.Update(ts);
		m_Time.TimeScale = savedTimeScale;

		const float deltaTime = m_Time.DeltaTime;

		// Step 2: a paused scene runs only the PausedUpdate scripts, then the
		// stages that do not depend on the passage of time.
		if (m_State == SceneState::Paused && !m_Stepping)
		{
			RunEntityStage(RuntimeStage::PausedScripts, m_Time.DeltaTime);
			RunEntityStage(RuntimeStage::Transforms);
			RunEntityStage(RuntimeStage::Destroy);
			ReconcileInstances();
			RunEntityStage(RuntimeStage::Audio);
			UpdateAudio();
			RunEntityStage(RuntimeStage::Overlay);
			return;
		}

		// Step 3: the fixed-step loop, the same shape as the physics loop of
		// 07-Physics.md section 7.4.3. The ceiling is the project's
		// Settings.Physics.MaxFixedStepsPerFrame (section 7.9) when a physics system
		// is up, and the engine default otherwise.
		const float fixedDt = m_Time.FixedDeltaTime;
		const uint32_t maxFixedSteps = m_Physics != nullptr ? m_Physics->GetSettings().MaxFixedStepsPerFrame : MaxFixedStepsPerFrame;
		const float maxSteps = static_cast<float>(maxFixedSteps) * fixedDt;
		if (deltaTime > maxSteps)
		{
			const double now = IClock::GetSteadyClock().Now();
			if (now - m_LastBehindWarning >= FallingBehindWarnInterval)
			{
				m_LastBehindWarning = now;
				BS_CORE_WARN_TAG("Scene", "Simulation is falling behind");
			}
		}
		m_FixedStepAccumulator += std::min(deltaTime, maxSteps);
		while (m_FixedStepAccumulator >= fixedDt)
		{
			RunFixedStep(fixedDt);
			m_FixedStepAccumulator -= fixedDt;
		}

		// Steps 4 to 9.
		RunEntityStage(RuntimeStage::Update, m_Time.DeltaTime);
		RunEntityStage(RuntimeStage::LateUpdate, m_Time.DeltaTime);
		RunEntityStage(RuntimeStage::Transforms);
		RunEntityStage(RuntimeStage::Destroy);
		// Section 9.3.5's runtime creation, which is what this is: every entity that
		// gained a ScriptComponent during the frame now has its instance, and the
		// instances created get their first OnUpdate in the next frame.
		ReconcileInstances();
		RunEntityStage(RuntimeStage::Audio);
		UpdateAudio();
		RunEntityStage(RuntimeStage::Overlay);
	}

	AudioSourceInstance* Scene::GetAudioSource(Entity entity) const
	{
		// The list is short (one per AudioSource entity) and the only caller is a
		// component edit, so the linear search is the cheap answer.
		for (const auto& [owner, source] : m_AudioSources)
		{
			if (owner == entity)
			{
				return source.get();
			}
		}
		return nullptr;
	}

	void Scene::UpdateAudio()
	{
		AudioEngine* audio = m_RuntimeContext.Audio;
		if (audio == nullptr)
		{
			return;
		}

		// Step 1: the listener is the first active entity with an active
		// AudioListenerComponent; without one it is the scene's primary camera; with
		// neither the engine keeps its origin, -Z default (08 section 8.3.2).
		Entity listener;
		for (Entity& entity : GetEntitiesInCreationOrder())
		{
			if (!entity.IsValid() || !entity.IsActive())
			{
				continue;
			}
			const AudioListenerComponent* component = entity.TryGetComponent<AudioListenerComponent>();
			if (component != nullptr && component->Active)
			{
				listener = entity;
				break;
			}
		}
		if (!listener.IsValid())
		{
			listener = FindPrimaryCamera();
		}
		if (listener.IsValid())
		{
			const glm::mat4 world = GetWorldTransform(listener);
			audio->SetListener(glm::vec3(world[3]), -glm::vec3(world[2]), glm::vec3(world[1]));
		}

		// Step 2: every source follows its entity's world transform, position and
		// forward together (08 section 8.4 step 2).
		for (auto& [entity, source] : m_AudioSources)
		{
			if (!entity.IsValid() || !entity.IsActive())
			{
				continue;
			}
			const glm::mat4 world = GetWorldTransform(entity);
			source->SetWorldTransform(glm::vec3(world[3]), -glm::vec3(world[2]));
		}
	}

	void Scene::ReconcileInstances()
	{
		if (m_RuntimeContext.Scripts == nullptr) return;

		// Entities with a ScriptComponent and no instance, in creation order. The
		// engine answers nullptr for an entity whose script asset cannot be loaded,
		// so an entity that stays uninstanceable is retried once per frame and
		// reports once per frame, which is the retry the spec leaves open.
		std::vector<Entity> pending;
		for (Entity entity : GetEntitiesInCreationOrder())
		{
			if (!entity.IsValid() || entity.TryGetComponent<ScriptComponent>() == nullptr) continue;
			if (m_RuntimeContext.Scripts->GetInstance(entity) != nullptr) continue;
			pending.push_back(entity);
		}
		if (!pending.empty())
		{
			m_RuntimeContext.Scripts->CreateInstances(pending);
		}
	}

	void Scene::CreateRuntimeStateFor(Entity entity)
	{
		if (!entity.IsValid())
		{
			return;
		}

		// Physics (section 5.7.1): a RigidBody, any collider or a CharacterController
		// creates the body, or marks the existing one for recreation. CreateBody
		// routes a CharacterController entity to CreateCharacter itself.
		const bool hasPhysics = entity.HasComponent<RigidBodyComponent>() || entity.HasComponent<BoxColliderComponent>() ||
			entity.HasComponent<SphereColliderComponent>() || entity.HasComponent<CapsuleColliderComponent>() ||
			entity.HasComponent<MeshColliderComponent>() || entity.HasComponent<CharacterControllerComponent>();
		if (hasPhysics && m_Physics != nullptr)
		{
			if (m_Physics->HasBody(entity) || m_Physics->HasCharacter(entity))
			{
				m_Physics->MarkBodyChanged(entity, BodyChange::Recreate);
			}
			else
			{
				m_Physics->CreateBody(entity);
			}
		}

		// Audio (section 5.7.1): one source per entity, honouring PlayOnStart.
		if (entity.HasComponent<AudioSourceComponent>() && GetAudioSource(entity) == nullptr)
		{
			CreateRuntimeAudioSource(entity);
		}

		// Script (section 5.7.1): while a prefab subtree is being built the instance
		// is queued and section 5.6.3 step 6 creates it once the subtree exists;
		// otherwise the end-of-frame ReconcileInstances creates it, which is the
		// runtime-creation rule 09-Scripting.md section 9.3.5 fixes.
		if (entity.HasComponent<ScriptComponent>() && m_RuntimeContext.Scripts != nullptr && m_DeferredScriptCreateDepth > 0)
		{
			m_DeferredScriptCreates.push_back(entity);
		}
	}

	void Scene::DestroyRuntimeStateFor(Entity entity)
	{
		if (!entity.IsValid())
		{
			return;
		}
		// Script first (section 5.7.1): coroutines discarded, OnDisable if enabled,
		// OnDestroy. Physics and audio are still alive for the callback.
		if (entity.HasComponent<ScriptComponent>() && m_RuntimeContext.Scripts != nullptr)
		{
			m_RuntimeContext.Scripts->DestroyInstance(entity);
		}
		if (m_Physics != nullptr)
		{
			if (m_Physics->HasCharacter(entity))
			{
				m_Physics->DestroyCharacter(entity);
			}
			else if (m_Physics->HasBody(entity))
			{
				m_Physics->DestroyBody(entity);
			}
		}
		// Audio: dropping the instance stops and uninits the sound (its destructor).
		std::erase_if(m_AudioSources, [&entity](const auto& entry) { return entry.first == entity; });
	}

	void Scene::CreateRuntimeAudioSource(Entity entity)
	{
		// The same guard OnRuntimeStart step 4 uses: an inactive entity gets no
		// source until it is active, and the scene borrows the engine and the asset
		// manager from the context.
		if (m_RuntimeContext.Audio == nullptr || m_RuntimeContext.Assets == nullptr || !entity.IsActive())
		{
			return;
		}
		const AudioSourceComponent* component = entity.TryGetComponent<AudioSourceComponent>();
		if (component == nullptr)
		{
			return;
		}
		m_AudioSources.emplace_back(
			entity, std::make_unique<AudioSourceInstance>(*m_RuntimeContext.Audio, *m_RuntimeContext.Assets, *component, entity.GetName()));
	}

	void Scene::EndDeferredScriptCreate()
	{
		if (m_DeferredScriptCreateDepth > 0)
		{
			--m_DeferredScriptCreateDepth;
		}
		// Still nested: the outermost End drains. A script that instantiates another
		// prefab inside OnCreate runs its own Begin/End, and its own depth reaching
		// zero drains its own queue (section 5.6.3 step 6).
		if (m_DeferredScriptCreateDepth != 0)
		{
			return;
		}

		// The whole subtree exists now. The list is moved out before the instances
		// are created, so a nested instantiation appends to a fresh list and its own
		// End drains it rather than re-entering this loop.
		std::vector<Entity> queued;
		queued.swap(m_DeferredScriptCreates);
		if (queued.empty() || m_RuntimeContext.Scripts == nullptr)
		{
			return;
		}
		// CreateInstances creates every instance first and only then runs OnCreate
		// and OnEnable, in queue order (= pre-order), so a script can reach a
		// neighbour's instance from its own OnCreate (09-Scripting.md section 9.3.5).
		m_RuntimeContext.Scripts->CreateInstances(queued);
	}

	void Scene::HandleComponentAdded(const ComponentDescriptor& descriptor, Entity entity)
	{
		// Section 5.7.1: the hooks act only while the scene is Running or Paused, and
		// never while a subtree is being deserialized (the caller builds the runtime
		// state once the entity is complete).
		if (m_State == SceneState::Edit || m_SuppressRuntimeHooks || !entity.IsValid())
		{
			return;
		}
		const std::string_view name = descriptor.Name;
		const bool physics = name == ComponentRegistry::Get<RigidBodyComponent>().Name ||
			name == ComponentRegistry::Get<BoxColliderComponent>().Name || name == ComponentRegistry::Get<SphereColliderComponent>().Name ||
			name == ComponentRegistry::Get<CapsuleColliderComponent>().Name ||
			name == ComponentRegistry::Get<MeshColliderComponent>().Name ||
			name == ComponentRegistry::Get<CharacterControllerComponent>().Name;
		if (physics || name == ComponentRegistry::Get<AudioSourceComponent>().Name ||
			name == ComponentRegistry::Get<ScriptComponent>().Name)
		{
			CreateRuntimeStateFor(entity);
		}
	}

	void Scene::HandleComponentRemoved(const ComponentDescriptor& descriptor, Entity entity)
	{
		if (m_State == SceneState::Edit || m_SuppressRuntimeHooks || !entity.IsValid())
		{
			return;
		}
		const std::string_view name = descriptor.Name;
		const bool physics = name == ComponentRegistry::Get<RigidBodyComponent>().Name ||
			name == ComponentRegistry::Get<BoxColliderComponent>().Name || name == ComponentRegistry::Get<SphereColliderComponent>().Name ||
			name == ComponentRegistry::Get<CapsuleColliderComponent>().Name ||
			name == ComponentRegistry::Get<MeshColliderComponent>().Name ||
			name == ComponentRegistry::Get<CharacterControllerComponent>().Name;
		if (physics)
		{
			// Section 5.7.1: recreate while other physics components remain, destroy
			// the body or character once none do. The component is already removed by
			// the time this runs, so the query below sees the post-removal state.
			const bool anyPhysicsRemains = entity.HasComponent<RigidBodyComponent>() || entity.HasComponent<BoxColliderComponent>() ||
				entity.HasComponent<SphereColliderComponent>() || entity.HasComponent<CapsuleColliderComponent>() ||
				entity.HasComponent<MeshColliderComponent>() || entity.HasComponent<CharacterControllerComponent>();
			if (m_Physics != nullptr)
			{
				if (anyPhysicsRemains)
				{
					m_Physics->MarkBodyChanged(entity, BodyChange::Recreate);
				}
				else if (m_Physics->HasCharacter(entity))
				{
					m_Physics->DestroyCharacter(entity);
				}
				else if (m_Physics->HasBody(entity))
				{
					m_Physics->DestroyBody(entity);
				}
			}
		}
		else if (name == ComponentRegistry::Get<AudioSourceComponent>().Name)
		{
			std::erase_if(m_AudioSources, [&entity](const auto& entry) { return entry.first == entity; });
		}
		else if (name == ComponentRegistry::Get<ScriptComponent>().Name)
		{
			if (m_RuntimeContext.Scripts != nullptr)
			{
				m_RuntimeContext.Scripts->DestroyInstance(entity);
			}
		}
	}

	void Scene::OnUpdateEditor(Timestep ts)
	{
		// Section 5.1.2: the editor's per-frame call runs the transform pass and no
		// simulation stage, so the viewport is current without simulating the game. The
		// input and animation stages that follow the editor milestones take the
		// timestep too; until they exist the clock is the only thing it is for, and it
		// matters: BuildRenderScene publishes TimeState::UnscaledDeltaTime as
		// RenderScene::DeltaTime (section 6.4.4), section 6.10.3's exposure adaptation
		// is driven by it, and an edit scene whose clock never moved would hold the
		// exposure at the buffer's initial 1 for the whole session -- which is a sky
		// that never comes up out of the wash.
		m_Time.Update(ts);
		TransformSystem::Update(*this);
	}

	void Scene::SetPaused(bool paused)
	{
		// Section 5.1.2: Running <-> Paused. An Edit scene has nothing to
		// pause; starting and stopping a run is the session's job (M14).
		if (m_State == SceneState::Running)
		{
			m_State = paused ? SceneState::Paused : SceneState::Running;
		}
		else if (m_State == SceneState::Paused && !paused)
		{
			m_State = SceneState::Running;
		}
	}

	void Scene::Step(uint32_t frames)
	{
		BS_CORE_ASSERT(m_State == SceneState::Paused, "Scene::Step needs a paused scene");
		for (uint32_t frame = 0; frame < frames; ++frame)
		{
			// Inside Step the pause does not apply (section 5.8.1 step 2) and
			// the delta is the fixed one (section 5.1.2).
			m_Stepping = true;
			OnUpdateRuntime(Timestep(m_Time.FixedDeltaTime));
			m_Stepping = false;
		}
	}

	void Scene::RequestLoadScene(UUID scene)
	{
		// Section 5.8.1: the request is only recorded; the session performs the
		// load after the frame, so nothing observes a half-loaded scene.
		m_PendingSceneLoad = scene;
	}

	UUID Scene::ConsumePendingSceneLoad()
	{
		const UUID pending = m_PendingSceneLoad;
		m_PendingSceneLoad = UUID(0);
		return pending;
	}

	SceneState Scene::GetState() const
	{
		return m_State;
	}

	bool Scene::IsRunning() const
	{
		return m_State == SceneState::Running || m_State == SceneState::Paused;
	}

	const TimeState& Scene::GetTime() const
	{
		return m_Time;
	}

	TimeState& Scene::GetTime()
	{
		return m_Time;
	}

	const RuntimeContext& Scene::GetRuntimeContext() const
	{
		return m_RuntimeContext;
	}

	void Scene::SetRuntimeStageTracing(bool enabled)
	{
		m_StageTracing = enabled;
		if (!enabled)
		{
			m_StageTrace.clear();
		}
	}

	std::span<const Scene::RuntimeStageRecord> Scene::GetRuntimeStageTrace() const
	{
		return m_StageTrace;
	}

	void Scene::ClearRuntimeStageTrace()
	{
		m_StageTrace.clear();
	}

	void Scene::RecordStage(const RuntimeStageRecord& record)
	{
		if (m_StageTracing)
		{
			m_StageTrace.push_back(record);
		}
	}

	void Scene::RunFixedStep(float fixedDt)
	{
		// Section 5.8.1 step 3.4, in the spec's order: scripts first, so a
		// script's change is in the step that reads it, then physics, then the
		// contacts physics produced.
		RunEntityStage(RuntimeStage::FixedUpdate, fixedDt);
		// 2. Physics steps the world: queued changes and teleports, kinematic
		//    targets, characters, the Jolt step itself, the pull back into
		//    Transforms and the contact events (section 7.4.2).
		if (m_Physics != nullptr) m_Physics->FixedStep(fixedDt);
		RunEntityStage(RuntimeStage::PhysicsStep);
		// 3. The events the step produced go to the scripts in the order of
		//    section 7.4.4, before anything else in the frame runs. An empty list
		//    is the usual answer and dispatches nothing.
		if (m_Physics != nullptr && m_RuntimeContext.Scripts != nullptr)
		{
			m_RuntimeContext.Scripts->DispatchContactEvents(m_Physics->ConsumeContactEvents());
		}
		RunEntityStage(RuntimeStage::ContactEvents);
		(void)fixedDt;
	}

	void Scene::RunEntityStage(RuntimeStage stage, float deltaTime)
	{
		RecordStage({ stage, {} });

		// The four script stages call the session's script engine, which iterates
		// its own instances in creation order rather than this scene's entities:
		// an instance exists for exactly the entities that had a ScriptComponent
		// when it was created. A scene with no session has no engine and runs
		// nothing here.
		if (m_RuntimeContext.Scripts != nullptr)
		{
			switch (stage)
			{
				case RuntimeStage::PausedScripts:
				case RuntimeStage::Update:
					m_RuntimeContext.Scripts->Update(deltaTime);
					break;
				case RuntimeStage::LateUpdate:
					m_RuntimeContext.Scripts->LateUpdate(deltaTime);
					break;
				case RuntimeStage::FixedUpdate:
					m_RuntimeContext.Scripts->FixedUpdate(deltaTime);
					break;
				case RuntimeStage::Destroy:
					// Section 5.7.2's end-of-frame flush: the queue is emptied here,
					// after scripts, physics and audio have seen the entity this
					// frame, and every entity in it is torn down deepest first.
					FlushDestroyQueue();
					break;
				default:
					break;
			}
		}

		if (stage == RuntimeStage::Transforms)
		{
			// Section 5.1.2's transform pass, and the reason this stage exists: the
			// scripts above wrote local transforms, so the world matrices are
			// recomputed here and the render scene of the next frame is current.
			// Without it a script that moved an entity with no physics body moved
			// it in the scene and nowhere else -- the renderer kept drawing the
			// position the entity started the frame at.
			TransformSystem::Update(*this);
		}

		// NOTE (M11-M13): the other stages call their subsystem -- PhysicsSystem
		// for PhysicsStep and ContactEvents, AudioEngine for Audio, the overlay
		// collector for Overlay. Until those exist the stage visits the entities
		// it would have visited: every live entity in creation order (section
		// 5.8.2 rule 1) whose effective activity is true, so an entity under an
		// inactive ancestor is skipped too (section 5.7.3). Recording that walk is
		// what makes the order and the inactive rule observable while the bodies
		// are still empty.
		if (!m_StageTracing)
		{
			return;
		}
		for (Entity entity : GetEntitiesInCreationOrder())
		{
			if (entity.IsValid() && entity.IsActive())
			{
				RecordStage({ stage, entity });
			}
		}
	}
	Result<void> CheckSceneSettings(const SceneSettings& settings)
	{
		// `int`, because glm indexes a vector with an int and a uint32_t here would
		// narrow on every use.
		if (settings.Gravity.has_value())
		{
			for (int axis = 0; axis < 3; ++axis)
			{
				const float value = (*settings.Gravity)[axis];
				if (value < -1000.0f || value > 1000.0f)
				{
					return MakeError(ErrorCode::ValidationFailed, "/Settings/Gravity: {} is outside [-1000, 1000]", value);
				}
			}
		}
		for (int axis = 0; axis < 3; ++axis)
		{
			const float ambient = settings.AmbientColor[axis];
			if (ambient < 0.0f || ambient > 100.0f)
			{
				return MakeError(ErrorCode::ValidationFailed, "/Settings/AmbientColor: {} is outside [0, 100]", ambient);
			}
		}
		if (settings.FixedDeltaTime.has_value() &&
			(settings.FixedDeltaTime.value() < 1.0f / 240.0f || settings.FixedDeltaTime.value() > 1.0f / 20.0f))
		{
			return MakeError(
				ErrorCode::ValidationFailed, "/Settings/FixedDeltaTime: {} is outside [1/240, 1/20]", settings.FixedDeltaTime.value());
		}
		return {};
	}

	Result<void> SettingsFromJson(const Json::Document& document, SceneSettings& out)
	{
		if (!document.is_object())
		{
			return MakeError(ErrorCode::ValidationFailed, "/Settings: must be an object");
		}

		SceneSettings settings;
		if (const Json::Document* gravity = Json::FindMember(document, "Gravity"); gravity != nullptr)
		{
			const Result<glm::vec3> value = Json::ToVec3(*gravity, "/Settings/Gravity");
			if (!value)
			{
				return value.GetError();
			}
			settings.Gravity = value.GetValue();
		}
		if (const Json::Document* ambient = Json::FindMember(document, "AmbientColor"); ambient != nullptr)
		{
			const Result<glm::vec3> value = Json::ToVec3(*ambient, "/Settings/AmbientColor");
			if (!value)
			{
				return value.GetError();
			}
			settings.AmbientColor = value.GetValue();
		}
		if (const Json::Document* fixedDt = Json::FindMember(document, "FixedDeltaTime"); fixedDt != nullptr)
		{
			if (fixedDt->is_null())
			{
				// Section 5.1.2: null is the project's fixed rate, the same as absent.
				settings.FixedDeltaTime.reset();
			}
			else
			{
				const Result<float> value = Json::ToFloat(*fixedDt, "/Settings/FixedDeltaTime");
				if (!value)
				{
					return value.GetError();
				}
				settings.FixedDeltaTime = value.GetValue();
			}
		}

		// The ranges are one check for both directions, so a value this build reads
		// from a file is a value a caller could have written and the other way round.
		if (Result<void> checked = CheckSceneSettings(settings); !checked)
		{
			return checked.GetError();
		}
		out = settings;
		return {};
	}

	Json::Document SettingsToJson(const SceneSettings& settings)
	{
		Json::Document document = Json::Document::object();
		// Section 5.5.1: a key that is not there is a value at the default, so only
		// the overrides are written.
		if (settings.Gravity.has_value())
		{
			document["Gravity"] = Json::FromVec3(*settings.Gravity);
		}
		if (settings.AmbientColor != glm::vec3(0.0f, 0.0f, 0.0f))
		{
			document["AmbientColor"] = Json::FromVec3(settings.AmbientColor);
		}
		if (settings.FixedDeltaTime.has_value())
		{
			document["FixedDeltaTime"] = Json::FromFloat(settings.FixedDeltaTime.value());
		}
		return document;
	}
}
