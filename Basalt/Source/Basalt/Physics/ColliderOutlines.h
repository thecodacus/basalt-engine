// 07-Physics.md section 7.3.3 and section 7.5.1: the wireframe outline of the
// shape physics builds for a collider.
//
// The editor draws these outlines, and it draws them from the shape physics
// builds rather than from a second description of the same collider: every
// dimension here comes from the very factory `PhysicsSystem::BuildBody` calls
// (section 7.3.3), a mesh outline is extracted from the Jolt shape itself, and
// the character capsule is the one `CreateCharacter` builds. The outline and
// the body therefore cannot disagree.
//
// This header stays Jolt-free -- the editor includes it, and Jolt is private to
// `Physics/` (deviation X716) -- so everything it returns is plain data in the
// *body frame*: the entity's world scale is already baked in the way physics
// bakes it into the shape, and the caller applies only the body's translation
// and rotation. `Centre` is the body-frame centre of a primitive (the
// collider's `Offset` scaled the way section 7.3.3 scales it), and the caller
// places the shape at `translation + rotation * Centre`.

#pragma once

#include "Basalt/Asset/Mesh.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Scene/Components.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace Basalt
{
	enum class ColliderOutlineKind
	{
		None,
		Box,
		Sphere,
		Capsule,
		Lines
	};

	struct ColliderOutline
	{
		ColliderOutlineKind Kind = ColliderOutlineKind::None;

		// The body-frame centre of a primitive: the collider's `Offset` scaled by
		// the entity's signed world scale (section 7.3.3's offset rule). The caller
		// places the shape at `translation + rotation * Centre`. Zero for a mesh
		// collider, which carries no `Offset`, and for a character, which section
		// 7.5.1 centres on the entity's origin.
		glm::vec3 Centre{ 0.0f };

		// `Kind::Box`.
		glm::vec3 HalfExtents{ 0.0f };

		// `Kind::Sphere` and `Kind::Capsule`.
		float Radius = 0.0f;

		// `Kind::Capsule`: the cylinder's half-height. Zero is a sphere, the shape
		// section 7.3.3 builds for a capsule with no cylinder.
		float HalfHeight = 0.0f;

		// `Kind::Lines`: the shape's own vertices and its line segments (pairs of
		// indices into `Points`), in the body frame with the entity's scale already
		// applied. A mesh collider's outline is the triangle mesh's edges; a convex
		// one is the hull's face loops.
		std::vector<glm::vec3> Points;
		std::vector<uint32_t> Segments;
	};

	// The mesh's positions and triangles with physics' scaling applied (section
	// 7.3.3): the positions by the *signed* world scale, and every triangle whose
	// indices are all in range. `BuildMeshColliderShape` builds its shapes from
	// exactly this, and so does the mesh collider outline, so the two cannot
	// disagree about which vertices exist.
	struct MeshColliderGeometry
	{
		std::vector<glm::vec3> Vertices;
		std::vector<uint32_t> Triangles; // index triples into Vertices
	};

	[[nodiscard]] MeshColliderGeometry MakeMeshColliderGeometry(const Mesh& mesh, const glm::vec3& worldScale);

	// The three primitives: the same dimension factories section 7.3.3's rows use
	// (`MakeBoxDimensions`, `MakeSphereRadius`, `MakeCapsuleDimensions`), plus the
	// collider's offset scaled the way `ApplyColliderOffset` scales it.
	[[nodiscard]] ColliderOutline MakeColliderOutline(const BoxColliderComponent& collider, const glm::vec3& worldScale);
	[[nodiscard]] ColliderOutline MakeColliderOutline(const SphereColliderComponent& collider, const glm::vec3& worldScale);
	[[nodiscard]] ColliderOutline MakeColliderOutline(const CapsuleColliderComponent& collider, const glm::vec3& worldScale);

	// A mesh collider's outline: it builds the same shape physics would -- a convex
	// hull when `collider.Convex` or the body is dynamic, the triangle mesh
	// otherwise (section 7.3.3) -- and returns that shape's wireframe. `mesh` is
	// the resolved `MeshCollider.Mesh` or the entity's mesh component; null means
	// section 7.3.3's "no mesh" case and `Kind::None`. `bodyIsDynamic` selects the
	// hull rule. This never logs: the editor calls it every frame, and the warnings
	// section 7.3.3 asks for belong to the shape factory, not to the outline.
	[[nodiscard]] ColliderOutline MakeMeshColliderOutline(
		const MeshColliderComponent& collider, const Mesh* mesh, const glm::vec3& worldScale, bool bodyIsDynamic);

	// Section 7.5.1 step 2's character capsule, the dimensions
	// `PhysicsSystem::CreateCharacter` builds and the editor's outline draws: a
	// height below the diameter is raised to it, the cylinder's half-height is the
	// height less the two caps, and zero or less is a sphere. This never warns --
	// the editor calls it every frame -- and character creation warns once itself.
	struct CharacterCapsuleDimensions
	{
		float HalfHeight = 0.0f;
		float Radius = 0.0f;
	};

	[[nodiscard]] CharacterCapsuleDimensions MakeCharacterCapsule(float height, float radius);

	// The character's outline: centred on the entity's origin (`Centre` is zero)
	// and built without the entity's scale, exactly as section 7.5.1 builds the
	// character. The caller places it at the entity's translation and rotation.
	[[nodiscard]] ColliderOutline MakeCharacterOutline(const CharacterControllerComponent& controller);
} // namespace Basalt
