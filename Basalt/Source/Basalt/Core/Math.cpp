#include "Math.h"

#include <cmath>

namespace Basalt::Math
{
	bool DecomposeTransform(const glm::mat4& transform, glm::vec3& outTranslation, glm::quat& outRotation, glm::vec3& outScale)
	{
		// Section 3.15 step 1: the translation is the last column.
		outTranslation = glm::vec3(transform[3]);

		// Step 2: each of the first three columns is one scaled axis.
		const glm::vec3 xAxis(transform[0]);
		const glm::vec3 yAxis(transform[1]);
		const glm::vec3 zAxis(transform[2]);

		glm::vec3 scale{ glm::length(xAxis), glm::length(yAxis), glm::length(zAxis) };
		const bool degenerate = scale.x < 1e-8f || scale.y < 1e-8f || scale.z < 1e-8f;

		// Step 3: a left-handed result is a mirrored transform, which the spec
		// represents as a negative X scale.
		if (glm::determinant(glm::mat3(transform)) < 0.0f) scale.x = -scale.x;

		if (degenerate)
		{
			// A collapsed axis has no direction to recover, so the rotation is
			// identity and the caller sees the measured lengths.
			outRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			outScale = scale;
			return false;
		}

		// Step 4: divide each axis by its signed scale and cast the rest.
		const glm::mat3 basis{ xAxis / scale.x, yAxis / scale.y, zAxis / scale.z };
		outRotation = glm::normalize(glm::quat_cast(basis));
		outScale = scale;
		return true;
	}
	bool NearlyEqual(float a, float b, float epsilon)
	{
		return std::abs(a - b) <= epsilon;
	}

	bool NearlyEqual(const glm::vec3& a, const glm::vec3& b, float epsilon)
	{
		return NearlyEqual(a.x, b.x, epsilon) && NearlyEqual(a.y, b.y, epsilon) && NearlyEqual(a.z, b.z, epsilon);
	}
} // namespace Basalt::Math
