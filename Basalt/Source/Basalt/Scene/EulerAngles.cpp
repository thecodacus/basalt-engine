#include "EulerAngles.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>

namespace Basalt
{
	namespace
	{
		// Section 5.3.1 asks for yaw and roll in (-180, 180], and `atan2` answers in
		// [-180, 180]: the one angle it returns as -180 is the one the spec writes 180.
		float InSignedHalfTurn(float degrees)
		{
			return degrees <= -180.0f ? 180.0f : degrees;
		}
	} // namespace

	glm::quat QuatFromEulerDegrees(const glm::vec3 degrees)
	{
		const glm::vec3 radians = glm::radians(degrees);
		// Section 5.3.1's composition, written out rather than left to a library's own
		// convention: yaw about +Y last, pitch about +X, roll about +Z first.
		return glm::angleAxis(radians.y, glm::vec3(0.0f, 1.0f, 0.0f)) * glm::angleAxis(radians.x, glm::vec3(1.0f, 0.0f, 0.0f)) *
			glm::angleAxis(radians.z, glm::vec3(0.0f, 0.0f, 1.0f));
	}

	glm::vec3 EulerDegreesFromQuat(const glm::quat rotation)
	{
		// The inverse of the product above. Writing R = Ry(yaw) Rx(pitch) Rz(roll) out
		// by hand gives R12 = -sin(pitch), R02 = sin(yaw) cos(pitch), R22 = cos(yaw)
		// cos(pitch), R10 = sin(roll) cos(pitch) and R11 = cos(roll) cos(pitch); GLM
		// stores a matrix by column, so (row, column) is m[column][row].
		const glm::mat3 matrix(glm::mat3_cast(rotation));

		const float sinPitch = glm::clamp(-matrix[2][1], -1.0f, 1.0f);
		const float pitch = std::asin(sinPitch);

		float yaw = 0.0f;
		float roll = 0.0f;
		// cos(pitch) is zero only at the poles, where yaw and roll are one number and
		// only their sum is determined; there the roll is taken as zero.
		if (std::sqrt(1.0f - sinPitch * sinPitch) > 1.0e-6f)
		{
			yaw = glm::degrees(std::atan2(matrix[2][0], matrix[2][2]));
			roll = glm::degrees(std::atan2(matrix[0][1], matrix[1][1]));
		}
		else
		{
			yaw = glm::degrees(std::atan2(-matrix[0][2], matrix[0][0]));
		}

		return glm::vec3(glm::degrees(pitch), InSignedHalfTurn(yaw), InSignedHalfTurn(roll));
	}
} // namespace Basalt
