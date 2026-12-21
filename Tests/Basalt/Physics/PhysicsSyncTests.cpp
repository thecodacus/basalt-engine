// 07-Physics.md section 7.4's synchronisation and section 7.7's body operations,
// which is what M12.3's five named cases ask for: `Physics: falling box`,
// `Physics: force modes`, `Physics: kinematic push`, `Physics: teleport` and
// `Physics: runtime change`.
//
// Every case drives a `PhysicsSystem` the way `Scene` will: build the bodies for
// the scene, then call `FixedStep` once per fixed step. A case that steps a
// simulation needs Jolt's process globals, so each one owns them with the same
// RAII guard the other physics cases use.

#include "Basalt/Core/Math.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Physics/JoltUtils.h"
#include "Basalt/Physics/PhysicsSystem.h"
#include "Basalt/Scene/Scene.h"
#include "doctest.h"

// Jolt's motion type enumerators, so an assertion can say which kind of body a
// record holds without hard-coding a number.
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/MotionType.h>

#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace
{
	// Jolt's process-wide state, as in `PhysicsSystemTests.cpp`.
	class JoltGlobals
	{
	public:
		JoltGlobals() { Basalt::PhysicsSystem::InitializeGlobal(); }
		~JoltGlobals() { Basalt::PhysicsSystem::ShutdownGlobal(); }
		JoltGlobals(const JoltGlobals&) = delete;
		JoltGlobals& operator=(const JoltGlobals&) = delete;
	};

	// Section 7.11's preamble: `FixedRate` 60, so one step is 1/60 s.
	constexpr float kDt = 1.0f / 60.0f;
	constexpr float kGravity = 9.81f;

	// A body's world position, which is what a pull writes back into the entity.
	// The scenes here have no parents, so local and world coincide.
	glm::vec3 PositionOf(Basalt::Entity entity)
	{
		return entity.GetComponent<Basalt::TransformComponent>().Translation;
	}

	// A box body: `halfExtents` about the entity's origin, of the given motion
	// type. The damping and the restitution are zeroed so that a fall is the free
	// fall section 7.11 predicts and a landing is a landing rather than a bounce;
	// the defaults of 0.05 1/s and 0.5 would answer a different question.
	Basalt::Entity MakeBox(
		Basalt::Scene& scene, std::string_view name, glm::vec3 position, glm::vec3 halfExtents, Basalt::BodyType type, float mass = 1.0f)
	{
		Basalt::Entity entity = scene.CreateEntity(name);
		entity.GetComponent<Basalt::TransformComponent>().Translation = position;

		Basalt::RigidBodyComponent& body = entity.AddComponent<Basalt::RigidBodyComponent>();
		body.Type = type;
		body.Mass = mass;
		body.LinearDamping = 0.0f;
		body.AngularDamping = 0.0f;

		Basalt::BoxColliderComponent& collider = entity.AddComponent<Basalt::BoxColliderComponent>();
		collider.HalfExtents = halfExtents;
		collider.Friction = 1.0f;
		collider.Restitution = 0.0f;
		return entity;
	}

	// Section 7.11's ground: a static box whose top face is at y = 0.
	Basalt::Entity MakeGround(Basalt::Scene& scene)
	{
		Basalt::Entity ground = scene.CreateEntity("Ground");
		ground.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
		Basalt::BoxColliderComponent& collider = ground.AddComponent<Basalt::BoxColliderComponent>();
		collider.HalfExtents = glm::vec3(20.0f, 0.5f, 20.0f);
		collider.Friction = 0.8f;
		collider.Restitution = 0.0f;
		return ground;
	}

	// doctest refuses `||` inside a macro, so a compound expectation is computed
	// first and compared as one value.
	bool Within(float value, float target, float tolerance)
	{
		return std::fabs(value - target) <= tolerance;
	}

	bool Within(const glm::vec3& value, const glm::vec3& target, float tolerance)
	{
		return Within(value.x, target.x, tolerance) && Within(value.y, target.y, tolerance) && Within(value.z, target.z, tolerance);
	}

	bool CloseTo(float a, float b, float tolerance)
	{
		return std::fabs(a - b) <= tolerance;
	}
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Physics: falling box")
	{
		JoltGlobals globals;

		// The box's bottom is 10 m above the ground, so its centre starts at
		// y = 10.5 and rests at y = 0.5.
		constexpr float kStartY = 10.5f;
		constexpr float kRestY = 0.5f;
		// The free fall to the ground: t = sqrt(2h/g) for the 10 m of travel.
		const float expectedContact = std::sqrt(2.0f * (kStartY - kRestY) / kGravity);

		std::vector<glm::vec3> firstRun;
		std::vector<glm::vec3> secondRun;
		std::vector<float> firstVelocities;
		std::vector<float> secondVelocities;
		float contactStep = -1.0f;

		for (int run = 0; run < 2; ++run)
		{
			auto scene = Basalt::CreateRef<Basalt::Scene>("Physics");
			Basalt::PhysicsSettings settings;
			Basalt::PhysicsSystem physics(scene.get(), settings);
			REQUIRE_MESSAGE(physics.Initialize().IsOk(), "the physics system did not initialise");

			MakeGround(*scene);
			const Basalt::Entity box =
				MakeBox(*scene, "Box", glm::vec3(0.0f, kStartY, 0.0f), glm::vec3(0.5f), Basalt::BodyType::Dynamic, 1.0f);
			physics.CreateBodiesForScene();
			REQUIRE_MESSAGE(physics.GetBodyCount() == 2, "the ground and the box did not both get a body");

			std::vector<glm::vec3>& positions = run == 0 ? firstRun : secondRun;
			std::vector<float>& speeds = run == 0 ? firstVelocities : secondVelocities;

			// Long enough for the fall and for the box to come to rest on the
			// ground: 1.43 s of fall plus a second of settling.
			for (int step = 1; step <= 150; ++step)
			{
				physics.FixedStep(kDt);
				const glm::vec3 position = PositionOf(box);
				positions.push_back(position);

				const Basalt::Result<glm::vec3> velocity = physics.GetLinearVelocity(box);
				REQUIRE_MESSAGE(velocity.IsOk(), "the falling box has no body");
				speeds.push_back(velocity.GetValue().y);

				if (run != 0 || contactStep >= 0.0f) continue;

				// Contact is the step where the ground starts holding the box up:
				// Jolt integrates velocity first and position second, so free fall
				// puts the centre at exactly `freeFall` below the start, and any
				// step above that has already been touched by a contact.
				const float elapsed = static_cast<float>(step) * kDt;
				const float freeFall = kGravity * kDt * kDt * static_cast<float>(step) * (static_cast<float>(step) + 1.0f) * 0.5f;
				const bool heldUp = position.y > kStartY - freeFall + 1e-4f;
				if (heldUp) contactStep = elapsed;
			}

			physics.Shutdown();
		}

		// --- Section 7.11: first contact at t = sqrt(2h/g) +/- one step. ---
		CHECK_MESSAGE(contactStep > 0.0f, "the box never reached the ground");
		const std::string contactMessage =
			"the box reached the ground at " + std::to_string(contactStep) + " s, expected " + std::to_string(expectedContact);
		CHECK_MESSAGE(CloseTo(contactStep, expectedContact, 2.0f * kDt), contactMessage);

		// --- And it rests there: the centre at its half-extent above the ground,
		// not moving. ---
		REQUIRE_MESSAGE(firstRun.size() == 150, "the run did not step 150 times");
		CHECK_MESSAGE(Within(firstRun.back().y, kRestY, 0.05f), "the box did not come to rest on the ground");
		const bool stayedOnAxis = Within(firstRun.back().x, 0.0f, 0.01f) && Within(firstRun.back().z, 0.0f, 0.01f);
		CHECK_MESSAGE(stayedOnAxis, "the box slid sideways while it fell");
		CHECK_MESSAGE(std::fabs(firstVelocities.back()) < 0.05f, "the resting box is still moving");

		// --- Section 7.11: a second run gives bit-identical positions every
		// step. Compared bit for bit, not approximately: a simulation that is
		// not deterministic cannot be replayed by a script. ---
		REQUIRE_MESSAGE(secondRun.size() == firstRun.size(), "the two runs stepped a different number of times");
		bool identical = true;
		int firstDifference = -1;
		for (size_t i = 0; i < firstRun.size(); ++i)
		{
			const bool same = firstRun[i].x == secondRun[i].x && firstRun[i].y == secondRun[i].y && firstRun[i].z == secondRun[i].z &&
				firstVelocities[i] == secondVelocities[i];
			if (!same && firstDifference < 0) firstDifference = static_cast<int>(i);
			identical = identical && same;
		}
		const std::string divergenceMessage = "the second run diverged from the first, at step " + std::to_string(firstDifference);
		CHECK_MESSAGE(identical, divergenceMessage);
	}

	TEST_CASE("Physics: force modes")
	{
		JoltGlobals globals;

		auto scene = Basalt::CreateRef<Basalt::Scene>("Physics");
		Basalt::PhysicsSettings settings;
		// Section 7.11's row puts the bodies in zero gravity, so nothing but the
		// force acts on them.
		settings.Gravity = glm::vec3(0.0f);
		Basalt::PhysicsSystem physics(scene.get(), settings);
		REQUIRE_MESSAGE(physics.Initialize().IsOk(), "the physics system did not initialise");

		// Section 7.11's ground, created first so that nothing lands on it: the
		// bodies below are 5 m above it and 20 m apart from each other, so no
		// contact can change a velocity this case is measuring.
		const Basalt::Entity ground = MakeGround(*scene);

		// --- Impulse: an immediate change of velocity, in m/s whatever the
		// mass. ---
		const Basalt::Entity impulsive =
			MakeBox(*scene, "Impulse", glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(0.5f), Basalt::BodyType::Dynamic, 2.0f);
		physics.CreateBody(impulsive);
		REQUIRE_MESSAGE(physics.GetLinearVelocity(impulsive).IsOk(), "the impulse body has no body");
		CHECK_MESSAGE(Within(physics.GetLinearVelocity(impulsive).ValueOr(glm::vec3()), glm::vec3(0.0f), 1e-4f),
			"a body at rest does not read zero velocity");

		const Basalt::Result<void> impulse = physics.AddForce(impulsive, glm::vec3(2.0f, 0.0f, 0.0f), Basalt::ForceMode::Impulse);
		CHECK_MESSAGE(impulse.IsOk(), "AddForce with Impulse failed");
		// 2 kg x 1 m/s of impulse would be 0.5 m/s; the impulse here is 2 Ns on a
		// 2 kg body, so 1 m/s.
		CHECK_MESSAGE(Within(physics.GetLinearVelocity(impulsive).ValueOr(glm::vec3()), glm::vec3(1.0f, 0.0f, 0.0f), 1e-4f),
			"an impulse did not change the velocity by impulse/mass");

		// --- Force: accumulated over the next step only, so the velocity change
		// is F/m x dt. ---
		const Basalt::Entity pushed =
			MakeBox(*scene, "Pushed", glm::vec3(20.0f, 5.0f, 0.0f), glm::vec3(0.5f), Basalt::BodyType::Dynamic, 4.0f);
		physics.CreateBody(pushed);
		// 40 N on 4 kg for one step is 10 m/s^2, so 10 x dt m/s.
		CHECK_MESSAGE(
			physics.AddForce(pushed, glm::vec3(40.0f, 0.0f, 0.0f), Basalt::ForceMode::Force).IsOk(), "AddForce with Force failed");
		CHECK_MESSAGE(Within(physics.GetLinearVelocity(pushed).ValueOr(glm::vec3()), glm::vec3(0.0f), 1e-4f),
			"a force acts before the step it was queued for");
		physics.FixedStep(kDt);
		const glm::vec3 oneStep = physics.GetLinearVelocity(pushed).ValueOr(glm::vec3());
		const std::string oneStepMessage = "a force did not change the velocity by F/m x dt: " + std::to_string(oneStep.x);
		CHECK_MESSAGE(Within(oneStep, glm::vec3(10.0f * kDt, 0.0f, 0.0f), 1e-3f), oneStepMessage);
		// Section 7.7: Jolt clears the accumulated forces after the step, so the
		// force acts during the next step only and a second step adds nothing.
		physics.FixedStep(kDt);
		const glm::vec3 twoSteps = physics.GetLinearVelocity(pushed).ValueOr(glm::vec3());
		const std::string twoStepsMessage = "a force acted for more than the one step it was queued for: " + std::to_string(twoSteps.x);
		CHECK_MESSAGE(Within(twoSteps, glm::vec3(10.0f * kDt, 0.0f, 0.0f), 1e-3f), twoStepsMessage);

		// --- Acceleration and VelocityChange: the same result for two different
		// masses. ---
		const Basalt::Entity light =
			MakeBox(*scene, "Light", glm::vec3(40.0f, 5.0f, 0.0f), glm::vec3(0.5f), Basalt::BodyType::Dynamic, 1.0f);
		const Basalt::Entity heavy =
			MakeBox(*scene, "Heavy", glm::vec3(60.0f, 5.0f, 0.0f), glm::vec3(0.5f), Basalt::BodyType::Dynamic, 8.0f);
		physics.CreateBody(light);
		physics.CreateBody(heavy);

		CHECK_MESSAGE(Within(physics.GetMass(light).ValueOr(0.0f), 1.0f, 1e-3f), "the light body's mass is not what it was set to");
		CHECK_MESSAGE(Within(physics.GetMass(heavy).ValueOr(0.0f), 8.0f, 1e-3f), "the heavy body's mass is not what it was set to");

		CHECK_MESSAGE(physics.AddForce(light, glm::vec3(5.0f, 0.0f, 0.0f), Basalt::ForceMode::Acceleration).IsOk(), "Acceleration failed");
		CHECK_MESSAGE(physics.AddForce(heavy, glm::vec3(5.0f, 0.0f, 0.0f), Basalt::ForceMode::Acceleration).IsOk(), "Acceleration failed");
		CHECK_MESSAGE(
			physics.AddForce(light, glm::vec3(0.0f, 2.0f, 0.0f), Basalt::ForceMode::VelocityChange).IsOk(), "VelocityChange failed");
		CHECK_MESSAGE(
			physics.AddForce(heavy, glm::vec3(0.0f, 2.0f, 0.0f), Basalt::ForceMode::VelocityChange).IsOk(), "VelocityChange failed");

		physics.FixedStep(kDt);
		const glm::vec3 lightVelocity = physics.GetLinearVelocity(light).ValueOr(glm::vec3());
		const glm::vec3 heavyVelocity = physics.GetLinearVelocity(heavy).ValueOr(glm::vec3());
		const glm::vec3 expected = glm::vec3(5.0f * kDt, 2.0f, 0.0f);
		const std::string lightMessage =
			"the light body's velocity is " + std::to_string(lightVelocity.x) + ", " + std::to_string(lightVelocity.y);
		const std::string heavyMessage =
			"the heavy body's velocity is " + std::to_string(heavyVelocity.x) + ", " + std::to_string(heavyVelocity.y);
		CHECK_MESSAGE(Within(lightVelocity, expected, 1e-3f), lightMessage);
		CHECK_MESSAGE(Within(heavyVelocity, expected, 1e-3f), heavyMessage);
		CHECK_MESSAGE(Within(lightVelocity, heavyVelocity, 1e-6f),
			"Acceleration and VelocityChange depend on the mass, so they are not mass independent");

		// --- Section 7.7: the operations that only a dynamic body has answer an
		// error on anything else, and a body-less entity answers `PhysicsNoBody`.
		physics.CreateBody(ground);
		const bool staticForceRefused = physics.AddForce(ground, glm::vec3(1.0f, 0.0f, 0.0f), Basalt::ForceMode::Impulse).GetError().Code ==
			Basalt::ErrorCode::PhysicsWrongMotionType;
		const bool staticVelocityRefused =
			physics.SetLinearVelocity(ground, glm::vec3(1.0f, 0.0f, 0.0f)).GetError().Code == Basalt::ErrorCode::PhysicsWrongMotionType;
		CHECK_MESSAGE(staticForceRefused, "a force on a static body did not answer PhysicsWrongMotionType");
		CHECK_MESSAGE(staticVelocityRefused, "setting a static body's velocity did not answer PhysicsWrongMotionType");
		CHECK_MESSAGE(Within(physics.GetLinearVelocity(ground).ValueOr(glm::vec3(1.0f)), glm::vec3(0.0f), 1e-6f),
			"a static body did not read a zero velocity");
		CHECK_MESSAGE(physics.MovePosition(ground, glm::vec3(1.0f)).GetError().Code == Basalt::ErrorCode::PhysicsWrongMotionType,
			"MovePosition on a static body did not answer PhysicsWrongMotionType");
		CHECK_MESSAGE(physics.AddForce(Basalt::Entity{}, glm::vec3(1.0f), Basalt::ForceMode::Impulse).GetError().Code ==
				Basalt::ErrorCode::PhysicsNoBody,
			"an operation on a body-less entity did not answer PhysicsNoBody");

		physics.Shutdown();
	}

	TEST_CASE("Physics: kinematic push")
	{
		JoltGlobals globals;

		auto scene = Basalt::CreateRef<Basalt::Scene>("Physics");
		Basalt::PhysicsSettings settings;
		settings.Gravity = glm::vec3(0.0f, -kGravity, 0.0f);
		Basalt::PhysicsSystem physics(scene.get(), settings);
		REQUIRE_MESSAGE(physics.Initialize().IsOk(), "the physics system did not initialise");

		// A kinematic platform whose top face is at y = 0.25, and a dynamic box
		// resting on it.
		const Basalt::Entity platform =
			MakeBox(*scene, "Platform", glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(2.0f, 0.25f, 2.0f), Basalt::BodyType::Kinematic, 1.0f);
		Basalt::Entity crate = MakeBox(*scene, "Crate", glm::vec3(0.0f, 0.75f, 0.0f), glm::vec3(0.5f), Basalt::BodyType::Dynamic, 1.0f);
		// A platform gripping its crate: friction above one, so the friction force
		// brings the crate up to the platform's speed well inside the sixty steps
		// instead of lagging behind it by the whole run.
		crate.GetComponent<Basalt::BoxColliderComponent>().Friction = 4.0f;
		physics.CreateBody(platform);
		physics.CreateBody(crate);
		CHECK_MESSAGE(physics.FindBodyRecord(platform)->MotionType == static_cast<uint8_t>(JPH::EMotionType::Kinematic),
			"the platform is not a Kinematic body");

		// Let the box settle onto the platform before it starts moving, so the
		// measurement is of the push and not of the landing.
		for (int step = 0; step < 30; ++step)
			physics.FixedStep(kDt);
		const glm::vec3 before = PositionOf(crate);
		CHECK_MESSAGE(Within(before.y, 0.75f, 0.05f), "the box did not settle on the platform");

		// Section 7.11: 1 m along +X over 60 steps, a `MovePosition` per step.
		for (int step = 1; step <= 60; ++step)
		{
			const float target = static_cast<float>(step) / 60.0f;
			CHECK_MESSAGE(physics.MovePosition(platform, glm::vec3(target, 0.0f, 0.0f)).IsOk(), "MovePosition on a kinematic body failed");
			physics.FixedStep(kDt);
		}

		const glm::vec3 after = PositionOf(crate);
		const std::string carriedMessage =
			"the platform carried the box " + std::to_string(after.x - before.x) + " m, expected 1 m +/- 0.05";
		CHECK_MESSAGE(Within(after.x - before.x, 1.0f, 0.05f), carriedMessage);
		CHECK_MESSAGE(Within(after.y, before.y, 0.05f), "the platform shook the box off its height");
		CHECK_MESSAGE(Within(after.z, before.z, 0.05f), "the platform pushed the box sideways");

		// Nothing steps past here. Section 7.4.2 step 3 sends a kinematic body
		// with no pending target back to the entity's current world transform, and
		// this platform's ECS transform was never written (step 6 pulls dynamic
		// bodies only), so the platform would jump back to the origin and throw
		// the crate. What the spec promises is the carry above.

		physics.Shutdown();
	}

	TEST_CASE("Physics: teleport")
	{
		JoltGlobals globals;

		auto scene = Basalt::CreateRef<Basalt::Scene>("Physics");
		Basalt::PhysicsSettings settings;
		Basalt::PhysicsSystem physics(scene.get(), settings);
		REQUIRE_MESSAGE(physics.Initialize().IsOk(), "the physics system did not initialise");

		const Basalt::Entity box = MakeBox(*scene, "Box", glm::vec3(0.0f, 20.0f, 0.0f), glm::vec3(0.5f), Basalt::BodyType::Dynamic, 1.0f);
		physics.CreateBody(box);

		// Let it fall so that the write happens to a body with a velocity.
		for (int step = 0; step < 30; ++step)
			physics.FixedStep(kDt);
		const glm::vec3 falling = physics.GetLinearVelocity(box).ValueOr(glm::vec3());
		CHECK_MESSAGE(falling.y < -1.0f, "the box is not falling before the write");

		// Section 7.4.1: a write to `Transform.Translation` queues a teleport,
		// which section 7.4.2 step 2 applies at the start of the next step.
		box.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(5.0f, 10.0f, 0.0f);
		physics.NotifyTransformChanged(box);
		physics.FixedStep(kDt);

		const glm::vec3 teleported = PositionOf(box);
		const bool movedAcross = Within(teleported.x, 5.0f, 0.05f) && Within(teleported.z, 0.0f, 0.05f);
		CHECK_MESSAGE(movedAcross, "the body was not moved to the written position");
		// The body fell for one more step's worth of time from where it was
		// written, so its y is just below the written 10 m.
		const bool startedAtWrittenHeight = teleported.y <= 10.0f && teleported.y > 10.0f - kGravity * kDt;
		CHECK_MESSAGE(startedAtWrittenHeight, "the body did not start from the written height");

		// Section 13.3's row: no accumulated velocity from the jump. The teleport
		// moves the body without touching its velocity, so the only change is the
		// gravity this step added.
		const glm::vec3 after = physics.GetLinearVelocity(box).ValueOr(glm::vec3());
		const std::string velocityMessage = "the teleport changed the body's velocity: " + std::to_string(after.y) + " expected " +
			std::to_string(falling.y - kGravity * kDt);
		CHECK_MESSAGE(CloseTo(after.y, falling.y - kGravity * kDt, 1e-3f), velocityMessage);

		// --- Section 7.4.1: a static descendant is teleported with its parent,
		// while a dynamic one is not, because physics owns its pose. ---
		Basalt::Entity shelf = scene->CreateEntity("Shelf");
		shelf.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(3.0f, 2.0f, 0.0f);
		Basalt::BoxColliderComponent shelfCollider = shelf.AddComponent<Basalt::BoxColliderComponent>();
		shelfCollider.HalfExtents = glm::vec3(1.0f, 0.1f, 1.0f);
		// The ledge is the shelf's child, so the shelf's write drags it too.
		Basalt::Entity ledge = scene->CreateEntity("Ledge", shelf);
		ledge.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(0.0f, -1.0f, 0.0f);
		Basalt::BoxColliderComponent ledgeCollider = ledge.AddComponent<Basalt::BoxColliderComponent>();
		ledgeCollider.HalfExtents = glm::vec3(0.5f, 0.1f, 0.5f);
		physics.CreateBody(shelf);
		physics.CreateBody(ledge);
		CHECK_MESSAGE(
			physics.FindBodyRecord(shelf)->MotionType == static_cast<uint8_t>(JPH::EMotionType::Static), "the shelf is not a Static body");

		// The shelf moves 1 m along +X, which drags its static child with it.
		shelf.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(4.0f, 2.0f, 0.0f);
		physics.NotifyTransformChanged(shelf);
		physics.FixedStep(kDt);
		// The ledge keeps its local transform; what follows its parent is its
		// world position.
		const float ledgeWorldX = scene->GetWorldTransform(ledge)[3].x;
		const std::string ledgeMessage = "the static child did not follow its parent: " + std::to_string(ledgeWorldX);
		CHECK_MESSAGE(Within(ledgeWorldX, 4.0f, 0.01f), ledgeMessage);

		// The dynamic box is not dragged by anyone: its own write teleports it,
		// and nothing else does.
		const glm::vec3 boxBefore = PositionOf(box);
		physics.FixedStep(kDt);
		const bool stillFalling = PositionOf(box).x != boxBefore.x || PositionOf(box).y != boxBefore.y;
		CHECK_MESSAGE(stillFalling, "the dynamic box stopped moving, so the pull is not writing it");

		// --- Section 7.4.2 step 2: a transform with a NaN in it is refused with
		// one `Error` per entity and the body stays where it is. ---
		box.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f);
		physics.NotifyTransformChanged(box);
		physics.FixedStep(kDt);
		CHECK_MESSAGE(std::isfinite(PositionOf(box).x), "a non-finite transform was written into the body");

		physics.Shutdown();
	}

	TEST_CASE("Physics: runtime change")
	{
		JoltGlobals globals;

		auto scene = Basalt::CreateRef<Basalt::Scene>("Physics");
		Basalt::PhysicsSettings settings;
		// Zero gravity, so the box keeps the velocity it is given and the only
		// thing a step can do is move it.
		settings.Gravity = glm::vec3(0.0f);
		Basalt::PhysicsSystem physics(scene.get(), settings);
		REQUIRE_MESSAGE(physics.Initialize().IsOk(), "the physics system did not initialise");

		const Basalt::Entity box = MakeBox(*scene, "Box", glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.5f), Basalt::BodyType::Dynamic, 1.0f);
		physics.CreateBody(box);
		CHECK_MESSAGE(physics.AddForce(box, glm::vec3(3.0f, 0.0f, 0.0f), Basalt::ForceMode::VelocityChange).IsOk(),
			"the box was not given its velocity");
		const Basalt::BodyId before = physics.FindBodyRecord(box)->JoltBodyId;
		CHECK_MESSAGE(before != 0, "the box has no Jolt body");

		// Section 7.3.6: a collider's dimension is a `Recreate`, and it is applied
		// at the start of the next fixed step, not immediately.
		box.GetComponent<Basalt::BoxColliderComponent>().HalfExtents = glm::vec3(1.5f);
		physics.MarkBodyChanged(box, Basalt::BodyChange::Recreate);
		physics.FixedStep(kDt);

		CHECK_MESSAGE(physics.FindBodyRecord(box)->JoltBodyId != before, "the body was not recreated");
		// Section 7.11's row: the velocity survives the recreate.
		const glm::vec3 velocity = physics.GetLinearVelocity(box).ValueOr(glm::vec3());
		const std::string velocityMessage = "the recreated body did not keep its velocity: " + std::to_string(velocity.x);
		CHECK_MESSAGE(Within(velocity, glm::vec3(3.0f, 0.0f, 0.0f), 1e-3f), velocityMessage);
		// And it moved at that velocity, which is the recreate happening before
		// the step rather than after it.
		CHECK_MESSAGE(Within(PositionOf(box).x, 3.0f * kDt, 0.02f), "the recreated body did not move at its velocity");

		// --- Section 7.3.6's Properties flag changes the body without rebuilding
		// it: the mass is scaled and the body id is the same. ---
		const Basalt::BodyId propertiesId = physics.FindBodyRecord(box)->JoltBodyId;
		box.GetComponent<Basalt::RigidBodyComponent>().Mass = 4.0f;
		physics.MarkBodyChanged(box, Basalt::BodyChange::Properties);
		physics.FixedStep(kDt);
		CHECK_MESSAGE(physics.FindBodyRecord(box)->JoltBodyId == propertiesId, "a Properties change rebuilt the body");
		CHECK_MESSAGE(Within(physics.GetMass(box).ValueOr(0.0f), 4.0f, 1e-2f), "the mass was not scaled to the component's value");
		// Section 7.7: setting the mass writes the component too, so the two
		// agree without a change being queued.
		CHECK_MESSAGE(physics.SetMass(box, 2.0f).IsOk(), "SetMass failed");
		CHECK_MESSAGE(Within(box.GetComponent<Basalt::RigidBodyComponent>().Mass, 2.0f, 1e-6f), "SetMass did not write RigidBody.Mass");
		CHECK_MESSAGE(Within(physics.GetMass(box).ValueOr(0.0f), 2.0f, 1e-2f), "SetMass did not scale the body's mass");

		// --- The new size is really the body's: a bigger box rests higher on the
		// same ground. This is what a recreate that kept the old shape would fail.
		auto gravityScene = Basalt::CreateRef<Basalt::Scene>("Physics");
		Basalt::PhysicsSystem gravity(gravityScene.get(), Basalt::PhysicsSettings{});
		REQUIRE_MESSAGE(gravity.Initialize().IsOk(), "the second physics system did not initialise");
		MakeGround(*gravityScene);
		const Basalt::Entity tall =
			MakeBox(*gravityScene, "Tall", glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(0.5f), Basalt::BodyType::Dynamic, 1.0f);
		gravity.CreateBodiesForScene();

		for (int step = 0; step < 180; ++step)
			gravity.FixedStep(kDt);
		CHECK_MESSAGE(Within(PositionOf(tall).y, 0.5f, 0.05f), "the small box did not rest at its own height");

		tall.GetComponent<Basalt::BoxColliderComponent>().HalfExtents = glm::vec3(1.5f);
		tall.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(0.0f, 5.0f, 0.0f);
		gravity.MarkBodyChanged(tall, Basalt::BodyChange::Recreate);
		gravity.NotifyTransformChanged(tall);
		for (int step = 0; step < 180; ++step)
			gravity.FixedStep(kDt);
		const std::string restMessage = "the recreated body did not take the new size: it rests at " + std::to_string(PositionOf(tall).y);
		CHECK_MESSAGE(Within(PositionOf(tall).y, 1.5f, 0.05f), restMessage);

		gravity.Shutdown();
		physics.Shutdown();
	}
}
