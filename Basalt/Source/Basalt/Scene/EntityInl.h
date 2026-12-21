// The templated member functions of Entity, docs/design/05-ECS-Scene.md
// section 5.1.1. Their bodies reach into the scene's registry, so Scene
// must be complete here; Scene.h includes this file after the Scene class
// definition. Include Scene.h, not Entity.h, to use them.

#pragma once

#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Entity.h"

#include <utility> // std::forward in AddComponent and GetOrAddComponent

namespace Basalt
{
	template<typename T, typename... Args>
	T& Entity::AddComponent(Args&&... args)
	{
		BS_CORE_ASSERT(IsValid(), "AddComponent on an invalid entity");
		// The dependent template call is hoisted out of the assert condition:
		// bugprone-assert-side-effect treats it as a side effect, and the
		// hoisted call keeps the check running in release builds, where the
		// assert itself is not evaluated. Dist has no asserts, so the query is
		// not made at all rather than made and thrown away.
#if defined(BS_ENABLE_ASSERTS)
		const bool absent = !HasComponent<T>();
		BS_CORE_ASSERT(absent, "component already present on the entity");
#endif
		T& component = m_Scene->m_Registry.emplace<T>(m_Handle, std::forward<Args>(args)...);
		// Section 5.7.1: the runtime-state hook runs once the component exists, so it
		// reads the added component rather than a stale one. The gate -- only while
		// the scene is Running or Paused, and never while a subtree deserializes --
		// lives in Scene::HandleComponentAdded. Find<T> answers nullptr for a type the
		// registry does not hold, and such a component has no runtime hook to run.
		// The hook never adds or removes a component, so `component` stays valid.
		if (const ComponentDescriptor* descriptor = ComponentRegistry::Find<T>())
		{
			m_Scene->HandleComponentAdded(*descriptor, *this);
		}
		return component;
	}

	template<typename T, typename... Args>
	T& Entity::GetOrAddComponent(Args&&... args)
	{
		if (HasComponent<T>())
		{
			return GetComponent<T>();
		}
		return AddComponent<T>(std::forward<Args>(args)...);
	}

	template<typename T>
	T& Entity::GetComponent()
	{
		BS_CORE_ASSERT(IsValid(), "GetComponent on an invalid entity");
		// Hoisted out of the assert condition; see AddComponent.
#if defined(BS_ENABLE_ASSERTS)
		const bool present = m_Scene->m_Registry.all_of<T>(m_Handle);
		BS_CORE_ASSERT(present, "entity does not have the component");
#endif
		return m_Scene->m_Registry.get<T>(m_Handle);
	}

	template<typename T>
	T& Entity::GetComponent() const
	{
		BS_CORE_ASSERT(IsValid(), "GetComponent on an invalid entity");
		// Hoisted out of the assert condition; see AddComponent.
#if defined(BS_ENABLE_ASSERTS)
		const bool present = m_Scene->m_Registry.all_of<T>(m_Handle);
		BS_CORE_ASSERT(present, "entity does not have the component");
#endif
		// The constness of the handle does not make the component data const
		// (section 5.1.1 lists GetComponent as const and non-const with the
		// same return type), so the mutable reference is returned as is.
		return m_Scene->m_Registry.get<T>(m_Handle);
	}

	template<typename T>
	T* Entity::TryGetComponent()
	{
		BS_CORE_ASSERT(IsValid(), "TryGetComponent on an invalid entity");
		return m_Scene->m_Registry.try_get<T>(m_Handle);
	}

	template<typename T>
	T* Entity::TryGetComponent() const
	{
		BS_CORE_ASSERT(IsValid(), "TryGetComponent on an invalid entity");
		return m_Scene->m_Registry.try_get<T>(m_Handle);
	}

	template<typename T>
	bool Entity::HasComponent() const
	{
		BS_CORE_ASSERT(IsValid(), "HasComponent on an invalid entity");
		return m_Scene->m_Registry.all_of<T>(m_Handle);
	}

	template<typename T>
	void Entity::RemoveComponent()
	{
		BS_CORE_ASSERT(IsValid(), "RemoveComponent on an invalid entity");
		// Hoisted out of the assert conditions; see AddComponent.
#if defined(BS_ENABLE_ASSERTS)
		const bool present = HasComponent<T>();
		const bool removable = IsComponentRemovable<T>();
		BS_CORE_ASSERT(present, "entity does not have the component");
		BS_CORE_ASSERT(removable, "the component cannot be removed (section 5.1.1)");
#endif
		m_Scene->m_Registry.remove<T>(m_Handle);
		// Section 5.7.1: the hook runs after the component is gone, so the physics
		// branch's "other colliders remain" query sees the post-removal state. The
		// gate lives in Scene::HandleComponentRemoved, like OnAdded. Find<T> skips a
		// component the registry does not hold; it has no runtime hook to run.
		if (const ComponentDescriptor* descriptor = ComponentRegistry::Find<T>())
		{
			m_Scene->HandleComponentRemoved(*descriptor, *this);
		}
	}
}
