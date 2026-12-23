// 07-Physics.md section 7.3.3's shape table, section 7.3.1's eligibility, the
// non-convex-mesh rule and section 7.3.2 step 6's hull fallback, which is what
// M12.2's four named cases ask for: `Physics: shape dimensions`,
// `Physics: collider without rigidbody is static`,
// `Physics: non convex mesh on dynamic body is rejected` and
// `Physics: hull fallback`.
//
// The first two cases need a scene and a `PhysicsSystem`; the third is answered
// by the shape factory itself, because what it returns is what a body would be
// built from.

#include "Basalt/Asset/Mesh.h"
#include "Basalt/Core/Math.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Physics/JoltUtils.h"
#include "Basalt/Physics/PhysicsShapes.h"
#include "Basalt/Physics/PhysicsSystem.h"
#include "Basalt/Scene/Scene.h"
#include "Common/TestEnvironment.h"

// Jolt's shape classes, to say what the factory actually built rather than
// trusting it.
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/MotionType.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <doctest.h>

#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace
{
	// Jolt's process globals, as in `PhysicsSystemTests.cpp`: a case that builds
	// a `PhysicsSystem` needs Jolt's allocator and type factory registered.
	class JoltGlobals
	{
	public:
		JoltGlobals() { Basalt::PhysicsSystem::InitializeGlobal(); }
		~JoltGlobals() { Basalt::PhysicsSystem::ShutdownGlobal(); }
		JoltGlobals(const JoltGlobals&) = delete;
		JoltGlobals& operator=(const JoltGlobals&) = delete;
	};

	// A unit cube mesh, which is the smallest thing a mesh collider can be built
	// from: eight corners and twelve triangles.
	Basalt::Ref<Basalt::Mesh> MakeCubeMesh()
	{
		const std::vector<glm::vec3> positions{
			{ -0.5f, -0.5f, -0.5f },
            { 0.5f,  -0.5f, -0.5f },
            { 0.5f,  0.5f,  -0.5f },
            { -0.5f, 0.5f,  -0.5f },
            { -0.5f, -0.5f, 0.5f  },
			{ 0.5f,  -0.5f, 0.5f  },
            { 0.5f,  0.5f,  0.5f  },
            { -0.5f, 0.5f,  0.5f  }
		};
		const std::vector<uint32_t> indices{ 0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 1, 5, 0, 5, 4, 1, 2, 6, 1, 6, 5, 2, 3, 7, 2, 7, 6, 3, 0,
			4, 3, 4, 7 };
		auto mesh = Basalt::CreateRef<Basalt::Mesh>();
		mesh->SetData(positions, std::vector<Basalt::VertexAttributes>{}, indices, {}, {});
		return mesh;
	}

	// A mesh collapsed to a single point. It has no volume, so no convex hull can
	// be built from it and section 7.3.3 step 6's bounding box is all there is.
	Basalt::Ref<Basalt::Mesh> MakeDegenerateMesh()
	{
		const std::vector<glm::vec3> positions{
			{ 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 0.0f }
		};
		auto mesh = Basalt::CreateRef<Basalt::Mesh>();
		mesh->SetData(positions, std::vector<Basalt::VertexAttributes>{}, { 0, 1, 2, 0, 2, 3 }, {}, {});
		return mesh;
	}

	// Points on a line. No simplex built from them has a volume, so no hull can
	// be built, but they do span a metre of X -- which makes this a better test
	// of the fallback than a mesh collapsed to a single point: the bounding box
	// has to enclose something, and the two axes the mesh has no extent along
	// have to be floored rather than left at zero.
	Basalt::Ref<Basalt::Mesh> MakeCollinearMesh()
	{
		const std::vector<glm::vec3> positions{
			{ -0.5f, 0.0f, 0.0f },
            { -0.1f, 0.0f, 0.0f },
            { 0.2f,  0.0f, 0.0f },
            { 0.5f,  0.0f, 0.0f }
		};
		auto mesh = Basalt::CreateRef<Basalt::Mesh>();
		mesh->SetData(positions, std::vector<Basalt::VertexAttributes>{}, { 0, 1, 2, 0, 2, 3 }, {}, {});
		return mesh;
	}

	// The shape factory's answer as a Jolt class name, which keeps a failure
	// readable instead of printing an address. Templated on the ref type because
	// a compound hands back `RefConst` where the factory hands back `Ref`.
	template<typename RefType>
	std::string ShapeTypeName(const RefType& shape)
	{
		const JPH::Shape* const shapePointer = shape.GetPtr();
		if (shapePointer == nullptr) return "<null>";
		if (dynamic_cast<const JPH::BoxShape*>(shapePointer) != nullptr) return "Box";
		if (dynamic_cast<const JPH::SphereShape*>(shapePointer) != nullptr) return "Sphere";
		if (dynamic_cast<const JPH::CapsuleShape*>(shapePointer) != nullptr) return "Capsule";
		if (dynamic_cast<const JPH::ConvexHullShape*>(shapePointer) != nullptr) return "ConvexHull";
		if (dynamic_cast<const JPH::MeshShape*>(shapePointer) != nullptr) return "Mesh";
		if (dynamic_cast<const JPH::RotatedTranslatedShape*>(shapePointer) != nullptr) return "RotatedTranslated";
		if (dynamic_cast<const JPH::StaticCompoundShape*>(shapePointer) != nullptr) return "Compound";
		return "Other";
	}

	// doctest refuses a `||` inside a macro, so a compound expectation is
	// computed first and compared as one value.
	bool IsHullOrBox(const std::string& typeName)
	{
		return typeName == "ConvexHull" || typeName == "Box";
	}

	// A UV sphere with 102400 vertices, which is the mesh section 7.3.2 step 3's
	// stride sampling exists for: the hull is built from at most 4096 of its
	// points, and a mesh that small would never reach that path.
	Basalt::Ref<Basalt::Mesh> MakeDenseSphereMesh(int rings = 320, int segments = 320)
	{
		std::vector<glm::vec3> positions;
		positions.reserve(static_cast<size_t>(rings + 1) * static_cast<size_t>(segments + 1));
		for (int ring = 0; ring <= rings; ++ring)
		{
			const float polar = glm::pi<float>() * static_cast<float>(ring) / static_cast<float>(rings);
			for (int segment = 0; segment <= segments; ++segment)
			{
				const float azimuth = 2.0f * glm::pi<float>() * static_cast<float>(segment) / static_cast<float>(segments);
				positions.emplace_back(
					std::sin(polar) * std::cos(azimuth) * 0.5f, std::cos(polar) * 0.5f, std::sin(polar) * std::sin(azimuth) * 0.5f);
			}
		}
		const int stride = segments + 1;
		std::vector<uint32_t> indices;
		indices.reserve(static_cast<size_t>(rings) * static_cast<size_t>(segments) * 6u);
		for (int ring = 0; ring < rings; ++ring)
		{
			for (int segment = 0; segment < segments; ++segment)
			{
				const uint32_t lowerLeft = static_cast<uint32_t>(ring * stride + segment);
				const uint32_t lowerRight = lowerLeft + 1;
				const uint32_t upperLeft = lowerLeft + stride;
				const uint32_t upperRight = upperLeft + 1;
				indices.insert(indices.end(), { lowerLeft, upperLeft, lowerRight, lowerRight, upperLeft, upperRight });
			}
		}
		auto mesh = Basalt::CreateRef<Basalt::Mesh>();
		mesh->SetData(positions, std::vector<Basalt::VertexAttributes>{}, indices, {}, {});
		return mesh;
	}

	// A flat quad in the XY plane. It looks like the mesh that should have no
	// hull and it is not: Jolt builds a perfectly good *flat* hull out of four
	// coplanar points. Kept because "a planar mesh falls back" is the claim the
	// specification makes, and a test written from the sentence would assert the
	// wrong thing.
	Basalt::Ref<Basalt::Mesh> MakePlanarMesh()
	{
		const std::vector<glm::vec3> positions{
			{ -0.5f, -0.5f, 0.0f },
            { 0.5f,  -0.5f, 0.0f },
            { 0.5f,  0.5f,  0.0f },
            { -0.5f, 0.5f,  0.0f }
		};
		auto mesh = Basalt::CreateRef<Basalt::Mesh>();
		mesh->SetData(positions, std::vector<Basalt::VertexAttributes>{}, { 0, 1, 2, 0, 2, 3 }, {}, {});
		return mesh;
	}
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Physics: shape dimensions")
	{
		// Jolt's shape creation goes through its own globals, so a case that
		// builds shapes needs them registered exactly like one that builds a
		// `PhysicsSystem`.
		JoltGlobals globals;
		// --- The box row: halfExtent = HalfExtents * s, convexRadius = min
		// (0.05, 0.1 * the smallest half-extent) ---
		{
			const Basalt::BoxDimensions dimensions = Basalt::MakeBoxDimensions(glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(2.0f));
			CHECK_MESSAGE(Basalt::Math::NearlyEqual(dimensions.HalfExtents, glm::vec3(2.0f, 4.0f, 6.0f)),
				"the half-extents were not scaled component-wise");
			CHECK_MESSAGE(Basalt::Math::NearlyEqual(dimensions.ConvexRadius, 0.05f), "a box this thick gets the full 0.05 m radius");
		}
		{
			// The radius shrinks with the thinnest axis, or the box would have a
			// radius wider than itself.
			const Basalt::BoxDimensions dimensions = Basalt::MakeBoxDimensions(glm::vec3(0.01f, 0.5f, 0.5f), glm::vec3(1.0f));
			CHECK_MESSAGE(Basalt::Math::NearlyEqual(dimensions.ConvexRadius, 0.001f), "a thin box kept a radius it cannot have");
		}
		{
			// `s` is the *absolute* scale: a mirrored entity gets the same shape
			// as a positively scaled one.
			const Basalt::BoxDimensions mirrored = Basalt::MakeBoxDimensions(glm::vec3(1.0f, 1.0f, 1.0f), glm::vec3(-2.0f, 2.0f, 2.0f));
			CHECK_MESSAGE(Basalt::Math::NearlyEqual(mirrored.HalfExtents, glm::vec3(2.0f)), "a negative scale shrank the box");
		}

		// --- The sphere row: the radius takes the largest axis scale ---
		CHECK_MESSAGE(Basalt::Math::NearlyEqual(Basalt::MakeSphereRadius(0.5f, glm::vec3(3.0f, 1.0f, 2.0f)), 1.5f),
			"the sphere radius did not take the largest axis");
		CHECK_MESSAGE(Basalt::Math::NearlyEqual(Basalt::MakeSphereRadius(0.5f, glm::vec3(-4.0f, 1.0f, 2.0f)), 2.0f),
			"a negative scale changed the sphere radius");

		// --- The capsule row: the cylinder follows Y, the radius X and Z ---
		{
			const Basalt::CapsuleDimensions dimensions = Basalt::MakeCapsuleDimensions(0.5f, 0.25f, glm::vec3(2.0f, 3.0f, 1.0f));
			CHECK_MESSAGE(Basalt::Math::NearlyEqual(dimensions.HalfHeight, 1.5f), "the cylinder did not follow Y");
			CHECK_MESSAGE(Basalt::Math::NearlyEqual(dimensions.Radius, 0.5f), "the radius did not take the larger of X and Z");
		}

		// --- What the factory builds, with the dimensions above ---
		{
			Basalt::BoxColliderComponent box;
			box.HalfExtents = glm::vec3(1.0f, 2.0f, 3.0f);
			box.Friction = 0.7f;
			const Basalt::ColliderShape built = Basalt::BuildBoxColliderShape(box, glm::vec3(2.0f), "Box");
			REQUIRE_MESSAGE(built.HasShape(), "no box shape was built");
			CHECK_MESSAGE(ShapeTypeName(built.Shape) == "Box", "the box row did not build a BoxShape");
			const auto* boxShape = static_cast<const JPH::BoxShape*>(built.Shape.GetPtr());
			CHECK_MESSAGE(Basalt::Math::NearlyEqual(Basalt::ToGlm(boxShape->GetHalfExtent()), glm::vec3(2.0f, 4.0f, 6.0f)),
				"the Jolt box does not carry the scaled half-extents");
			CHECK_MESSAGE(Basalt::Math::NearlyEqual(built.Friction, 0.7f), "the collider's friction was not carried through");

			// Section 7.3.3's `Offset` wraps the shape.
			box.Offset = glm::vec3(0.0f, 1.0f, 0.0f);
			const Basalt::ColliderShape offset = Basalt::BuildBoxColliderShape(box, glm::vec3(2.0f), "OffsetBox");
			CHECK_MESSAGE(ShapeTypeName(offset.Shape) == "RotatedTranslated", "a collider with an Offset was not wrapped");
		}
		{
			Basalt::SphereColliderComponent sphere;
			sphere.Radius = 0.5f;
			const Basalt::ColliderShape built = Basalt::BuildSphereColliderShape(sphere, glm::vec3(3.0f, 1.0f, 1.0f), "Sphere");
			CHECK_MESSAGE(ShapeTypeName(built.Shape) == "Sphere", "the sphere row did not build a SphereShape");
			const auto* sphereShape = static_cast<const JPH::SphereShape*>(built.Shape.GetPtr());
			CHECK_MESSAGE(Basalt::Math::NearlyEqual(sphereShape->GetRadius(), 1.5f), "the Jolt sphere does not carry the scaled radius");
		}
		{
			Basalt::CapsuleColliderComponent capsule;
			capsule.Radius = 0.25f;
			capsule.HalfHeight = 0.5f;
			const Basalt::ColliderShape built = Basalt::BuildCapsuleColliderShape(capsule, glm::vec3(2.0f, 3.0f, 1.0f), "Capsule");
			CHECK_MESSAGE(ShapeTypeName(built.Shape) == "Capsule", "the capsule row did not build a CapsuleShape");
			const auto* capsuleShape = static_cast<const JPH::CapsuleShape*>(built.Shape.GetPtr());
			CHECK_MESSAGE(Basalt::Math::NearlyEqual(capsuleShape->GetRadius(), 0.5f), "the Jolt capsule has the wrong radius");
			CHECK_MESSAGE(Basalt::Math::NearlyEqual(capsuleShape->GetHalfHeightOfCylinder(), 1.5f),
				"the Jolt capsule does not carry the scaled cylinder");
		}
		{
			// `halfHeight == 0` is a sphere, not a degenerate capsule.
			Basalt::CapsuleColliderComponent capsule;
			capsule.Radius = 0.25f;
			capsule.HalfHeight = 0.0f;
			const Basalt::ColliderShape built = Basalt::BuildCapsuleColliderShape(capsule, glm::vec3(1.0f), "Flat");
			CHECK_MESSAGE(ShapeTypeName(built.Shape) == "Sphere", "a capsule with no cylinder was not built as a sphere");
		}

		// --- Section 7.3.3's hull step 6: a degenerate mesh has no hull, so the
		// collider becomes the box that encloses it and one `Warn` says so. ---
		{
			const auto degenerate = MakeDegenerateMesh();
			Basalt::MeshColliderComponent collider;
			collider.Convex = true;
			const Basalt::ColliderShape built =
				Basalt::BuildMeshColliderShape(collider, degenerate.get(), glm::vec3(1.0f), false, "Degenerate");
			CHECK_MESSAGE(ShapeTypeName(built.Shape) == "Box", "the degenerate mesh did not fall back to its bounding box");
		}

		// --- Section 7.3.3's compound: Box, Sphere, Capsule, Mesh, in that
		// order, and one collider does not pay for a compound ---
		{
			const auto cube = MakeCubeMesh();

			Basalt::MeshColliderComponent meshCollider;
			meshCollider.Convex = false;
			std::vector<Basalt::ColliderShape> children{ Basalt::BuildBoxColliderShape(
															 Basalt::BoxColliderComponent{}, glm::vec3(1.0f), "Box"),
				Basalt::BuildSphereColliderShape(Basalt::SphereColliderComponent{}, glm::vec3(1.0f), "Sphere"),
				Basalt::BuildCapsuleColliderShape(Basalt::CapsuleColliderComponent{}, glm::vec3(1.0f), "Capsule"),
				Basalt::BuildMeshColliderShape(meshCollider, cube.get(), glm::vec3(1.0f), false, "Mesh") };
			std::vector<JPH::Ref<JPH::Shape>> shapes;
			for (const Basalt::ColliderShape& child : children)
				shapes.push_back(child.Shape);
			const JPH::Ref<JPH::Shape> compound = Basalt::MakeCompoundShape(std::move(shapes), "Compound");
			CHECK_MESSAGE(ShapeTypeName(compound) == "Compound", "four colliders did not become a compound");
			const auto* compoundShape = static_cast<const JPH::StaticCompoundShape*>(compound.GetPtr());
			REQUIRE_MESSAGE(compoundShape->GetNumSubShapes() == 4, "the compound does not have four children");
			CHECK_MESSAGE(ShapeTypeName(compoundShape->GetSubShape(0).mShape) == "Box", "the box is not the first child");
			CHECK_MESSAGE(ShapeTypeName(compoundShape->GetSubShape(1).mShape) == "Sphere", "the sphere is not the second child");
			CHECK_MESSAGE(ShapeTypeName(compoundShape->GetSubShape(2).mShape) == "Capsule", "the capsule is not the third child");
			CHECK_MESSAGE(ShapeTypeName(compoundShape->GetSubShape(3).mShape) == "Mesh", "the mesh is not the fourth child");

			const Basalt::BoxColliderComponent box;
			std::vector<JPH::Ref<JPH::Shape>> single{ Basalt::BuildBoxColliderShape(box, glm::vec3(1.0f), "Only").Shape };
			CHECK_MESSAGE(ShapeTypeName(Basalt::MakeCompoundShape(std::move(single), "Only")) == "Box",
				"one collider was wrapped in a compound for nothing");
		}
	}

	TEST_CASE("Physics: collider without rigidbody is static")
	{
		Basalt::Testing::TestEnvironment env;
		JoltGlobals globals;

		auto scene = Basalt::CreateRef<Basalt::Scene>("Physics");
		Basalt::PhysicsSettings settings;
		Basalt::PhysicsSystem physics(scene.get(), settings);
		REQUIRE_MESSAGE(physics.Initialize().IsOk(), "the physics system did not initialise");

		// --- Section 7.3.1's second bullet: a collider and no `RigidBody` is an
		// implicit static body on the Static layer that is never a trigger. ---
		Basalt::Entity ground = scene->CreateEntity("Ground");
		ground.AddComponent<Basalt::BoxColliderComponent>();
		ground.GetComponent<Basalt::BoxColliderComponent>().HalfExtents = glm::vec3(5.0f, 0.5f, 5.0f);

		physics.CreateBody(ground);

		const Basalt::PhysicsBodyRecord* record = physics.FindBodyRecord(ground);
		REQUIRE_MESSAGE(record != nullptr, "a collider with no RigidBody got no body");
		CHECK_MESSAGE(record->MotionType == static_cast<uint8_t>(JPH::EMotionType::Static), "the implicit body is not Static");
		CHECK_MESSAGE(!record->IsSensor, "the implicit body is a trigger");
		CHECK_MESSAGE(record->InSimulation, "the implicit body is not in the simulation");
		CHECK_MESSAGE(record->JoltBodyId != 0, "the implicit body has no Jolt id");
		CHECK_MESSAGE(record->CreationIndex == ground.GetComponent<Basalt::IDComponent>().CreationIndex,
			"the record does not carry the entity's creation index");
		CHECK_MESSAGE(
			Basalt::Math::NearlyEqual(record->BuiltScale, glm::vec3(1.0f)), "the record does not carry the world scale it was built with");
		CHECK_MESSAGE(physics.HasBody(ground), "the entity has no body");
		CHECK_MESSAGE(physics.GetBodyCount() == 1, "the scene has more bodies than the one collider");

		// --- Section 7.3.1's first special case: a `RigidBody` with no collider
		// is a warning and no body. ---
		Basalt::Entity lonely = scene->CreateEntity("Lonely");
		lonely.AddComponent<Basalt::RigidBodyComponent>();
		physics.CreateBody(lonely);
		CHECK_MESSAGE(physics.FindBodyRecord(lonely) == nullptr, "a RigidBody with no collider got a body");
		CHECK_MESSAGE(physics.GetBodyCount() == 1, "the body count changed for an entity with no collider");

		// --- Section 7.3.1's first bullet: a `RigidBody` and a collider is a
		// body of the type the component asks for. ---
		Basalt::Entity crate = scene->CreateEntity("Crate");
		crate.AddComponent<Basalt::RigidBodyComponent>();
		crate.GetComponent<Basalt::RigidBodyComponent>().Type = Basalt::BodyType::Dynamic;
		crate.AddComponent<Basalt::SphereColliderComponent>();
		physics.CreateBody(crate);
		const Basalt::PhysicsBodyRecord* crateRecord = physics.FindBodyRecord(crate);
		REQUIRE_MESSAGE(crateRecord != nullptr, "a RigidBody with a collider got no body");
		CHECK_MESSAGE(crateRecord->MotionType == static_cast<uint8_t>(JPH::EMotionType::Dynamic), "the body is not Dynamic");
		CHECK_MESSAGE(crateRecord->InSimulation, "the dynamic body is not in the simulation");
		CHECK_MESSAGE(physics.GetBodyCount() == 2, "the scene does not have both bodies");

		// --- Section 7.3.5: destroying the body leaves the components alone. ---
		physics.DestroyBody(crate);
		CHECK_MESSAGE(physics.FindBodyRecord(crate) == nullptr, "the record survived the destroy");
		CHECK_MESSAGE(crate.HasComponent<Basalt::RigidBodyComponent>(), "destroying the body removed the RigidBody");
		CHECK_MESSAGE(crate.HasComponent<Basalt::SphereColliderComponent>(), "destroying the body removed the collider");
		CHECK_MESSAGE(physics.GetBodyCount() == 1, "the body count did not follow the destroy");

		// --- An inactive entity has no body until it becomes active. ---
		Basalt::Entity hidden = scene->CreateEntity("Hidden");
		hidden.AddComponent<Basalt::BoxColliderComponent>();
		hidden.SetActive(false);
		physics.CreateBody(hidden);
		CHECK_MESSAGE(physics.FindBodyRecord(hidden) == nullptr, "an inactive entity got a body");

		// --- Section 7.3.1's sweep creates both of the scene's bodies at once.
		Basalt::PhysicsSystem sweep(scene.get(), settings);
		REQUIRE_MESSAGE(sweep.Initialize().IsOk(), "the second physics system did not initialise");
		hidden.SetActive(true);
		sweep.CreateBodiesForScene();
		CHECK_MESSAGE(sweep.GetBodyCount() == 3, "the sweep did not create one body per eligible entity");
		CHECK_MESSAGE(
			sweep.FindBodyRecord(ground)->MotionType == static_cast<uint8_t>(JPH::EMotionType::Static), "the swept ground is not Static");
		// The crate is eligible again: destroying its body left its components
		// alone (section 7.3.5), so the sweep finds the same description.
		CHECK_MESSAGE(sweep.FindBodyRecord(crate) != nullptr, "the sweep did not rebuild the crate's body");
		CHECK_MESSAGE(sweep.FindBodyRecord(hidden) != nullptr, "the sweep skipped the entity that became active");

		sweep.Shutdown();
		physics.Shutdown();
	}

	TEST_CASE("Physics: non convex mesh on dynamic body is rejected")
	{
		Basalt::Testing::TestEnvironment env;
		JoltGlobals globals;
		// Section 7.3.3: Jolt cannot simulate a dynamic triangle mesh, so the
		// factory says so and builds a hull instead.
		env.ExpectLogError("Physics", "non-convex but the body is Dynamic; using a convex hull", 1);

		const auto cube = MakeCubeMesh();

		// --- On a dynamic body: the error, and a hull where a mesh would be. ---
		{
			Basalt::MeshColliderComponent collider;
			collider.Convex = false;
			const Basalt::ColliderShape built = Basalt::BuildMeshColliderShape(collider, cube.get(), glm::vec3(1.0f), true, "DynamicMesh");
			REQUIRE_MESSAGE(built.HasShape(), "the dynamic body got no shape at all");
			CHECK_MESSAGE(ShapeTypeName(built.Shape) != "Mesh", "a dynamic body was given a triangle mesh");
			const std::string hullOrBox = ShapeTypeName(built.Shape);
			CHECK_MESSAGE(IsHullOrBox(hullOrBox), "the fallback was neither a hull nor a bounding box");
		}

		// --- The same collider on a static or kinematic body is the mesh it
		// asked for. ---
		{
			Basalt::MeshColliderComponent collider;
			collider.Convex = false;
			const Basalt::ColliderShape built = Basalt::BuildMeshColliderShape(collider, cube.get(), glm::vec3(1.0f), false, "StaticMesh");
			CHECK_MESSAGE(ShapeTypeName(built.Shape) == "Mesh", "a static body did not get the triangle mesh it asked for");
		}

		// --- `Convex = true` is a hull on any body, with no error. ---
		{
			Basalt::MeshColliderComponent collider;
			collider.Convex = true;
			const Basalt::ColliderShape built = Basalt::BuildMeshColliderShape(collider, cube.get(), glm::vec3(1.0f), true, "ConvexMesh");
			const std::string hullOrBox = ShapeTypeName(built.Shape);
			CHECK_MESSAGE(IsHullOrBox(hullOrBox), "a convex mesh did not become a hull");
		}

		// --- A mesh collider with no mesh is a warning and no shape. ---
		{
			Basalt::MeshColliderComponent collider;
			const Basalt::ColliderShape built = Basalt::BuildMeshColliderShape(collider, nullptr, glm::vec3(1.0f), false, "NoMesh");
			CHECK_MESSAGE(!built.HasShape(), "a collider with no mesh got a shape");
		}
	}

	TEST_CASE("Physics: hull fallback")
	{
		Basalt::Testing::TestEnvironment env;
		JoltGlobals globals;

		// --- The dense sphere: section 7.3.2 step 3 strides it down to 4096
		// points and step 4 builds a hull from them, with no retry and no
		// fallback. A hull here is the whole of the assertion; the stride is an
		// implementation detail the shape does not expose. ---
		{
			const auto sphere = MakeDenseSphereMesh();
			Basalt::MeshColliderComponent collider;
			collider.Convex = true;
			const Basalt::ColliderShape built =
				Basalt::BuildMeshColliderShape(collider, sphere.get(), glm::vec3(1.0f), false, "DenseSphere");
			REQUIRE_MESSAGE(built.HasShape(), "a 100k-vertex sphere got no shape at all");
			CHECK_MESSAGE(ShapeTypeName(built.Shape) == "ConvexHull", "the dense sphere did not become a convex hull");
		}

		// --- A flat quad is *not* the mesh that falls back. Jolt builds a flat
		// hull out of four coplanar points, so section 7.3.2 step 6's "a planar or
		// degenerate mesh" is half wrong; pinned here so the sentence is not
		// repaired in the wrong direction later. ---
		{
			const auto plane = MakePlanarMesh();
			Basalt::MeshColliderComponent collider;
			collider.Convex = true;
			const Basalt::ColliderShape built = Basalt::BuildMeshColliderShape(collider, plane.get(), glm::vec3(1.0f), false, "PlanarQuad");
			CHECK_MESSAGE(built.HasShape(), "a flat quad got no shape at all");
			CHECK_MESSAGE(ShapeTypeName(built.Shape) == "ConvexHull", "a flat quad fell back to a box; Jolt builds a flat hull");
		}

		// --- The collinear mesh: no hull encloses a volume, so step 6 hands back
		// the box of the mesh's own bounds -- and says so. A collider that
		// silently became something else is a physics bug nobody can find from
		// the outside, which is why the specification asks for the warning and
		// not only for the box. ---
		{
			const auto line = MakeCollinearMesh();
			Basalt::MeshColliderComponent collider;
			collider.Convex = true;
			const Basalt::ColliderShape built =
				Basalt::BuildMeshColliderShape(collider, line.get(), glm::vec3(1.0f), false, "CollinearLine");
			REQUIRE_MESSAGE(built.HasShape(), "a degenerate mesh got no shape at all");
			const std::string typeName = ShapeTypeName(built.Shape);
			REQUIRE_MESSAGE(typeName == "Box", "the degenerate mesh did not fall back to a bounding box");

			const auto* box = static_cast<const JPH::BoxShape*>(built.Shape.GetPtr());
			const glm::vec3 halfExtents = Basalt::ToGlm(box->GetHalfExtent());
			// doctest refuses an `&&` inside a macro, and splitting the claim into
			// two CHECKs would let a box that is right in one half pass.
			const bool flatAxesAreFloored = halfExtents.y > 0.0f && halfExtents.y <= 0.001f && halfExtents.z <= 0.001f;
			CHECK_MESSAGE(std::fabs(halfExtents.x - 0.5f) < 0.01f, "the box does not enclose the line's extent");
			CHECK_MESSAGE(flatAxesAreFloored, "an axis the mesh has no extent along was not floored at a millimetre");
		}

		// --- Exactly one warning, naming the mesh it fell back for. ---
		const std::vector<Basalt::LogRecord> records = env.GetLogRecords(Basalt::LogLevel::Warn);
		int hullWarnings = 0;
		for (const Basalt::LogRecord& record : records)
			if (record.Message.find("Convex hull for 'CollinearLine'") != std::string::npos) ++hullWarnings;
		CHECK_MESSAGE(hullWarnings == 1, "the fallback did not warn exactly once about the mesh it fell back for");
	}
} // namespace TEST_SUITE
