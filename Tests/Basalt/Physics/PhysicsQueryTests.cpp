// 07-Physics.md section 7.6's queries, which is what M12.6's named case asks
// for: `Physics: queries` -- a box at the origin, a second box on another layer
// and a trigger box, all on the ray's line, and a ray that answers with the exact
// distance and the exact normal of the near box's face, with the layer mask
// excluding the second box and the trigger left out unless it is asked for.
//
// A query reads the state after the last completed step, so every block steps the
// world once before it casts.

#include "Basalt/Physics/PhysicsQueries.h"
#include "Basalt/Physics/PhysicsSystem.h"
#include "Basalt/Scene/Scene.h"
#include "Common/PhysicsTestHelpers.h"
#include "Common/TestEnvironment.h"
#include "doctest.h"
#include "glm/gtc/quaternion.hpp"

#include <array>
#include <string>
#include <string_view>
#include <vector>

using Basalt::Testing::JoltGlobals;
using Basalt::Testing::kDt;
using Basalt::Testing::MakeGround;
using Basalt::Testing::Within;

namespace
{
	// Section 7.6's line: a ray along +Z from (0, 1, -10) with 30 metres to
	// travel, and three 1 m boxes on it.
	const glm::vec3 kRayOrigin{ 0.0f, 1.0f, -10.0f };
	const glm::vec3 kRayDirection{ 0.0f, 0.0f, 1.0f };
	constexpr float kRayLength = 30.0f;
	// The near faces of the three boxes, in metres along the ray: 9.5, 14.5 and
	// 19.5.
	constexpr float kNearDistance = 9.5f;
	constexpr float kFarDistance = 14.5f;
	constexpr float kSensorDistance = 19.5f;

	// One world per block: the ground, a static box on "Default" at the origin and
	// a static box on "Static" five metres further along the ray.
	struct World
	{
		Basalt::Ref<Basalt::Scene> Scene;
		Basalt::Scope<Basalt::PhysicsSystem> Physics;

		static World Make(std::string_view name)
		{
			World world;
			world.Scene = Basalt::CreateRef<Basalt::Scene>(std::string(name));
			world.Physics = Basalt::CreateScope<Basalt::PhysicsSystem>(world.Scene.get(), Basalt::PhysicsSettings{});
			MakeGround(*world.Scene);
			return world;
		}

		// A static box on `layer`, of `halfExtents` about `position`.
		Basalt::Entity MakeBox(
			std::string_view name, glm::vec3 position, glm::vec3 halfExtents, std::string_view layer, bool isTrigger = false)
		{
			Basalt::Entity entity = Scene->CreateEntity(name);
			entity.GetComponent<Basalt::TransformComponent>().Translation = position;

			Basalt::RigidBodyComponent& body = entity.AddComponent<Basalt::RigidBodyComponent>();
			body.Type = Basalt::BodyType::Static;
			body.Layer = std::string(layer);
			body.IsTrigger = isTrigger;

			Basalt::BoxColliderComponent& collider = entity.AddComponent<Basalt::BoxColliderComponent>();
			collider.HalfExtents = halfExtents;
			collider.Friction = 0.8f;
			collider.Restitution = 0.0f;
			return entity;
		}

