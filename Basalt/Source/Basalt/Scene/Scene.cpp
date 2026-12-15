// Scene, docs/design/05-ECS-Scene.md section 5.1.2.

#include "Basalt/Scene/Scene.h"

#include "Basalt/Core/Assert.h"
#include "Basalt/Scene/NameRules.h"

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
