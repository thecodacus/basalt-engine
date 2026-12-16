// Entity, docs/design/05-ECS-Scene.md section 5.1.1.
//
// A value handle: an EnTT entity id plus a non-owning Scene*. A
// default-constructed Entity is invalid; two entities are equal when both
// the id and the scene pointer are equal.
//
// Lifetime and threading: Entity is valid only while its Scene is alive.
// It must not be stored across frames in C++ systems: store the UUID and
// resolve it with Scene::FindEntityByUUID. All Entity and Scene operations
// are main-thread only. Calling any operation other than IsValid and
// GetUUID on an invalid entity is a programming error (assert); scripting
// and RPC check IsValid() first and report errors instead.
//
// The templated member functions are defined in EntityInl.h, which Scene.h
// includes once Scene is complete: their bodies reach into the scene's
// registry, and Scene.h cannot be included here (it needs the complete
// Entity for its own default arguments).

#pragma once

#include "Basalt/Core/Assert.h"
#include "Basalt/Scene/Components.h"

#include <entt/entt.hpp>

#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace Basalt
{
	class Scene;

	// The components that must not be removed through Entity::RemoveComponent
	// (section 5.1.1): every entity always has ID, Name, Transform,
	// Relationship and WorldTransform; InactiveTag changes only through
	// SetActive, and PendingDestroyTag is Scene-internal.
	template<typename T>
	constexpr bool IsComponentRemovable()
	{
		return !std::is_same_v<T, IDComponent> && !std::is_same_v<T, NameComponent> && !std::is_same_v<T, TransformComponent> &&
			!std::is_same_v<T, RelationshipComponent> && !std::is_same_v<T, WorldTransformComponent> && !std::is_same_v<T, InactiveTag> &&
			!std::is_same_v<T, PendingDestroyTag>;
	}

	class Entity
	{
	public:
		// An invalid entity (section 5.1.1).
		Entity() = default;

		bool operator==(const Entity& other) const { return m_Handle == other.m_Handle && m_Scene == other.m_Scene; }
		bool operator!=(const Entity& other) const { return !(*this == other); }

		// True when the scene pointer is non-null, the registry still holds
		// the id and the entity has no PendingDestroyTag (section 5.1.1).
		bool IsValid() const;

		// The one operation section 5.1.1 exempts from the invalid-entity
		// assert: an id the registry no longer holds reads as Invalid(), so
		// destroy logs can still name the entity (section 5.7.2).
		UUID GetUUID() const;

		const std::string& GetName() const;

		// Applies the Name rules of section 5.2.2.
		void SetName(std::string_view name);

		// Empty when the entity has no TagComponent (section 5.1.1).
		const std::string& GetTag() const;

		// Asserts the component is absent, then constructs it from args
		// (section 5.1.1).
		template<typename T, typename... Args>
		T& AddComponent(Args&&... args);

		// Returns the existing component, or adds one as AddComponent does
		// (section 5.1.1).
		template<typename T, typename... Args>
		T& GetOrAddComponent(Args&&... args);

		// Asserts present. The reference is valid only until the next add or
		// remove of any component in this scene (section 5.1.1).
		template<typename T>
		T& GetComponent();
		template<typename T>
		T& GetComponent() const;

		// Null if absent; same lifetime rule as GetComponent (section 5.1.1).
		template<typename T>
		T* TryGetComponent();
		template<typename T>
		T* TryGetComponent() const;

		template<typename T>
		bool HasComponent() const;

		// Asserts present and removable (section 5.1.1).
		template<typename T>
		void RemoveComponent();

		// No InactiveTag on this entity (section 5.1.1).
		bool IsActiveSelf() const;

		// IsActiveSelf on this entity and on every ancestor (section 5.1.1).
		bool IsActive();

		// Adds or removes InactiveTag (section 5.7.3).
		// NOTE (M11-M13): section 5.7.3 also walks the subtree in pre-order and
		// notifies scripts, physics and audio of every entity whose effective
		// activity changed; those three do not exist yet, so the tag is all
		// there is to record. The scene state machine that tells Edit from a
		// run arrived with M3.8.
		void SetActive(bool active);

		// Invalid for roots (section 5.1.1).
		Entity GetParent();

		// In child order (section 5.1.1).
		std::vector<Entity> GetChildren();

		// NOTE (M9/M11/M12): the Entity-side reparent and transform helpers of
		// section 5.1.1 -- SetParent (forwarding to Scene::SetParent), the world
		// getters (GetWorldTransform, GetWorldPosition, GetWorldRotation,
		// GetWorldScale) and the setters that route writes through
		// Scene::NotifyTransformChanged (section 5.3.5) -- are not exercised by
		// the M3.3 hierarchy tests, which drive Scene::SetParent,
		// Scene::GetWorldTransform and TransformSystem::Update directly. They
		// land with the editor, scripting and physics milestones that first
		// consume them, each covered by its own tests.

		Scene* GetScene() const { return m_Scene; }
		entt::entity GetHandle() const { return m_Handle; }

	private:
		friend class Scene;

		Entity(entt::entity handle, Scene* scene) : m_Handle(handle), m_Scene(scene) {}

		entt::entity m_Handle = entt::null;
		Scene* m_Scene = nullptr;
	};
}
