#include "Basalt/Renderer/FrustumCuller.h"

#include <cmath>

namespace Basalt::FrustumCulling
{
	Frustum BuildFrustum(const glm::mat4& viewProjection)
	{
		// Column i of the matrix is what section 6.4.5 calls row(i): the shader
		// multiplies the matrix by a column vector, so the rows of the algebra
		// are the columns of glm.
		const glm::vec4 row0(viewProjection[0][0], viewProjection[1][0], viewProjection[2][0], viewProjection[3][0]);
		const glm::vec4 row1(viewProjection[0][1], viewProjection[1][1], viewProjection[2][1], viewProjection[3][1]);
		const glm::vec4 row2(viewProjection[0][2], viewProjection[1][2], viewProjection[2][2], viewProjection[3][2]);
		const glm::vec4 row3(viewProjection[0][3], viewProjection[1][3], viewProjection[2][3], viewProjection[3][3]);

		Frustum frustum;
		// One entry per side of the volume. A plane keeps a point inside when
		// dot(n, p) + d >= 0, so the sign between row3 and rowN picks which of
		// the two sides it is.
		const glm::vec4 candidates[6] = { row3 + row0, row3 - row0, row3 + row1, row3 - row1, row3 - row2, row2 };
		for (int index = 0; index < 6; ++index)
		{
			const glm::vec3 normal(candidates[index].x, candidates[index].y, candidates[index].z);
			// A degenerate matrix would give a zero normal, which would divide
			// by zero and produce NaNs that then reject or accept everything;
			// the length test keeps a plane finite instead.
			const float length = glm::length(normal);
			frustum.Planes[index].Normal = length > 0.0f ? normal / length : glm::vec3(0.0f);
			frustum.Planes[index].Distance = length > 0.0f ? candidates[index].w / length : 0.0f;
		}
		return frustum;
	}

	AABB TransformAABB(const AABB& local, const glm::mat4& world)
	{
		const glm::vec3 center = glm::vec3(world * glm::vec4(local.Center, 1.0f));

		// The half-extent grows by the absolute value of the matrix: for each
		// world axis, the sum over local axes of |world[axis][local]| * e.
		glm::vec3 halfExtent{ 0.0f, 0.0f, 0.0f };
		for (int worldAxis = 0; worldAxis < 3; ++worldAxis)
		{
			float sum = 0.0f;
			for (int localAxis = 0; localAxis < 3; ++localAxis)
			{
				sum += std::abs(world[worldAxis][localAxis]) * local.HalfExtent[localAxis];
			}
			halfExtent[worldAxis] = sum;
		}
		return AABB{ center, halfExtent };
	}

	bool IntersectsAABB(const Frustum& frustum, const AABB& worldBox)
	{
		for (const Plane& plane : frustum.Planes)
		{
			const float centreDistance = glm::dot(plane.Normal, worldBox.Center) + plane.Distance;
			// The box's extent along the plane normal, which is the plane's
			// radius term. The normal is unit length, so the support is just
			// the half-extents dotted with |n|.
			const glm::vec3 absNormal(std::abs(plane.Normal.x), std::abs(plane.Normal.y), std::abs(plane.Normal.z));
			const float support = glm::dot(absNormal, worldBox.HalfExtent);
			if (centreDistance < -support)
			{
				return false;
			}
		}
		return true;
	}

	bool IntersectsSphere(const Frustum& frustum, const glm::vec3& center, float radius)
	{
		for (const Plane& plane : frustum.Planes)
		{
			// A sphere is outside when its centre lies farther than its radius
			// behind the plane.
			if (glm::dot(plane.Normal, center) + plane.Distance < -radius)
			{
				return false;
			}
		}
		return true;
	}
}
