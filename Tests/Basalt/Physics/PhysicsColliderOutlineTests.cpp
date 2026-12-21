// 07-Physics.md section 7.3.3 and section 7.5.1: the collider outlines the
// editor draws are the shapes physics builds, from the same factories. These
// cases hold the two to each other: a dimension an outline reports is the
// dimension the Jolt shape holds, the offset an outline reports is where the
// shape's centre of mass lands, a mesh outline is the hull's own wireframe, a
// degenerate mesh outline is section 7.3.3 step 6's box, and the character
// capsule is the one `PhysicsSystem::CreateCharacter` builds.

#include "Basalt/Asset/Mesh.h"
#include "Basalt/Physics/ColliderOutlines.h"
#include "Basalt/Physics/JoltUtils.h"
#include "Basalt/Physics/PhysicsShapes.h"
#include "Basalt/Physics/PhysicsSystem.h"
#include "Basalt/Scene/Components.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <doctest.h>
#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>
#include <vector>

using namespace Basalt;

namespace
{
	// Jolt's process globals, as in `PhysicsBodyTests.cpp`: a case that builds a
	// Jolt shape needs Jolt's allocator and type factory registered.
	class JoltGlobals
	{
	public:
		JoltGlobals() { Basalt::PhysicsSystem::InitializeGlobal(); }
		~JoltGlobals() { Basalt::PhysicsSystem::ShutdownGlobal(); }
		JoltGlobals(const JoltGlobals&) = delete;
		JoltGlobals& operator=(const JoltGlobals&) = delete;
	};

	// A tetrahedron: four points with volume, four triangles, six unique edges.
	Ref<Mesh> MakeTetrahedronMesh()
	{
		const std::vector<glm::vec3> positions{
			{ 0.0f, 0.0f, 0.0f },
            { 1.0f, 0.0f, 0.0f },
            { 0.5f, 1.0f, 0.0f },
            { 0.5f, 0.5f, 1.0f }
		};
		const std::vector<uint32_t> indices{ 0, 2, 1, 0, 3, 2, 1, 3, 0, 2, 3, 1 };
		auto mesh = CreateRef<Mesh>();
		mesh->SetData(positions, std::vector<VertexAttributes>{}, indices, {}, {});
		return mesh;
	}

	// Four coplanar points: no volume, so no hull, and section 7.3.3 step 6's
	// bounding box is all there is.
	Ref<Mesh> MakePlanarMesh()
	{
		const std::vector<glm::vec3> positions{
			{ 0.0f, 0.0f, 0.0f },
            { 1.0f, 0.0f, 0.0f },
            { 0.0f, 1.0f, 0.0f },
            { 1.0f, 1.0f, 0.0f }
		};
		const std::vector<uint32_t> indices{ 0, 2, 1, 0, 3, 2 };
		auto mesh = CreateRef<Mesh>();
		mesh->SetData(positions, std::vector<VertexAttributes>{}, indices, {}, {});
		return mesh;
	}

	// All four points in one place: the smallest thing there is.
	Ref<Mesh> MakePointMesh()
	{
		const std::vector<glm::vec3> positions{
			{ 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 0.0f }
		};
		auto mesh = CreateRef<Mesh>();
		mesh->SetData(positions, std::vector<VertexAttributes>{}, { 0, 1, 2, 0, 2, 3 }, {}, {});
		return mesh;
	}

	// Whether `point` lies within `epsilon` of one of `points`. The hull's own
	// vertex order is not the input's, so the set comparisons below go through
	// this rather than through an index.
	bool NearAny(const std::vector<glm::vec3>& points, const glm::vec3& point, float epsilon)
	{
		for (const glm::vec3& candidate : points)
			if (glm::length(candidate - point) < epsilon) return true;
		return false;
	}

