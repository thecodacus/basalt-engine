// Reversed-Z projection and view matrices, docs/design/06-Renderer.md
// section 6.1.2. glm stores matrices column-major: m[c][r] is column c, row
// r. n = near clip (> 0) and f = far clip (> n), both positive distances in
// metres. Reversed-Z maps the near plane to NDC z = 1 and the far plane to
// NDC z = 0 (06-Renderer.md section 6.1.1). Vulkan's clip volume is
// 0 <= z <= w (Vulkan spec, "Primitive Clipping"), so NDC z lives in [0, 1]
// and the viewport maps it linearly onto its [minZ, maxZ] = [0, 1] depth
// range: the depth buffer stores the NDC z directly, 1.0 at the near plane
// and 0.0 at the far. Geometry with a negative clip z is clipped away, so a
// [-1, 1] projection would silently lose everything past the near plane.
// Depth buffers are cleared to 0.0 and "closer" means a larger depth value;
// the linearise formulas of section 6.1.2 take that depth-buffer value.
// NVRHI's Vulkan backend uses a negative viewport height, which normalizes
// Vulkan's Y-down NDC to Y-up: world +Y maps to NDC +Y and lands on the top
// of the screen, so m[1][1] is positive and no pass flips Y twice.
// glm's own perspective and ortho are never used for rendering.

#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>

namespace Basalt::Math
{
	// Perspective projection with full vertical field of view fovY in
	// radians. A view point at z = -n maps to depth 1, at z = -f to depth 0;
	// shaders linearise a depth-buffer value d with
	// zLinear = n * f / (d * (f - n) + n) (06-Renderer.md section 6.1.2).
	inline glm::mat4 PerspectiveReversedZ(float fovY, float aspect, float n, float f)
	{
		const float t = std::tan(fovY * 0.5f);
		glm::mat4 m{};
		m[0][0] = 1.0f / (aspect * t);
		m[1][1] = 1.0f / t;        // NVRHI's NDC is Y-up (section 6.1.1).
		m[2][2] = n / (f - n);     // NDC z = 1 at z_view = -n (section 6.1.2).
		m[2][3] = -1.0f;           // Clip w = -z_view.
		m[3][2] = f * n / (f - n); // NDC z = 0 at z_view = -f.
		return m;
	}

	// Symmetric orthographic volume of full vertical extent height and full
	// width height * aspect. Depth is linear: d = (f - zLinear) / (f - n),
	// so zLinear = f - d * (f - n) (06-Renderer.md section 6.1.2).
	inline glm::mat4 OrthographicReversedZ(float height, float aspect, float n, float f)
	{
		const float h = height * 0.5f;
		const float w = h * aspect;
		glm::mat4 m{};
		m[0][0] = 1.0f / w;
		m[1][1] = 1.0f / h;       // NVRHI's NDC is Y-up (section 6.1.1).
		m[2][2] = 1.0f / (f - n); // NDC z = 1 at z_view = -n (section 6.1.2).
		m[3][2] = f / (f - n);    // NDC z = 0 at z_view = -f.
		m[3][3] = 1.0f;
		return m;
	}

	// Off-centre orthographic volume, used by the shadow cascades
	// (06-Renderer.md section 6.1.2).
	inline glm::mat4 OrthographicReversedZ(float left, float right, float bottom, float top, float n, float f)
	{
		glm::mat4 m{};
		m[0][0] = 2.0f / (right - left);
		m[3][0] = -(right + left) / (right - left);
		m[1][1] = 2.0f / (top - bottom); // NVRHI's NDC is Y-up (section 6.1.1).
		m[3][1] = -(top + bottom) / (top - bottom);
		m[2][2] = 1.0f / (f - n); // NDC z = 1 at z_view = -n (section 6.1.2).
		m[3][2] = f / (f - n);    // NDC z = 0 at z_view = -f.
		m[3][3] = 1.0f;
		return m;
	}

	// Right-handed view matrix (the inverse of the camera's world matrix),
	// identical to glm::lookAtRH. up must not be parallel to target - eye
	// (06-Renderer.md section 6.1.2).
	inline glm::mat4 LookAt(const glm::vec3& eye, const glm::vec3& target, const glm::vec3& up)
	{
		return glm::lookAtRH(eye, target, up);
	}
}
