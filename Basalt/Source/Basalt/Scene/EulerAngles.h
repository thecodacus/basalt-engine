// The Euler-angle convention of docs/design/05-ECS-Scene.md section 5.3.1.
//
// One pair of functions, because section 5.3.1 says the convention is "used by
// EulerAngles, Quat.Euler, the inspector and RPC" -- four readers of one rule,
// and a rule with two implementations is two answers.

#pragma once

#include <glm/glm.hpp>

namespace Basalt
{
	// The quaternion section 5.3.1's triple describes: pitch about +X, yaw about
	// +Y, roll about +Z, in degrees.
	[[nodiscard]] glm::quat QuatFromEulerDegrees(glm::vec3 degrees);
	// The triple the quaternion is. Pitch lands in [-90, 90] and yaw and roll in
	// (-180, 180], which is what section 5.3.1 asks of `GetEulerDegrees`.
	[[nodiscard]] glm::vec3 EulerDegreesFromQuat(glm::quat rotation);
} // namespace Basalt
