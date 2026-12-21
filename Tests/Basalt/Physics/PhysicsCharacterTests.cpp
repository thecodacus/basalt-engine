// 07-Physics.md section 7.5's character controller, which is what M12.5's named
// case asks for: `Physics: character` -- a character with `StepHeight` 0.3 and
// `MaxSlopeAngle` 45 walks into a 0.25 m step, a 0.4 m step and a 60-degree
// slope, and jumps on and off the ground. It climbs 0.25 m but not 0.4 m, it
// slides on 60 degrees, and `Jump` works only when grounded.
//
// Every case here drives a `PhysicsSystem` the way `Scene` will: build the
// characters for the scene, then call `FixedStep` once per fixed step.

#include "Basalt/Physics/PhysicsSystem.h"
#include "Basalt/Scene/Scene.h"
#include "Common/PhysicsTestHelpers.h"
#include "Common/TestEnvironment.h"
#include "doctest.h"

#include <cmath>
#include <limits>
#include <string_view>

using Basalt::Testing::JoltGlobals;
using Basalt::Testing::kDt;
using Basalt::Testing::MakeGround;
using Basalt::Testing::PositionOf;
using Basalt::Testing::Within;

namespace
{
	// One world per case: the ground, and the characters and obstacles in it.
	// `PhysicsSystem` is non-copyable and belongs to its scene, so it is owned
	// here and outlives every entity.
	struct World
	{
		Basalt::Ref<Basalt::Scene> Scene;
		Basalt::Scope<Basalt::PhysicsSystem> Physics;
		Basalt::Entity Ground;

		static World Make(std::string_view name)
		{
			World world;
			world.Scene = Basalt::CreateRef<Basalt::Scene>(std::string(name));
			world.Physics = Basalt::CreateScope<Basalt::PhysicsSystem>(world.Scene.get(), Basalt::PhysicsSettings{});
			world.Ground = MakeGround(*world.Scene);
			return world;
		}

		// Section 7.5.1's character: a 1.8 m tall capsule with the section's
		// defaults, its feet on the ground below `position`.
		Basalt::Entity MakeCharacter(std::string_view name, glm::vec3 position)
		{
			Basalt::Entity entity = Scene->CreateEntity(name);
			entity.GetComponent<Basalt::TransformComponent>().Translation = position;
			Basalt::CharacterControllerComponent& controller = entity.AddComponent<Basalt::CharacterControllerComponent>();
			controller.Height = 1.8f;
			controller.Radius = 0.3f;
			controller.MaxSlopeAngle = 45.0f;
			controller.StepHeight = 0.3f;
			controller.Layer = "Default";
			return entity;
		}

		// A static step of `height` metres whose near face is at `nearX`.
		void MakeStep(std::string_view name, float nearX, float height)
		{
			Basalt::Entity step = Scene->CreateEntity(name);
			step.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(nearX + 0.5f, 0.5f * height, 0.0f);
			Basalt::RigidBodyComponent& body = step.AddComponent<Basalt::RigidBodyComponent>();
			body.Type = Basalt::BodyType::Static;
			body.Layer = "Default";
			Basalt::BoxColliderComponent& collider = step.AddComponent<Basalt::BoxColliderComponent>();
			collider.HalfExtents = glm::vec3(0.5f, 0.5f * height, 3.0f);
			collider.Friction = 0.8f;
			collider.Restitution = 0.0f;
		}

		// One fixed step, with the physics system's own bookkeeping.
		void Step(int steps)
		{
			for (int step = 0; step < steps; ++step)
				Physics->FixedStep(kDt);
		}

