// 07-Physics.md section 7.2: what a body is, as far as the engine is concerned.
//
// The record holds no Jolt type. `PhysicsSystem.h` is included by
// `Application.cpp`, and Jolt may only be named inside `Physics/`
// (02-RepoAndBuild.md section 2.2's dependency list is a property of the
// library, but a header pulled into Core should not drag a simulation library's
// include paths into it). So the body id is Jolt's own packed index and
// sequence number, which Jolt's `BodyID` is constructed from again wherever a
// real `BodyID` is needed.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/UUID.h"
#include "glm/glm.hpp"
#include "glm/gtc/quaternion.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace Basalt
{
	// `JPH::BodyID::GetIndexAndSequenceNumber()` is Jolt's own packed id: the
	// body index in the low 23 bits and the sequence number above it. Copied
	// into one word so a record can be stored, copied and compared without Jolt,
	// and turned back into a `JPH::BodyID` where one is needed.
	using BodyId = uint32_t;

	// Section 7.2's record. Everything here is read by the sync or the event
	// path and written by the body path; the two never both own a field.
	struct PhysicsBodyRecord
	{
		// Jolt's packed body id, kept by value. Not named `BodyId` like the
		// section 7.2 record's field, because a member that repeats its own type
		// is a `-Wchanges-meaning` error on GCC.
		BodyId JoltBodyId = 0;
		// 0 while the record exists without a body, which cannot happen: a
		// record is only ever filed with the id Jolt handed out.
		// `JPH::EMotionType` as its enumerator value. The engine's `BodyType`
		// maps onto it and back; storing the enumerator keeps this header Jolt
		// free while keeping the value unambiguous.
		uint8_t MotionType = 0;
		// `IDComponent::CreationIndex` (section 7.3.4), for deterministic
		// ordering where the body id would depend on Jolt's free list.
		uint64_t CreationIndex = 0;
		// The entity's entt integral value. Section 7.2's record does not list
		// it, but §7.3.5 step 4 has to erase the entity from `m_BodyToEntity`
		// and the reverse map is not searchable by body id without it.
		uint64_t EntityKey = 0;
		// Section 7.2: a sensor's contacts report events only, and the trigger
		// path reads this instead of asking Jolt.
		bool IsSensor = false;
		// The entity's UUID. Section 7.2's record does not list it and neither does
		// the entity key: a contact event is addressed by UUID (section 7.2's
		// `PhysicsContactEvent`), and the pair the events are built from is keyed by
		// body id, so the UUID has to travel with the record rather than be looked
		// up through an `Entity` this folder cannot rebuild from a key.
		UUID Uuid{};
		// The first collider's restitution, for the impulse estimate of section
		// 7.4.4 step 3. Jolt keeps the body's own copy, but the listener that reads
		// it runs on a worker thread where the record is not reachable.
		float Restitution = 0.0f;
		// Section 7.3.1: an inactive entity's body leaves the simulation without
		// being destroyed, so it stays resolvable and `InSimulation` says which.
		bool InSimulation = true;
		// Section 7.2: the world scale the shape was built with, so a scale
		// change can be recognised and the body rebuilt.
		glm::vec3 BuiltScale{ 1.0f, 1.0f, 1.0f };
		// Section 7.2: the velocities a teleport saves, because teleporting a
		// body with a velocity keeps or clears it depending on the force mode.
		glm::vec3 SavedLinearVelocity{ 0.0f };
		glm::vec3 SavedAngularVelocity{ 0.0f };
		// Section 7.4.1's `m_TeleportQueued`, held here rather than beside the
		// queue so that the queue's element type stays the entity key.
		bool TeleportQueued = false;
		// Section 7.4.2 step 3: the pending kinematic targets. One slot each
		// rather than a queue, because a target written twice in the same step is
		// the same single move, and because the newest is the one that is used.
		std::optional<glm::vec3> PendingMovePosition;
		std::optional<glm::quat> PendingMoveRotation;
	};

	// The id in the form that appears in logs and in `Docs/AgentCommands.md`:
	// the index and sequence number as two decimal numbers.
	[[nodiscard]] std::string BodyIdToString(BodyId bodyId);
} // namespace Basalt
