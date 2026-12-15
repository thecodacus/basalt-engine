// Components, docs/design/05-ECS-Scene.md section 5.2.
//
// Plain structs with PascalCase public fields and default member
// initialisers; the data members are exactly the fields of the section
// 5.2 tables, in table order. In Lua, in RPC and in files the names drop
// the "Component" suffix.
//
// This file holds the components every entity always has (section 5.2.1:
// ID, Name, Transform, Relationship and WorldTransform, added by
// CreateEntity) plus the two tags and TagComponent. The remaining
// components of section 5.2.1, the reflection registration of section
// 5.2.7 and the test values arrive with the component registration work.

#pragma once

#include "Basalt/Core/UUID.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Basalt
{
	// The entity header (section 5.2.1). ID is assigned by Scene::CreateEntity
	// and is never written by user code; CreationIndex comes from the scene's
	// counter at creation, is never serialized and defines the deterministic
	// iteration order (sections 5.2.2, 5.8.2).
	struct IDComponent
	{
		UUID ID;                    // random on creation (section 5.2.2: never 0, never reserved)
		uint64_t CreationIndex = 0; // assigned from the scene counter; never serialized
	};

	// The entity name. The validation rules of section 5.2.2 (trim, '/' to
	// '_', 256-byte truncation, empty falls back to "Entity") are applied by
	// SanitizeName on every write. Names need not be unique.
	struct NameComponent
	{
		std::string Name = "Entity";
	};

	// The optional tag; empty means no tag. Tag validation (64 bytes, the same
	// trimming as Name) is part of the reflection metadata (section 5.2.2).
	struct TagComponent
	{
		std::string Tag;
	};

	// The local transform, relative to the parent (section 5.2.2).
	struct TransformComponent
	{
		glm::vec3 Translation{ 0.0f, 0.0f, 0.0f }; // metres
		// glm's quaternion constructor takes (w, x, y, z); these are the
		// identity rotation. JSON order is [x, y, z, w] = [0, 0, 0, 1].
		glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
		glm::vec3 Scale{ 1.0f, 1.0f, 1.0f };
		// NOTE (M3.3): GetLocalMatrix (T x R x S), GetEulerDegrees and
		// SetEulerDegrees (sections 5.2.2, 5.3.1) arrive with the transform
		// system.
	};

	// The hierarchy link (section 5.2.2). Serialized only as the header field
	// "Parent"; Children is rebuilt from the file order on load.
	struct RelationshipComponent
	{
		UUID Parent = UUID::Invalid(); // 0 = root
		std::vector<UUID> Children;    // child order
	};

	// Marks the entity inactive (section 5.7.3). Changes only through
	// Entity::SetActive.
	struct InactiveTag
	{
	};

	// The cached world matrix (section 5.2.2: not serialized, runtime cache).
	// Written by TransformSystem::Update (section 5.3.4).
	struct WorldTransformComponent
	{
		glm::mat4 Matrix{ 1.0f }; // identity; glm's mat4 needs the explicit initializer
	};

	// Marks an entity whose destruction is queued (section 5.7.2); a plain
	// EnTT tag used only by Scene, never registered and never serialized
	// (section 5.2.1).
	struct PendingDestroyTag
	{
	};
}
