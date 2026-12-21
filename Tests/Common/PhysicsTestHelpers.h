// The scene helpers the physics cases share: the Jolt globals guard, the box and
// ground builders of 07-Physics.md section 7.11's preamble, and the tolerances
// the assertions are written with.
//
// doctest refuses `&&` and `||` inside a macro, so a compound expectation is
// computed into a `bool` here rather than written out in the case.

#pragma once

#include "Basalt/Physics/PhysicsSystem.h"
#include "Basalt/Scene/Scene.h"

#include <cmath>
#include <string_view>

namespace Basalt::Testing
{
	// Jolt's process-wide state, as in `PhysicsSystemTests.cpp`: one guard per
	// case, so a case that steps a simulation never runs without it.
	class JoltGlobals
	{
	public:
		JoltGlobals() { PhysicsSystem::InitializeGlobal(); }
		~JoltGlobals() { PhysicsSystem::ShutdownGlobal(); }
		JoltGlobals(const JoltGlobals&) = delete;
		JoltGlobals& operator=(const JoltGlobals&) = delete;
	};

	// Section 7.11's preamble: `FixedRate` 60, so one step is 1/60 s under
	// gravity of 9.81 m/s^2.
	inline constexpr float kDt = 1.0f / 60.0f;
	inline constexpr float kGravity = 9.81f;

	// A body's world position, which is what a pull writes back into the entity.
	// A scene with no parents has local and world coincide.
	inline glm::vec3 PositionOf(Basalt::Entity entity)
	{
		return entity.GetComponent<Basalt::TransformComponent>().Translation;
	}

	// A box body: `halfExtents` about the entity's origin, of the given motion
	// type. The damping and the restitution are zeroed so that a fall is the free
	// fall section 7.11 predicts and a landing is a landing rather than a bounce;
	// the defaults of 0.05 1/s and 0.5 would answer a different question.
	inline Basalt::Entity MakeBox(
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
	inline Basalt::Entity MakeGround(Basalt::Scene& scene)
	{
		Basalt::Entity ground = scene.CreateEntity("Ground");
		ground.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
		Basalt::BoxColliderComponent& collider = ground.AddComponent<Basalt::BoxColliderComponent>();
		collider.HalfExtents = glm::vec3(20.0f, 0.5f, 20.0f);
		collider.Friction = 0.8f;
		collider.Restitution = 0.0f;
		return ground;
	}

	inline bool Within(float value, float target, float tolerance)
	{
		return std::fabs(value - target) <= tolerance;
	}

	inline bool Within(const glm::vec3& value, const glm::vec3& target, float tolerance)
	{
		return Within(value.x, target.x, tolerance) && Within(value.y, target.y, tolerance) && Within(value.z, target.z, tolerance);
	}

	inline bool CloseTo(float a, float b, float tolerance)
	{
		return std::fabs(a - b) <= tolerance;
	}
} // namespace Basalt::Testing
