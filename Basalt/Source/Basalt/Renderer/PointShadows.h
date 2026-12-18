// Copyright (c) 2024 Basalt Contributors. Licensed under the Apache License, version 2.0. See LICENSE.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Math/CubeMap.h"

#include <glm/glm.hpp>

#include <vector>

namespace Basalt
{
	// Section 6.8.7's selection. As with the spots, the two halves that do not need a
	// device are pure functions: the caller sorts and caps, and the face views are
	// built here where the cube table of 6.1.4 is.
	struct PointShadowRequest
	{
		glm::vec3 Position = glm::vec3{ 0.0f };
		float Range = 0.0f;
		float SourceRadius = 0.0f;
		// Section 6.8.7's importance: Intensity * max(Color) * min(1, (Range /
		// max(distance, 0.01))^2), already clamped to [0, 1] by the caller.
		float Importance = 0.0f;
		// The light's index in the scene's list of point lights, which is what
		// LightData.ShadowIndex is written against.
		uint32_t LightIndex = 0;
	};

	struct PointShadowLayout
	{
		// The lights that got a cube, in importance order: index 0 of this vector is
		// cube 0 of section 6.8.1's PointShadowCubes.
		std::vector<PointShadowRequest> Shadowed;
		// The lights that did not, by scene index. The caller logs them at Trace.
		std::vector<uint32_t> Unshadowed;
	};

	// Section 6.8.7's candidates step 3: `requests` arrives in whatever order the
	// caller found them and at most `cap` of them are shadowed, the most important
	// first, because their position in the result is the cube index the shader uses.
	[[nodiscard]] PointShadowLayout SelectPointShadows(const std::vector<PointShadowRequest>& requests, uint32_t cap);

	// Section 6.8.7's per-face projection. The view is 6.1.4's face matrix with the
	// light's position as its translation; the projection is a reversed-Z 90-degree
	// perspective, the same near and far the spot projection uses.
	[[nodiscard]] glm::mat4 BuildPointFaceViewProjection(Math::CubeFace face, const glm::vec3& lightPosition, float range);

	// Section 6.8.7's near clip, shared by every face of every point light: a near
	// plane proportional to the range but bounded, so a light of 0.1 m range does not
	// spend its whole depth buffer on the first centimetre.
	[[nodiscard]] constexpr float PointShadowNearClip(float range) noexcept
	{
		return range < 2.0f ? (range * 0.01f < 0.02f ? 0.02f : range * 0.01f) : 0.5f;
	}
} // namespace Basalt
