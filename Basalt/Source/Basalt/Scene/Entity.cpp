// Entity, docs/design/05-ECS-Scene.md section 5.1.1. The templated
// component access lives in Entity.h; this file holds the rest.

#include "Basalt/Scene/Entity.h"

#include "Basalt/Scene/NameRules.h"
#include "Basalt/Scene/Scene.h"

namespace Basalt
{
	namespace
	{
		// Returned by Entity::GetTag when the entity has no TagComponent
		// (section 5.1.1: empty if there is no TagComponent). Namespace-scope
		// constants are PascalCase without a prefix (14-CodeStyle.md).
		const std::string EmptyTag;
	}

	bool Entity::IsValid() const
	{
		return m_Scene != nullptr && m_Scene->m_Registry.valid(m_Handle) && !m_Scene->m_Registry.all_of<PendingDestroyTag>(m_Handle);
	}

	UUID Entity::GetUUID() const
	{
		if (m_Scene == nullptr || !m_Scene->m_Registry.valid(m_Handle))
		{
			return UUID::Invalid();
		}
		return m_Scene->m_Registry.get<IDComponent>(m_Handle).ID;
	}

	const std::string& Entity::GetName() const
	{
		BS_CORE_ASSERT(IsValid(), "GetName on an invalid entity");
		return m_Scene->m_Registry.get<NameComponent>(m_Handle).Name;
	}

	void Entity::SetName(std::string_view name)
	{
		BS_CORE_ASSERT(IsValid(), "SetName on an invalid entity");
		m_Scene->m_Registry.get<NameComponent>(m_Handle).Name = SanitizeName(name);
	}

	const std::string& Entity::GetTag() const
	{
		if (!HasComponent<TagComponent>())
		{
			return EmptyTag;
		}
		return GetComponent<TagComponent>().Tag;
	}

	bool Entity::IsActiveSelf() const
	{
		return !HasComponent<InactiveTag>();
	}

	bool Entity::IsActive()
	{
		if (!IsActiveSelf())
		{
			return false;
		}
		Entity ancestor = GetParent();
		while (ancestor.IsValid())
		{
			if (!ancestor.IsActiveSelf())
			{
				return false;
			}
			ancestor = ancestor.GetParent();
		}
		return true;
	}

	void Entity::SetActive(bool active)
	{
		BS_CORE_ASSERT(IsValid(), "SetActive on an invalid entity");
		if (active)
		{
			if (m_Scene->m_Registry.all_of<InactiveTag>(m_Handle))
			{
				m_Scene->m_Registry.remove<InactiveTag>(m_Handle);
			}
		}
		else
		{
			m_Scene->m_Registry.emplace_or_replace<InactiveTag>(m_Handle);
		}

		// Section 5.7.3's runtime activation flow, and 09-Scripting.md section
		// 9.3.6: the effective state of this entity and of every descendant that
		// changed with it, in pre-order. Each instance is told the state it now
		// has and answers only when that state differs from its own, so an entity
		// under an ancestor that was already inactive gets nothing.
		m_Scene->NotifyActiveChanged(*this);
	}

	Entity Entity::GetParent()
	{
		BS_CORE_ASSERT(IsValid(), "GetParent on an invalid entity");
		UUID parentUuid = m_Scene->m_Registry.get<RelationshipComponent>(m_Handle).Parent;
		if (!parentUuid.IsValid())
		{
			return Entity(); // roots have an invalid parent (section 5.1.1)
		}
		return m_Scene->FindEntityByUUID(parentUuid);
	}

	std::vector<Entity> Entity::GetChildren()
	{
		BS_CORE_ASSERT(IsValid(), "GetChildren on an invalid entity");
		const std::vector<UUID>& children = m_Scene->m_Registry.get<RelationshipComponent>(m_Handle).Children;
		std::vector<Entity> result;
		result.reserve(children.size());
		for (UUID childUuid : children)
		{
			result.push_back(m_Scene->FindEntityByUUID(childUuid)); // in child order
		}
		return result;
	}
}
