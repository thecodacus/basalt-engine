// Conversions between the engine's math types and Jolt's, 07-Physics.md.
//
// This is the only header in the engine that names a Jolt type. Every other
// folder converts through it, which is what keeps a Jolt include out of the
// rest of the engine: 07-Physics.md's rule is that no folder outside
// `Physics/` includes a Jolt header, and a header that a caller must see
// would break that rule the moment it named `JPH::Vec3`.
//
// The conversions are exact for the types that matter: `glm::vec3` and
// `JPH::Vec3` are both three floats, and `glm::quat` and `JPH::Quat` are both
// x, y, z, w. What is *not* the same is the coordinate convention -- Jolt is
// right-handed with +Y up, like the engine -- and the angle unit, which is
// degrees everywhere in the engine and radians everywhere in Jolt. The
// conversion functions here do neither conversion, because neither is theirs
// to do: the caller that reads a component converts degrees to radians, and
// the caller that reads a transform passes it through untouched.

#pragma once

#include "Basalt/Core/Base.h"
#include "glm/glm.hpp"
#include "glm/gtc/quaternion.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/Math/Quat.h>
#include <Jolt/Math/Vec3.h>

namespace Basalt
{
	[[nodiscard]] inline JPH::Vec3 ToJolt(const glm::vec3& value)
	{
		return JPH::Vec3{ value.x, value.y, value.z };
	}

	[[nodiscard]] inline glm::vec3 ToGlm(const JPH::Vec3& value)
	{
		return glm::vec3{ value.GetX(), value.GetY(), value.GetZ() };
	}

	// There is no double-precision pair: 02-RepoAndBuild.md builds Jolt with
	// DOUBLE_PRECISION off, so `JPH::RVec3` *is* `JPH::Vec3` and a second
	// overload would only make a call ambiguous.

	// `glm::quat` is x, y, z, w and so is `JPH::Quat`.
	[[nodiscard]] inline JPH::Quat ToJolt(const glm::quat& value)
	{
		return JPH::Quat{ value.x, value.y, value.z, value.w };
	}

	[[nodiscard]] inline glm::quat ToGlm(const JPH::Quat& value)
	{
		return glm::quat{ value.GetW(), value.GetX(), value.GetY(), value.GetZ() };
	}
} // namespace Basalt