		// The character's feet, which is what "standing on something" measures.
		float FeetOf(Basalt::Entity entity) const { return PositionOf(entity).y - 0.9f; }
	};
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Physics: character")
	{
		JoltGlobals globals;
		Basalt::Testing::TestEnvironment env;

		// --- Climbing what it can and being stopped by what it cannot ---
		//
		// A 0.25 m step at x = 3 and a 0.4 m step at x = 9. Both are below the
		// character's 1.8 m height, so the whole walk happens on two levels.
		{
			World world = World::Make("Steps");
			REQUIRE_MESSAGE(world.Physics->Initialize().IsOk(), "the physics system did not initialise");
			world.MakeStep("Step 25cm", 3.0f, 0.25f);
			world.MakeStep("Step 40cm", 9.0f, 0.4f);

			const Basalt::Entity walker = world.MakeCharacter("Walker", glm::vec3(0.0f, 0.9f, 0.0f));
			// Section 7.5.1: one sweep makes the bodies and then the characters.
			world.Physics->CreateBodiesForScene();
			// The character is made by the sweep, and a character is not a body, so
			// the count is the ground and the two steps.
			REQUIRE_MESSAGE(world.Physics->GetBodyCount() == 3, "the ground and the two steps did not both get a body");
			REQUIRE_MESSAGE(!world.Physics->HasBody(walker), "a character is not a body");
			// Section 7.7: the operations answer `PhysicsNoBody` for an entity with
			// no character, and an entity with a body is exactly that.
			REQUIRE_MESSAGE(world.Physics->CharacterIsGrounded(world.Ground).IsError(), "an entity with no character answered anyway");

			const auto move = world.Physics->CharacterMove(walker, glm::vec3(3.0f, 0.0f, 0.0f));
			REQUIRE_MESSAGE(move.IsOk(), "CharacterMove was refused");

			// The interesting moment is while the walker crosses the first step, so
			// the highest its feet reach is tracked rather than a single snapshot.
			float highestFeet = 0.0f;
			for (int step = 0; step < 300; ++step)
			{
				world.Step(1);
				const float feet = world.FeetOf(walker);
				if (feet > highestFeet) highestFeet = feet;
			}
			const glm::vec3 where = PositionOf(walker);

			// It climbed the 0.25 m step -- `StepHeight` is 0.3 -- and walked on over
			// it, so its feet were up there at some point and it is now past it.
			CHECK_MESSAGE(highestFeet > 0.2f, "the character did not climb the 0.25 m step");
			CHECK_MESSAGE(where.x > 5.0f, "the character did not get past the 0.25 m step");
			// The 0.4 m step is taller than `StepHeight`, so it is stopped by its face
			// at x = 9 rather than climbed: the character never gets past it, and its
			// feet never reach the top of it either.
			CHECK_MESSAGE(where.x < 9.0f, "the character got past a 0.4 m step");
			CHECK_MESSAGE(highestFeet < 0.4f, "the character climbed a 0.4 m step");
			CHECK_MESSAGE(world.Physics->CharacterIsGrounded(walker).ValueOr(false), "the character is not standing on the ground");
		}

		// --- Jumping, and only from the ground ---
		{
			World world = World::Make("Jump");
			REQUIRE_MESSAGE(world.Physics->Initialize().IsOk(), "the physics system did not initialise");

			const Basalt::Entity jumper = world.MakeCharacter("Jumper", glm::vec3(0.0f, 0.9f, 0.0f));
			world.Physics->CreateBodiesForScene();
			// Section 7.4.2 step 4 runs before the step itself, so the character is
			// standing on the ground from the first update on.
			world.Step(10);
			const float groundHeight = PositionOf(jumper).y;

			// Section 7.7: `Jump` answers whether the character is grounded now.
			const auto first = world.Physics->CharacterJump(jumper, 5.0f);
			REQUIRE_MESSAGE(first.IsOk(), "CharacterJump was refused");
			CHECK_MESSAGE(first.ValueOr(false), "a character standing on the ground did not report being grounded");

			world.Step(10);
			CHECK_MESSAGE(PositionOf(jumper).y > groundHeight + 0.2f, "the character did not leave the ground");
			// In the air the jump is refused -- stored and dropped by the next step
			// rather than answered with an error, which is what section 7.5.2 step 4
			// asks for.
			CHECK_MESSAGE(!world.Physics->CharacterJump(jumper, 5.0f).ValueOr(false), "a character in the air reported being grounded");
			CHECK_MESSAGE(!world.Physics->CharacterIsGrounded(jumper).ValueOr(true), "the character reported the ground in the air");

			// And it comes back down: 1 s of flight is 60 steps.
			world.Step(120);
			const bool landed = Within(PositionOf(jumper).y, groundHeight, 0.05f);
			CHECK_MESSAGE(landed, "the character did not land back on the ground");
			CHECK_MESSAGE(world.Physics->CharacterIsGrounded(jumper).ValueOr(false), "the character is not grounded after landing");
		}

		// --- A slope steeper than the character allows ---
		{
			World world = World::Make("Slope");
			// A box whose top face is a 60-degree plane, rotated about Z. The
			// surface runs down towards -x and meets the ground at about x = -2, so
			// a character placed on it either climbs (it must not) or slides to the
			// bottom.
			Basalt::Entity ramp = world.Scene->CreateEntity("Ramp");
			ramp.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(0.0f, 3.0f, 0.0f);
			ramp.GetComponent<Basalt::TransformComponent>().Rotation = glm::angleAxis(glm::radians(60.0f), glm::vec3(0.0f, 0.0f, 1.0f));
			Basalt::RigidBodyComponent& rampBody = ramp.AddComponent<Basalt::RigidBodyComponent>();
			rampBody.Type = Basalt::BodyType::Static;
			rampBody.Layer = "Default";
			Basalt::BoxColliderComponent& rampShape = ramp.AddComponent<Basalt::BoxColliderComponent>();
			rampShape.HalfExtents = glm::vec3(4.0f, 0.25f, 4.0f);
			rampShape.Friction = 0.8f;

			// The top face passes through (-1.22, 1.39, 0) for a box of these
			// dimensions at this rotation and position, so the character starts just
			// above it and is dropped onto the slope.
			const Basalt::Entity slider = world.MakeCharacter("Slider", glm::vec3(-1.0f, 2.4f, 0.0f));
			REQUIRE_MESSAGE(world.Physics->Initialize().IsOk(), "the physics system did not initialise");
			world.Physics->CreateBodiesForScene();

			// Section 7.5.1's supporting volume is what makes 60 degrees too steep:
			// with `MaxSlopeAngle` 45 the character is not supported on that face, so
			// there is nothing to hold it and gravity takes it down the slope.
			const glm::vec3 whereItStarted = PositionOf(slider);
			world.Step(240);
			const glm::vec3 afterwards = PositionOf(slider);
			CHECK_MESSAGE(afterwards.y < whereItStarted.y - 0.5f, "the character did not slide down the 60-degree slope");
			CHECK_MESSAGE(afterwards.x < whereItStarted.x, "the character did not slide down-slope");
			// It ended up on the ground rather than anywhere up the ramp.
			CHECK_MESSAGE(afterwards.y < 1.0f, "the character stayed up the slope");
		}

		// --- The readers and the error paths ---
		{
			World world = World::Make("Readers");
			REQUIRE_MESSAGE(world.Physics->Initialize().IsOk(), "the physics system did not initialise");
			const Basalt::Entity reader = world.MakeCharacter("Reader", glm::vec3(0.0f, 0.9f, 0.0f));
			world.Physics->CreateBodiesForScene();
			world.Step(10);

			// Section 7.7: the ground normal points up while the character stands on
			// the ground, and it is zero when it does not.
			const auto normal = world.Physics->CharacterGetGroundNormal(reader);
			REQUIRE_MESSAGE(normal.IsOk(), "CharacterGetGroundNormal was refused");
			CHECK_MESSAGE(normal.ValueOr(glm::vec3()).y > 0.9f, "the ground normal is not up");

			// `SetVelocity` replaces the whole velocity for one step, so the
			// character moves by it and reports it back.
			const auto set = world.Physics->CharacterSetVelocity(reader, glm::vec3(0.0f, 0.0f, 2.0f));
			REQUIRE_MESSAGE(set.IsOk(), "CharacterSetVelocity was refused");
			world.Step(1);
			CHECK_MESSAGE(PositionOf(reader).z > 0.01f, "the knockback did not move the character");
			const auto velocity = world.Physics->CharacterGetVelocity(reader);
			REQUIRE_MESSAGE(velocity.IsOk(), "CharacterGetVelocity was refused");
			CHECK_MESSAGE(velocity.ValueOr(glm::vec3()).z > 1.0f, "the character does not report the velocity it was given");

			// An entity that does not exist is answered rather than asserted on,
			// because `GetName` asserts on it: section 7.7's `PhysicsNoBody` for all
			// six operations.
			const Basalt::Entity ghost = world.Scene->CreateEntity("Ghost");
			world.Scene->DestroyEntity(ghost);
			world.Scene->OnUpdateRuntime(Basalt::Timestep{ kDt });
			REQUIRE_MESSAGE(!ghost.IsValid(), "the ghost did not leave the scene");
			const bool allSixAnswered = world.Physics->CharacterMove(ghost, glm::vec3()).IsError() &&
				world.Physics->CharacterJump(ghost, 1.0f).IsError() && world.Physics->CharacterSetVelocity(ghost, glm::vec3()).IsError() &&
				world.Physics->CharacterIsGrounded(ghost).IsError() && world.Physics->CharacterGetGroundNormal(ghost).IsError() &&
				world.Physics->CharacterGetVelocity(ghost).IsError();
			CHECK_MESSAGE(allSixAnswered, "an entity that does not exist was not refused");

			// A non-finite jump speed or knockback is refused before anything is
			// stored, so the character keeps whatever it had.
			CHECK_MESSAGE(world.Physics->CharacterJump(reader, std::numeric_limits<float>::quiet_NaN()).IsError(),
				"a non-finite jump speed was accepted");
			CHECK_MESSAGE(
				world.Physics->CharacterSetVelocity(reader, glm::vec3(std::numeric_limits<float>::infinity(), 0.0f, 0.0f)).IsError(),
				"a non-finite velocity was accepted");
			CHECK_MESSAGE(world.Physics->CharacterJump(reader, 5.0f).IsOk(), "a finite jump speed was refused");
		}
	}
}