	// The outline's segments as deduplicated index pairs.
	std::set<std::pair<uint32_t, uint32_t>> SegmentPairs(const ColliderOutline& outline)
	{
		std::set<std::pair<uint32_t, uint32_t>> pairs;
		for (size_t i = 0; i + 1 < outline.Segments.size(); i += 2)
			pairs.insert(std::minmax(outline.Segments[i], outline.Segments[i + 1]));
		return pairs;
	}
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Physics: collider outlines are the shapes physics builds")
	{
		JoltGlobals globals;

		// The scales a moved, rotated or scaled entity can hand physics: unit,
		// non-uniform, mirrored, and shrunk. Section 7.3.3's rules are checked
		// against each.
		const std::vector<glm::vec3> scales{ glm::vec3(1.0f), glm::vec3(2.0f, 3.0f, 0.5f), glm::vec3(-1.0f, 2.0f, 1.0f), glm::vec3(0.5f),
			glm::vec3(1.0f, -2.0f, 1.0f) };

		for (const glm::vec3& scale : scales)
		{
			const glm::vec3 absolute = glm::abs(scale);

			// The box: section 7.3.3's `halfExtent = HalfExtents * s`, with `s` the
			// absolute scale, and the offset scaled by the signed one.
			{
				BoxColliderComponent collider;
				collider.HalfExtents = glm::vec3(1.0f, 0.5f, 0.25f);
				collider.Offset = glm::vec3(0.5f, -0.25f, 1.0f);
				const ColliderOutline outline = MakeColliderOutline(collider, scale);
				CHECK(outline.Kind == ColliderOutlineKind::Box);
				CHECK(glm::length(outline.HalfExtents - collider.HalfExtents * absolute) < 1.0e-5f);
				CHECK(glm::length(outline.Centre - collider.Offset * scale) < 1.0e-5f);

				// The shape the factory builds holds exactly those half extents.
				BoxColliderComponent centred = collider;
				centred.Offset = glm::vec3(0.0f);
				const ColliderShape built = BuildBoxColliderShape(centred, scale, "outline test");
				REQUIRE(built.HasShape());
				const auto* joltBox = dynamic_cast<const JPH::BoxShape*>(built.Shape.GetPtr());
				REQUIRE(joltBox != nullptr);
				CHECK(glm::length(ToGlm(joltBox->GetHalfExtent()) - outline.HalfExtents) < 1.0e-5f);

				// And with the offset, the shape's centre of mass is where the
				// outline says the shape sits.
				const ColliderShape offsetBuilt = BuildBoxColliderShape(collider, scale, "outline test");
				REQUIRE(offsetBuilt.HasShape());
				const auto* rotated = dynamic_cast<const JPH::RotatedTranslatedShape*>(offsetBuilt.Shape.GetPtr());
				REQUIRE(rotated != nullptr);
				CHECK(glm::length(ToGlm(rotated->GetCenterOfMass()) - outline.Centre) < 1.0e-4f);
			}

			// The sphere: the radius takes the largest axis scale.
			{
				SphereColliderComponent collider;
				collider.Radius = 0.75f;
				const ColliderOutline outline = MakeColliderOutline(collider, scale);
				CHECK(outline.Kind == ColliderOutlineKind::Sphere);
				CHECK(glm::length(outline.Centre) < 1.0e-5f);
				const float expected = 0.75f * std::max({ absolute.x, absolute.y, absolute.z });
				CHECK(std::abs(outline.Radius - expected) < 1.0e-5f);

				const ColliderShape built = BuildSphereColliderShape(collider, scale, "outline test");
				REQUIRE(built.HasShape());
				const auto* joltSphere = dynamic_cast<const JPH::SphereShape*>(built.Shape.GetPtr());
				REQUIRE(joltSphere != nullptr);
				CHECK(std::abs(joltSphere->GetRadius() - outline.Radius) < 1.0e-5f);

				// The sphere's offset follows the box's signed-scale rule, and the
				// built shape's centre of mass sits where the outline says: a sphere
				// collider that is larger than or offset from its visual mesh draws
				// an outline that is too, and that is the collider, not a mistake.
				collider.Offset = glm::vec3(0.25f, 0.5f, -0.25f);
				const ColliderOutline offsetOutline = MakeColliderOutline(collider, scale);
				CHECK(offsetOutline.Kind == ColliderOutlineKind::Sphere);
				CHECK(glm::length(offsetOutline.Centre - collider.Offset * scale) < 1.0e-5f);

				const ColliderShape offsetBuilt = BuildSphereColliderShape(collider, scale, "outline test");
				REQUIRE(offsetBuilt.HasShape());
				const auto* rotated = dynamic_cast<const JPH::RotatedTranslatedShape*>(offsetBuilt.Shape.GetPtr());
				REQUIRE(rotated != nullptr);
				CHECK(glm::length(ToGlm(rotated->GetCenterOfMass()) - offsetOutline.Centre) < 1.0e-4f);
			}

			// The capsule: the cylinder's half-height follows Y, the radius the
			// larger of X and Z -- both absolute (section 7.3.3).
			{
				CapsuleColliderComponent collider;
				collider.HalfHeight = 1.0f;
				collider.Radius = 0.3f;
				const ColliderOutline outline = MakeColliderOutline(collider, scale);
				CHECK(outline.Kind == ColliderOutlineKind::Capsule);
				CHECK(std::abs(outline.HalfHeight - 1.0f * absolute.y) < 1.0e-5f);
				CHECK(std::abs(outline.Radius - 0.3f * std::max(absolute.x, absolute.z)) < 1.0e-5f);

				const ColliderShape built = BuildCapsuleColliderShape(collider, scale, "outline test");
				REQUIRE(built.HasShape());
				const auto* joltCapsule = dynamic_cast<const JPH::CapsuleShape*>(built.Shape.GetPtr());
				REQUIRE(joltCapsule != nullptr);
				CHECK(std::abs(joltCapsule->GetHalfHeightOfCylinder() - outline.HalfHeight) < 1.0e-5f);
				CHECK(std::abs(joltCapsule->GetRadius() - outline.Radius) < 1.0e-5f);

				// A capsule with no cylinder is a sphere, in the outline and in the
				// shape alike (section 7.3.3).
				collider.HalfHeight = 0.0f;
				const ColliderOutline flat = MakeColliderOutline(collider, scale);
				CHECK(flat.Kind == ColliderOutlineKind::Sphere);
				CHECK(std::abs(flat.Radius - outline.Radius) < 1.0e-5f);
				const ColliderShape flatBuilt = BuildCapsuleColliderShape(collider, scale, "outline test");
				REQUIRE(flatBuilt.HasShape());
				CHECK(dynamic_cast<const JPH::SphereShape*>(flatBuilt.Shape.GetPtr()) != nullptr);
			}
		}

		// The character: section 7.5.1's capsule, centred on the entity's origin
		// and built without the entity's scale.
		{
			CharacterControllerComponent character;
			character.Height = 1.8f;
			character.Radius = 0.3f;
			const ColliderOutline outline = MakeCharacterOutline(character);
			CHECK(outline.Kind == ColliderOutlineKind::Capsule);
			CHECK(std::abs(outline.HalfHeight - 0.6f) < 1.0e-5f);
			CHECK(std::abs(outline.Radius - 0.3f) < 1.0e-5f);
			CHECK(glm::length(outline.Centre) < 1.0e-5f);

			// A height below the diameter is raised to it, and exactly two radii
			// is a sphere.
			character.Height = 0.5f;
			CHECK(MakeCharacterOutline(character).Kind == ColliderOutlineKind::Sphere);
			character.Height = 0.6f; // exactly two radii of 0.3
			const ColliderOutline exact = MakeCharacterOutline(character);
			CHECK(exact.Kind == ColliderOutlineKind::Sphere);
			CHECK(std::abs(exact.HalfHeight) < 1.0e-5f);

			// The dimensions are the ones the shared factory gives, which is the
			// one `CreateCharacter` builds from.
			const CharacterCapsuleDimensions dimensions = MakeCharacterCapsule(1.8f, 0.3f);
			CHECK(std::abs(dimensions.HalfHeight - 0.6f) < 1.0e-5f);
			CHECK(std::abs(MakeCharacterCapsule(0.5f, 0.4f).HalfHeight) < 1.0e-5f);
		}
	}

