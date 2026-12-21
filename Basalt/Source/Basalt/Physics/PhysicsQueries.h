// 07-Physics.md section 7.2's query result and section 7.6's query vocabulary.
//
// Deliberately free of Jolt, like `PhysicsContacts.h`: a `RaycastHit` names an
// `Entity`, and the scene and the script layer may not name a physics library
// (02-RepoAndBuild.md section 2.2).

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Scene/Entity.h"
#include "glm/glm.hpp"

#include <cstdint>

namespace Basalt
{
	// Section 7.6's query filter default: every named layer.
	inline constexpr uint32_t PhysicsAllLayers = 0xFFFFu;

	// One ray or shape-cast hit (section 7.2's table).
	struct RaycastHit
	{
		// The entity owning the hit body -- the character's entity for a
		// character's inner body.
		Entity HitEntity{};
		// World-space hit point, metres.
		glm::vec3 Point{ 0.0f };
		// World space, unit length, pointing away from the hit surface.
		glm::vec3 Normal{ 0.0f };
		// Metres from the cast's origin.
		float Distance = 0.0f;
	};
} // namespace Basalt
