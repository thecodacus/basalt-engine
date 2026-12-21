// 07-Physics.md section 7.3.3: turning collider components into Jolt shapes.
//
// The factory is the only place that knows a `BoxColliderComponent` becomes a
// `JPH::BoxShapeSettings`, and the only place that knows what the entity's
// world scale does to a dimension. Everything here is a free function over
// plain values, so a test can ask what a shape *is* without a scene, a body or
// a simulation.
//
// Jolt shapes are reference counted (`JPH::Ref<JPH::Shape>`, section 7.2's
// ownership list), so this header names a Jolt type. It stays inside
// `Physics/`, which is the folder Jolt is allowed into.

#pragma once

#include "Basalt/Asset/Mesh.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Scene/Components.h"
#include "glm/glm.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>

#include <string>
#include <string_view>
#include <vector>

namespace Basalt
{
	// One collider's contribution to a body's shape: the shape it built, or a
	// null ref when it could not be built at all (a mesh that resolved to
	// nothing, a Jolt shape that refused its own dimensions). The three material
	// numbers come from the collider the shape came from, because section 7.3.4
	// takes a body's friction, restitution and density from its *first* collider.
	struct ColliderShape
	{
		JPH::Ref<JPH::Shape> Shape;
		float Friction = 0.5f;
		float Restitution = 0.0f;
		float Density = 1000.0f;

		[[nodiscard]] bool HasShape() const { return Shape != nullptr; }
	};

	// Section 7.3.3's box row: `halfExtent = HalfExtents * s` and a convex
	// radius that shrinks with the smallest half-extent, so a thin box keeps a
	// radius it can actually have. Returned separately from the shape because
	// the dimensions are what a test can check without Jolt.
	struct BoxDimensions
	{
		glm::vec3 HalfExtents{ 0.0f };
		float ConvexRadius = 0.0f;
	};

	[[nodiscard]] BoxDimensions MakeBoxDimensions(const glm::vec3& halfExtents, const glm::vec3& worldScale);

	// The sphere row: the radius takes the largest axis scale, because a sphere
	// scaled non-uniformly is an ellipsoid Jolt cannot make and the larger axis
	// is the one that keeps the collider covering the mesh.
	[[nodiscard]] float MakeSphereRadius(float radius, const glm::vec3& worldScale);

	// The capsule row: the cylinder's half-height follows Y, the radius the
	// larger of X and Z. A zero half-height is a sphere (section 7.3.3).
	struct CapsuleDimensions
	{
		float HalfHeight = 0.0f;
		float Radius = 0.0f;
	};

	[[nodiscard]] CapsuleDimensions MakeCapsuleDimensions(float halfHeight, float radius, const glm::vec3& worldScale);

	// Section 7.3.3's four rows. `worldScale` is the entity's world scale,
	// component-wise and *signed*: every shape but the non-convex mesh takes its
	// absolute value, and a negative product mirrors the mesh instead.
	// `entityName` appears in the warnings and errors this folder logs.
	[[nodiscard]] ColliderShape BuildBoxColliderShape(
		const BoxColliderComponent& collider, const glm::vec3& worldScale, std::string_view entityName);
	[[nodiscard]] ColliderShape BuildSphereColliderShape(
		const SphereColliderComponent& collider, const glm::vec3& worldScale, std::string_view entityName);
	[[nodiscard]] ColliderShape BuildCapsuleColliderShape(
		const CapsuleColliderComponent& collider, const glm::vec3& worldScale, std::string_view entityName);

	// `mesh` is the resolved `MeshCollider.Mesh` or the entity's mesh component;
	// a null one means section 7.3.3's "no mesh" warning and no shape.
	// `bodyIsDynamic` selects the non-convex-mesh rule: a dynamic body cannot
	// simulate a triangle mesh, so a non-convex mesh on one is refused with an
	// error and built as a hull instead.
	[[nodiscard]] ColliderShape BuildMeshColliderShape(const MeshColliderComponent& collider, const Mesh* mesh, const glm::vec3& worldScale,
		bool bodyIsDynamic, std::string_view entityName);

	// The convex hull of section 7.3.3's algorithm, which the mesh rows share:
	// gather, deduplicate, stride-sample to 4096, then widen the hull tolerance
	// up to five times before giving up. A null ref means the caller falls back
	// to the bounding box (step 6), which `BuildMeshColliderShape` does.
	[[nodiscard]] JPH::Ref<JPH::Shape> BuildConvexHull(const std::vector<glm::vec3>& points, std::string_view entityName);

	// `Offset` wraps a shape in a `RotatedTranslatedShape` (section 7.3.3).
	[[nodiscard]] JPH::Ref<JPH::Shape> ApplyColliderOffset(
		const glm::vec3& offset, const glm::vec3& worldScale, const JPH::Ref<JPH::Shape>& shape, std::string_view entityName);

	// Several colliders on one entity become a static compound (section 7.3.3).
	// A single child is returned unwrapped, so a body with one collider does not
	// pay for a compound.
	[[nodiscard]] JPH::Ref<JPH::Shape> MakeCompoundShape(std::vector<JPH::Ref<JPH::Shape>> children, std::string_view entityName);
} // namespace Basalt