	TEST_CASE("Physics: a mesh collider outline is the hull's own wireframe")
	{
		JoltGlobals globals;

		const Ref<Mesh> mesh = MakeTetrahedronMesh();
		const glm::vec3 scale{ 2.0f, 1.0f, 1.0f };
		// The scaled tetrahedron's own four points.
		const std::vector<glm::vec3> expected{
			{ 0.0f, 0.0f, 0.0f },
            { 2.0f, 0.0f, 0.0f },
            { 1.0f, 1.0f, 0.0f },
            { 1.0f, 0.5f, 1.0f }
		};

		MeshColliderComponent collider;
		collider.Convex = true;

		const ColliderOutline outline = MakeMeshColliderOutline(collider, mesh.get(), scale, false);
		CHECK(outline.Kind == ColliderOutlineKind::Lines);
		CHECK(outline.Points.size() == expected.size());
		for (const glm::vec3& point : expected)
			CHECK(NearAny(outline.Points, point, 1.0e-3f));
		for (const glm::vec3& point : outline.Points)
			CHECK(NearAny(expected, point, 1.0e-3f));

		// The hull's six edges, each once: a tetrahedron has every pair of its
		// four points as an edge, and nothing else.
		const std::set<std::pair<uint32_t, uint32_t>> pairs = SegmentPairs(outline);
		CHECK(pairs.size() == 6u);
		for (uint32_t a = 0; a < 4u; ++a)
			for (uint32_t b = a + 1u; b < 4u; ++b)
				CHECK(pairs.count({ a, b }) == 1u);
		std::set<uint32_t> used;
		for (const uint32_t index : outline.Segments)
			used.insert(index);
		CHECK(used.size() == 4u);

		// The hull the shape factory builds holds exactly these points: the outline
		// is extracted from the shape physics builds, not from a second description
		// of the mesh.
		const MeshColliderGeometry geometry = MakeMeshColliderGeometry(*mesh, scale);
		const JPH::Ref<JPH::Shape> hull = BuildConvexHull(geometry.Vertices, "outline test");
		REQUIRE(hull != nullptr);
		const auto& convex = static_cast<const JPH::ConvexHullShape&>(*hull);
		const JPH::Vec3 centreOfMass = convex.GetCenterOfMass();
		std::vector<glm::vec3> shapePoints;
		for (uint32_t i = 0; i < convex.GetNumPoints(); ++i)
			shapePoints.push_back(ToGlm(convex.GetPoint(i) + centreOfMass));
		CHECK(shapePoints.size() == outline.Points.size());
		for (const glm::vec3& point : shapePoints)
			CHECK(NearAny(outline.Points, point, 1.0e-3f));

		// A non-convex mesh on a static body is the triangle mesh's own edges --
		// for a tetrahedron the same six, because its hull is itself.
		collider.Convex = false;
		const ColliderOutline triangles = MakeMeshColliderOutline(collider, mesh.get(), scale, false);
		CHECK(triangles.Kind == ColliderOutlineKind::Lines);
		CHECK(triangles.Points.size() == expected.size());
		CHECK(SegmentPairs(triangles) == pairs);

		// A dynamic body cannot simulate a triangle mesh, so a non-convex mesh on
		// one is built as a hull (section 7.3.3) -- and outlined as one.
		const ColliderOutline dynamic = MakeMeshColliderOutline(collider, mesh.get(), scale, true);
		CHECK(dynamic.Kind == ColliderOutlineKind::Lines);
		CHECK(dynamic.Points.size() == expected.size());
		CHECK(SegmentPairs(dynamic) == pairs);

		// No mesh means no outline: section 7.3.3's warning belongs to the shape
		// factory, and the gizmo draws nothing.
		const ColliderOutline none = MakeMeshColliderOutline(collider, nullptr, scale, false);
		CHECK(none.Kind == ColliderOutlineKind::None);
	}

