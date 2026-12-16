// Frustum culling, docs/design/06-Renderer.md section 6.4.5.
//
// Pure CPU maths, no device and no ECS, so the culling rules are testable
// without a GPU. The same functions cull the main view, each shadow cascade,
// each spot frustum and each cube face (section 6.8).
//
// The types live in their own namespace because the asset layer already has a
// Basalt::AABB with Min/Max (04-AssetSystem.md section 4.2.2); the box here is
// a centre and a half-extent, which is what Arvo's transform needs.

#pragma once

#include "Basalt/Core/Base.h"

#include <glm/glm.hpp>

#include <array>

namespace Basalt::FrustumCulling
{
	// A plane (n, d): a point p is inside when dot(n, p) + d >= 0. The normal
	// is unit length, so the expression is a signed distance.
	struct Plane
	{
		glm::vec3 Normal{ 0.0f, 0.0f, 1.0f };
		float Distance = 0.0f;
	};

	// An axis-aligned box as a centre and a half-extent. Local unless a
	// comment says world.
	struct AABB
	{
		glm::vec3 Center{ 0.0f, 0.0f, 0.0f };
		glm::vec3 HalfExtent{ 0.0f, 0.0f, 0.0f };
	};

	// The six planes of one view volume.
	struct Frustum
	{
		std::array<Plane, 6> Planes;
	};

	// Extracts the six planes of a view volume, following Gribb and Hartmann
	// (2001) as adapted to reversed-Z and the [0, 1] depth range of Vulkan:
	// the near plane is row3 - row2 and the far plane is row2, the other way
	// round from a forward-Z projection.
	//
	// `viewProjection` must be Projection * View in column-vector order, the
	// same matrix the vertex shader multiplies by.
	[[nodiscard]] Frustum BuildFrustum(const glm::mat4& viewProjection);

	// The world-space box of a local one under `world` (Arvo 1990): the centre
	// is transformed and the half-extent grows by the absolute value of the
	// matrix. Conservative, so a box is never culled while still visible.
	[[nodiscard]] AABB TransformAABB(const AABB& local, const glm::mat4& world);

	// False when the world box is outside any plane. Touching counts as
	// visible, because a box that shares a face is still partly on screen.
	[[nodiscard]] bool IntersectsAABB(const Frustum& frustum, const AABB& worldBox);

	// The same test for a bounding sphere, used by the light culling of
	// section 6.6.4.
	[[nodiscard]] bool IntersectsSphere(const Frustum& frustum, const glm::vec3& center, float radius);
}
