// Section 6.8.7's selection and face projections. Both are pure: the choice of which
// point lights are shadowed and where the six faces of each look are functions of the
// light and the preset alone, so the renderer cannot end up drawing into a layer the
// shader is not told to read.

#include "Basalt/Renderer/PointShadows.h"

#include "Basalt/Math/Projection.h"

#include <algorithm>

namespace Basalt
{
	PointShadowLayout SelectPointShadows(const std::vector<PointShadowRequest>& requests, uint32_t cap)
	{
		PointShadowLayout layout;
		if (cap == 0u)
		{
			for (const PointShadowRequest& request : requests)
			{
				layout.Unshadowed.push_back(request.LightIndex);
			}
			return layout;
		}

		// A copy, sorted: the caller keeps its own order, and two lights of equal
		// importance keep theirs too, so a frame is reproducible.
		std::vector<PointShadowRequest> ordered = requests;
		std::stable_sort(ordered.begin(), ordered.end(),
			[](const PointShadowRequest& left, const PointShadowRequest& right) { return left.Importance > right.Importance; });

		for (uint32_t index = 0; index < ordered.size(); ++index)
		{
			if (index < cap)
			{
				layout.Shadowed.push_back(ordered[index]);
			}
			else
			{
				layout.Unshadowed.push_back(ordered[index].LightIndex);
			}
		}
		return layout;
	}

	glm::mat4 BuildPointFaceViewProjection(Math::CubeFace face, const glm::vec3& lightPosition, float range)
	{
		// Section 6.8.7: rows (right, up, -forward) with the translation
		// -dot(row, lightPosition), which is Math::CubeFaceViewMatrix with the light
		// moved to the origin. The determinant is -1 for all six faces (6.1.4), which
		// is why the point-shadow pipelines flip the front-face winding.
		const glm::mat4 rotation = Math::CubeFaceViewMatrix(face);
		glm::mat4 view = rotation;
		// glm is column-major, so a row of the matrix is a column of the transpose:
		// row i is (m[0][i], m[1][i], m[2][i]).
		for (int row = 0; row < 3; ++row)
		{
			const glm::vec3 axis(rotation[0][row], rotation[1][row], rotation[2][row]);
			view[3][row] = -glm::dot(axis, lightPosition);
		}

		// A 90-degree field of view: the six faces of a cube tile the sphere exactly,
		// so no face may be wider than its neighbour's.
		const float nearClip = PointShadowNearClip(range);
		return Math::PerspectiveReversedZ(1.5707963267948966f, 1.0f, nearClip, range) * view;
	}
} // namespace Basalt
