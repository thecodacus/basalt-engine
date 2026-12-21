// Math helpers, docs/design/03-CoreSystems.md section 3.15.
//
// Only the transform decomposition is here so far: physics needs it (07
// section 7.3.2) and nothing else does yet. The Euler helpers of the same
// section arrive with the milestone that owns them, which keeps this file from
// claiming behaviour no test covers.

#pragma once

#include "glm/glm.hpp"
#include "glm/gtc/matrix_transform.hpp"
#include "glm/gtc/quaternion.hpp"

namespace Basalt::Math
{
	constexpr float Epsilon = 1e-6f;

	// Splits an affine TRS matrix into its three parts. Section 3.15's
	// algorithm: the translation is column 3, the scale is the length of each of
	// the first three columns with the sign of the determinant on X, and the
	// rotation is the normalised quaternion of the columns divided by their
	// scale.
	//
	// Returns false when any axis has a length below 1e-8, which is a collapsed
	// transform: then `outRotation` is identity and `outScale` holds the measured
	// lengths.
	[[nodiscard]] bool DecomposeTransform(
		const glm::mat4& transform, glm::vec3& outTranslation, glm::quat& outRotation, glm::vec3& outScale);

	// Section 3.15's comparisons. `Epsilon` is the default tolerance for the
	// quaternion overload; the scalars and vectors take `1e-5`.
	[[nodiscard]] bool NearlyEqual(float a, float b, float epsilon = 1e-5f);
	[[nodiscard]] bool NearlyEqual(const glm::vec3& a, const glm::vec3& b, float epsilon = 1e-5f);
} // namespace Basalt::Math
