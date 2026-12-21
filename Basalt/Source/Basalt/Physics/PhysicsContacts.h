// 07-Physics.md section 7.2's contact types: what a body pair touching means to
// the rest of the engine.
//
// Deliberately free of Jolt. A `PhysicsContactEvent` is addressed to one entity
// and is handed to `ScriptEngine::DispatchContactEvents`, and neither the scene
// nor the script layer may name a physics library (02-RepoAndBuild.md 2.2).

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Physics/PhysicsBody.h"
#include "glm/glm.hpp"

#include <cstdint>

namespace Basalt
{
	// One contact event, addressed to one receiver. Section 7.2's table.
	struct PhysicsContactEvent
	{
		enum class EventType : uint8_t
		{
			CollisionEnter = 0,
			CollisionExit = 1,
			TriggerEnter = 2,
			TriggerExit = 3,
		};

		EventType Type = EventType::CollisionEnter;
		// The entity whose callback receives this event.
		UUID EntityA{};
		// The "other" entity.
		UUID EntityB{};
		// Enter only: the world-space contact point, metres.
		glm::vec3 Point{ 0.0f };
		// Enter only: the world-space normal pointing from B towards A.
		glm::vec3 Normal{ 0.0f };
		// Enter only: the estimated impulse magnitude, N s (section 7.4.4 step 3).
		float Impulse = 0.0f;
	};

	// Section 7.2.3's `m_PairRefCounts` key: the two bodies' Jolt packed ids,
	// smaller first, so a pair has one key whichever way Jolt handed it over.
	struct BodyPairKey
	{
		uint32_t First = 0;
		uint32_t Second = 0;

		auto operator<=>(const BodyPairKey&) const = default;
	};

	// The key of two packed body ids, ordered.
	[[nodiscard]] BodyPairKey MakeBodyPairKey(BodyId first, BodyId second);
} // namespace Basalt