	TEST_CASE("Physics: a degenerate mesh collider outline is the bounding box")
	{
		JoltGlobals globals;

		MeshColliderComponent collider;
		collider.Convex = true;

		// A planar mesh still builds a hull -- Jolt accepts coplanar points -- so
		// the outline is that hull's wireframe. What matters is that the outline
		// is the shape's own points, however many planes the flat hull has.
		const Ref<Mesh> planarMesh = MakePlanarMesh();
		const ColliderOutline planar = MakeMeshColliderOutline(collider, planarMesh.get(), glm::vec3(2.0f), false);
		CHECK(planar.Kind == ColliderOutlineKind::Lines);
		const MeshColliderGeometry planarGeometry = MakeMeshColliderGeometry(*planarMesh, glm::vec3(2.0f));
		const JPH::Ref<JPH::Shape> planarHull = BuildConvexHull(planarGeometry.Vertices, "outline test");
		REQUIRE(planarHull != nullptr);
		CHECK(planar.Points.size() == static_cast<const JPH::ConvexHullShape&>(*planarHull).GetNumPoints());

		// Points all in one place have no hull at all, and section 7.3.3 step 6's
		// bounding box is the shape: (max - min) * 0.5 floored to a millimetre.
		const ColliderOutline point = MakeMeshColliderOutline(collider, MakePointMesh().get(), glm::vec3(1.0f), false);
		CHECK(point.Kind == ColliderOutlineKind::Box);
		CHECK(glm::length(point.HalfExtents - glm::vec3(0.001f)) < 1.0e-5f);
	}

	TEST_CASE("Physics: mesh collider geometry is the shape's own vertices")
	{
		// The positions take the signed world scale, and a triangle with an index
		// outside the position list is skipped rather than trusted (section 7.3.3).
		auto mesh = CreateRef<Mesh>();
		mesh->SetData(
			{
				{ 0.0f, 0.0f, 0.0f },
                { 1.0f, 0.0f, 0.0f },
                { 0.0f, 1.0f, 0.0f }
        },
			std::vector<VertexAttributes>{}, { 0, 1, 2, 0, 1, 9 }, {}, {});

		const MeshColliderGeometry geometry = MakeMeshColliderGeometry(*mesh, glm::vec3(-1.0f, 2.0f, 1.0f));
		CHECK(geometry.Vertices.size() == 3u);
		CHECK(glm::length(geometry.Vertices[0]) < 1.0e-5f);
		CHECK(glm::length(geometry.Vertices[1] - glm::vec3(-1.0f, 0.0f, 0.0f)) < 1.0e-5f);
		CHECK(glm::length(geometry.Vertices[2] - glm::vec3(0.0f, 2.0f, 0.0f)) < 1.0e-5f);
		CHECK(geometry.Triangles.size() == 3u);
		CHECK(geometry.Triangles[0] == 0u);
		CHECK(geometry.Triangles[1] == 1u);
		CHECK(geometry.Triangles[2] == 2u);
	}
}