		// Section 7.6's three boxes: on the ray's line, one per filter rule.
		void MakeQueryScene()
		{
			MakeBox("Near", glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.5f), "Default");
			MakeBox("Far", glm::vec3(0.0f, 1.0f, 5.0f), glm::vec3(0.5f), "Static");
			MakeBox("Sensor", glm::vec3(0.0f, 1.0f, 10.0f), glm::vec3(0.5f), "Default", true);
			Physics->CreateBodiesForScene();
			Physics->FixedStep(kDt);
		}
	};

	// Section 7.6's ray, read with a mask of every layer and triggers left out.
	std::optional<Basalt::RaycastHit> CastFirst(const World& world)
	{
		return world.Physics->Raycast(kRayOrigin, kRayDirection, kRayLength);
	}

	// The entity's name, which is what the assertions compare against.
	std::string NameOf(Basalt::Entity entity)
	{
		return entity.IsValid() ? std::string(entity.GetName()) : std::string("<none>");
	}

	bool SameEntity(Basalt::Entity actual, Basalt::Entity expected)
	{
		return actual.IsValid() && expected.IsValid() && actual.GetUUID() == expected.GetUUID();
	}
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Physics: queries")
	{
		JoltGlobals globals;
		Basalt::Testing::TestEnvironment env;

		// --- The exact distance, point and normal of the near face ---
		{
			World world = World::Make("Exact");
			REQUIRE_MESSAGE(world.Physics->Initialize().IsOk(), "the physics system did not initialise");
			world.MakeQueryScene();

			const std::optional<Basalt::RaycastHit> hit = CastFirst(world);
			REQUIRE_MESSAGE(hit.has_value(), "a ray down a line of boxes hit nothing");
			// The near face of the box at the origin is at z = -0.5, which is 9.5 m
			// along the ray from z = -10.
			const bool nearIsFirst = NameOf(hit->HitEntity) == "Near";
			CHECK_MESSAGE(nearIsFirst, "the closest box on the ray is not the one at the origin");
			CHECK_MESSAGE(Within(hit->Distance, kNearDistance, 0.001f), "the hit distance is not the near face's");
			const bool pointOnFace = Within(hit->Point, glm::vec3(0.0f, 1.0f, -0.5f), 0.001f);
			CHECK_MESSAGE(pointOnFace, "the hit point is not on the near face");
			const bool normalPointsBack = Within(hit->Normal, glm::vec3(0.0f, 0.0f, -1.0f), 0.001f);
			CHECK_MESSAGE(normalPointsBack, "the hit normal is not the face's outward normal");

			// A ray that stops short of the first box hits nothing.
			const bool shortRaysMiss = !world.Physics->Raycast(kRayOrigin, kRayDirection, 9.0f).has_value();
			CHECK_MESSAGE(shortRaysMiss, "a ray shorter than the distance to the first box hit something");
			// A direction is normalised rather than taken as a length.
			const std::optional<Basalt::RaycastHit> unnormalised = world.Physics->Raycast(kRayOrigin, kRayDirection * 3.0f, kRayLength);
			const bool sameDistance = unnormalised.has_value() && Within(unnormalised->Distance, kNearDistance, 0.001f);
			CHECK_MESSAGE(sameDistance, "a non-unit direction changed the distance");
			// A zero-length direction is a caller error: it logs and answers nothing.
			env.ExpectLogError("Physics", "Raycast with a zero-length direction");
			const bool emptyDirectionMisses = !world.Physics->Raycast(kRayOrigin, glm::vec3(0.0f), kRayLength).has_value();
			CHECK_MESSAGE(emptyDirectionMisses, "a zero-length direction hit something");
		}

		// --- A ray that starts inside a box hits at distance 0 ---
		{
			World world = World::Make("Inside");
			REQUIRE_MESSAGE(world.Physics->Initialize().IsOk(), "the physics system did not initialise");
			world.MakeQueryScene();

			const std::optional<Basalt::RaycastHit> hit = world.Physics->Raycast(glm::vec3(0.0f, 1.0f, 0.0f), kRayDirection, kRayLength);
			REQUIRE_MESSAGE(hit.has_value(), "a ray starting inside a box hit nothing");
			const bool startsInside = hit->Distance <= 0.001f;
			CHECK_MESSAGE(startsInside, "a ray starting inside a convex shape did not hit at distance 0");
			const bool normalIsBackOut = Within(hit->Normal, -kRayDirection, 0.001f);
			CHECK_MESSAGE(normalIsBackOut, "the normal of an inside hit is not the direction back out");
		}

		// --- The layer mask leaves another layer out ---
		{
			World world = World::Make("Mask");
			REQUIRE_MESSAGE(world.Physics->Initialize().IsOk(), "the physics system did not initialise");
			world.MakeQueryScene();

			// Section 7.2.2: "Default" is layer 0 and "Static" is layer 1.
			const std::array<std::string_view, 1> defaultLayer{ "Default" };
			const std::array<std::string_view, 1> staticLayer{ "Static" };
			CHECK_MESSAGE(world.Physics->GetLayerMask(defaultLayer) == 0x1u, "the 'Default' layer is not bit 0");
			CHECK_MESSAGE(world.Physics->GetLayerMask(staticLayer) == 0x2u, "the 'Static' layer is not bit 1");
			env.ExpectLogError("Physics", "is not a physics layer");
			const uint32_t maskWithTypo = world.Physics->GetLayerMask(std::array<std::string_view, 2>{ "Default", "Nonesuch" });
			const bool typoSkipped = maskWithTypo == 0x1u;
			CHECK_MESSAGE(typoSkipped, "an unknown layer name contributed a bit");

			// Only "Static" in the mask: the box at the origin is not a hit, and the
			// ray reaches the one five metres further along.
			const std::optional<Basalt::RaycastHit> farOnly = world.Physics->Raycast(kRayOrigin, kRayDirection, kRayLength, 0x2u);
			REQUIRE_MESSAGE(farOnly.has_value(), "the mask left every box out");
			const bool farIsHit = NameOf(farOnly->HitEntity) == "Far";
			CHECK_MESSAGE(farIsHit, "the 'Static' mask hit something other than the box on that layer");
			const bool farDistance = Within(farOnly->Distance, kFarDistance, 0.001f);
			CHECK_MESSAGE(farDistance, "the masked ray did not reach the box on the other layer");
		}

		// --- A trigger is left out unless the caller asks for it ---
		{
			World world = World::Make("Triggers");
			REQUIRE_MESSAGE(world.Physics->Initialize().IsOk(), "the physics system did not initialise");
			world.MakeQueryScene();

			std::vector<Basalt::RaycastHit> hits = world.Physics->RaycastAll(kRayOrigin, kRayDirection, kRayLength);
			const bool twoSolidHits = hits.size() == 2u;
			CHECK_MESSAGE(twoSolidHits, "the default query hit something other than the two solid boxes");

			hits = world.Physics->RaycastAll(kRayOrigin, kRayDirection, kRayLength, Basalt::PhysicsAllLayers, true);
			const bool threeHits = hits.size() == 3u;
			CHECK_MESSAGE(threeHits, "asking for triggers did not report the trigger box");
			const bool sensorLast = threeHits && NameOf(hits[2].HitEntity) == "Sensor";
			CHECK_MESSAGE(sensorLast, "the trigger box is not the furthest hit");
			const bool sensorDistance = threeHits && Within(hits[2].Distance, kSensorDistance, 0.001f);
			CHECK_MESSAGE(sensorDistance, "the trigger box's distance is wrong");
		}

		// --- RaycastAll answers with every body, closest first ---
		{
			World world = World::Make("All");
			REQUIRE_MESSAGE(world.Physics->Initialize().IsOk(), "the physics system did not initialise");
			world.MakeQueryScene();

			const std::vector<Basalt::RaycastHit> hits = world.Physics->RaycastAll(kRayOrigin, kRayDirection, kRayLength);
			const bool twoHits = hits.size() == 2u;
			REQUIRE_MESSAGE(twoHits, "the ray did not hit both solid boxes");
			const bool ordered = NameOf(hits[0].HitEntity) == "Near" && NameOf(hits[1].HitEntity) == "Far";
			CHECK_MESSAGE(ordered, "RaycastAll is not in distance order");
			const bool distances = Within(hits[0].Distance, kNearDistance, 0.001f) && Within(hits[1].Distance, kFarDistance, 0.001f);
			CHECK_MESSAGE(distances, "the two hits are not at the two near faces' distances");

			// Section 7.6: the C++ half of a zero-length direction logs and answers
			// an empty list rather than raising.
			env.ExpectLogError("Physics", "RaycastAll with a zero-length direction");
			const bool emptyIsNothing = world.Physics->RaycastAll(kRayOrigin, glm::vec3(0.0f), kRayLength).empty();
			CHECK_MESSAGE(emptyIsNothing, "a zero-length direction returned a hit");
		}

		// --- Sphere cast and the two overlaps ---
		{
			World world = World::Make("Shapes");
			REQUIRE_MESSAGE(world.Physics->Initialize().IsOk(), "the physics system did not initialise");
			world.MakeQueryScene();

			// A 0.25 m sphere travelling 9.25 m puts its surface on the near face.
			const std::optional<Basalt::RaycastHit> cast = world.Physics->SphereCast(kRayOrigin, 0.25f, kRayDirection, kRayLength);
			REQUIRE_MESSAGE(cast.has_value(), "the sphere cast hit nothing");
			const bool castDistance = Within(cast->Distance, 9.25f, 0.01f);
			CHECK_MESSAGE(castDistance, "the sphere cast's distance is wrong");
			const bool castName = NameOf(cast->HitEntity) == "Near";
			CHECK_MESSAGE(castName, "the sphere cast hit the wrong box");
			const bool castNormal = Within(cast->Normal, glm::vec3(0.0f, 0.0f, -1.0f), 0.01f);
			CHECK_MESSAGE(castNormal, "the sphere cast's normal is not the face's outward normal");

			// An overlap answers with entities, not with hits.
			const std::vector<Basalt::Entity> sphere = world.Physics->OverlapSphere(glm::vec3(0.0f, 1.0f, 0.0f), 0.75f);
			const bool sphereHitsNear = sphere.size() == 1u && SameEntity(sphere[0], world.Scene->FindEntityByName("Near"));
			CHECK_MESSAGE(sphereHitsNear, "a sphere at the origin does not overlap exactly the box at the origin");

			const std::vector<Basalt::Entity> box =
				world.Physics->OverlapBox(glm::vec3(0.0f, 1.0f, 4.75f), glm::vec3(0.25f), glm::identity<glm::quat>(), 0x2u);
			const bool boxHitsFar = box.size() == 1u && SameEntity(box[0], world.Scene->FindEntityByName("Far"));
			CHECK_MESSAGE(boxHitsFar, "a box over the far one does not overlap exactly it, under the 'Static' mask");

			// A 12 m long, thin box along Z covers both solid boxes; turned 45 degrees
			// about Y it no longer reaches the second one, which is what the rotation
			// argument is for.
			const std::vector<Basalt::Entity> straight =
				world.Physics->OverlapBox(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.1f, 0.1f, 6.0f), glm::identity<glm::quat>());
			const bool straightCovers = straight.size() == 2u;
			CHECK_MESSAGE(straightCovers, "a box along the ray does not cover both solid boxes");
			const std::vector<Basalt::Entity> rotated = world.Physics->OverlapBox(
				glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.1f, 0.1f, 6.0f), glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f)));
			const bool rotatedCovers = rotated.size() == 1u;
			CHECK_MESSAGE(rotatedCovers, "a box rotated 45 degrees about Y still covers both solid boxes");
		}

		// --- A character's inner body answers as the character ---
		{
			World world = World::Make("Character");
			REQUIRE_MESSAGE(world.Physics->Initialize().IsOk(), "the physics system did not initialise");

			Basalt::Entity walker = world.Scene->CreateEntity("Walker");
			walker.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(0.0f, 0.9f, 0.0f);
			Basalt::CharacterControllerComponent& controller = walker.AddComponent<Basalt::CharacterControllerComponent>();
			controller.Layer = "Default";
			world.Physics->CreateBodiesForScene();
			world.Physics->FixedStep(kDt);

			// Section 7.6: a query sees a character's inner body as the character's
			// entity, and a character has no body of its own.
			const bool noBody = !world.Physics->HasBody(walker);
			CHECK_MESSAGE(noBody, "a character has a body of its own");
			const std::optional<Basalt::RaycastHit> hit = CastFirst(world);
			REQUIRE_MESSAGE(hit.has_value(), "a ray at a character hit nothing");
			const bool hitIsCharacter = SameEntity(hit->HitEntity, walker);
			CHECK_MESSAGE(hitIsCharacter, "a ray did not hit the character's entity");
			const bool hitIsAtRadius = Within(hit->Distance, 9.7f, 0.05f);
			CHECK_MESSAGE(hitIsAtRadius, "the ray did not hit the character capsule's surface");
		}
	}
} // namespace Basalt
