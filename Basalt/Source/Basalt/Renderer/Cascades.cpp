// Section 6.8.3. See Cascades.h for why this is a pure function.

#include "Basalt/Renderer/Cascades.h"

#include "Basalt/Math/Projection.h"

#include <glm/gtc/matrix_inverse.hpp>

#include <cmath>
#include <utility>

namespace Basalt
{
	namespace
	{
		// Section 6.8.3 step 2's two frustum branches: the half extents of the
		// slice at linear depth d in view space. The view looks down -Z, so a point
		// at linear depth d has view z = -d.
		glm::vec2 SliceHalfExtents(const CascadeFitInput& input, float depth)
		{
			if (input.IsOrthographic)
			{
				// RenderCamera::OrthographicHeight is the full visible vertical
				// extent (section 6.4.1), so the half extent is half of it and the
				// horizontal one follows the aspect. Every depth gives the same
				// rectangle, which is what makes an orthographic camera's slices
				// identical apart from where they start and end.
				const float halfHeight = 0.5f * input.OrthographicHeight;
				return { halfHeight * input.AspectRatio, halfHeight };
			}
			const float halfHeight = std::tan(input.VerticalFov * 0.5f) * depth;
			return { halfHeight * input.AspectRatio, halfHeight };
		}

		// The four quadrants of the slice's rectangle, as signs. Section 6.8.3
		// step 2's eight corners are these four at each of the slice's two depths.
		constexpr glm::vec2 Quadrants[4] = {
			{ -1.0f, -1.0f },
            { 1.0f,  -1.0f },
            { -1.0f, 1.0f  },
            { 1.0f,  1.0f  }
		};

		// Section 6.8.3 step 3's quantisation. ceil of a value that is already a
		// multiple returns it unchanged, so an exactly 1/16 m radius stays one.
		float QuantiseRadius(float radius)
		{
			const float steps = radius * CascadeRadiusQuantisation;
			return std::ceil(steps) / CascadeRadiusQuantisation;
		}
	} // namespace

	void FitCascades(const CascadeFitInput& input, CascadeFitOutput& output)
	{
		output = CascadeFitOutput{};

		// Section 6.8.3's inputs. n and s are clamped before anything is derived
		// from them, because every formula below divides by one of the two.
		const float near = std::max(input.NearClip, 0.0f);
		const float far = std::max(input.FarClip, near);
		const float shadowDistance = std::min(std::max(input.ShadowDistance, 0.0f), far);
		const uint32_t count = std::min(input.CascadeCount, MaxCascadeCount);
		const float resolution = static_cast<float>(std::max(input.CascadeResolution, 1u));

		// A shadow distance that ends before the near plane has no volume to fit:
		// the splits would come out reversed and the slices would have a negative
		// extent. Rather than fit a degenerate sphere and render an empty map that
		// still costs four passes, the frame simply has no directional shadows and
		// the caller leaves ShadowIndex at NoShadowIndex (section 6.8.5 step 1
		// reports every pixel lit, which is the same answer).
		if (count == 0u || shadowDistance <= near)
		{
			return;
		}

		const glm::mat4 inverseView = glm::inverse(input.View);
		const glm::vec3 directionToLight =
			glm::length(input.DirectionToLight) > 0.0f ? glm::normalize(input.DirectionToLight) : glm::vec3{ 0.0f, 1.0f, 0.0f };

		// Step 1: the splits. split_0 is the near plane; the C computed ones end at
		// s, and the unused entries of the array hold s as the spec asks.
		std::array<float, MaxCascadeCount + 1u> boundaries{};
		boundaries[0] = near;
		for (uint32_t index = 1; index <= count; ++index)
		{
			const float fraction = static_cast<float>(index) / static_cast<float>(count);
			const float logarithmic = near * std::pow(shadowDistance / near, fraction);
			const float uniform = near + (shadowDistance - near) * fraction;
			boundaries[index] = CascadeSplitWeight * logarithmic + (1.0f - CascadeSplitWeight) * uniform;
		}
		for (uint32_t index = 0; index < MaxCascadeCount; ++index)
		{
			output.Splits[index] = index < count ? boundaries[index + 1u] : shadowDistance;
		}

		// Steps 2 to 6, per cascade.
		const glm::vec3 lightDirection = -directionToLight;
		// Step 4's degenerate-up case: looking straight down or up, +Y is parallel
		// to the view direction and LookAt would produce a zero basis.
		const glm::vec3 up = std::abs(lightDirection.y) > 0.99f ? glm::vec3{ 0.0f, 0.0f, 1.0f } : glm::vec3{ 0.0f, 1.0f, 0.0f };

		for (uint32_t index = 0; index < count; ++index)
		{
			const float sliceNear = boundaries[index];
			const float sliceFar = boundaries[index + 1u];

			// Step 2: the eight corners of the slice, in world space.
			const glm::vec2 nearExtents = SliceHalfExtents(input, sliceNear);
			const glm::vec2 farExtents = SliceHalfExtents(input, sliceFar);
			const std::array<std::pair<float, glm::vec2>, 2u> ends{ std::make_pair(sliceNear, nearExtents),
				std::make_pair(sliceFar, farExtents) };
			std::array<glm::vec3, 8u> corners{};
			uint32_t corner = 0u;
			for (const auto& end : ends)
			{
				const glm::vec2 extents = end.second;
				for (const glm::vec2& sign : Quadrants)
				{
					const glm::vec4 view{ sign.x * extents.x, sign.y * extents.y, -end.first, 1.0f };
					corners[corner++] = glm::vec3(inverseView * view);
				}
			}

			// Step 3: the bounding sphere, and its radius quantised.
			glm::vec3 center{ 0.0f };
			for (const glm::vec3& cornerPosition : corners)
			{
				center += cornerPosition;
			}
			center /= 8.0f;
			float radius = 0.0f;
			for (const glm::vec3& cornerPosition : corners)
			{
				radius = std::max(radius, glm::length(cornerPosition - center));
			}
			radius = QuantiseRadius(radius);

			output.SphereCenters[index] = center;
			output.SphereRadii[index] = radius;
			output.DepthRange[index] = 2.0f * radius + CascadeLightExtension;
			output.TexelWorldSize[index] = 2.0f * radius / resolution;

			// Step 4: the light's view. The eye sits beyond the sphere along the
			// light's direction of travel, so the whole slice is inside the volume
			// and so is everything between the eye and the slice.
			const glm::vec3 eye = center - lightDirection * (radius + CascadeLightExtension);
			const glm::mat4 lightView = Math::LookAt(eye, center, up);

			// Step 5: the orthographic projection. Reversed-Z like every other
			// projection in the engine (section 6.1.2), with n = 0 so that
			// geometry between the eye and the slice -- the caster extension -- is
			// inside the volume rather than clipped by the near plane.
			glm::mat4 projection = Math::OrthographicReversedZ(-radius, radius, -radius, radius, 0.0f, output.DepthRange[index]);

			// Step 6: texel snapping. The origin's clip xy in texels is rounded to
			// a whole texel and the difference folded into the projection's
			// translation, which moves the light-space grid to line up with the
			// world grid without moving anything relative to the light. It is exact
			// here because an orthographic projection has w = 1 for a finite point,
			// so clip xy is affine in world xy and shifting the translation by a
			// whole number of texels shifts the grid by the same amount.
			const glm::vec4 originClip = projection * lightView * glm::vec4{ 0.0f, 0.0f, 0.0f, 1.0f };
			const glm::vec2 originTexels{ originClip.x * 0.5f * resolution, originClip.y * 0.5f * resolution };
			const glm::vec2 offset{ (std::round(originTexels.x) - originTexels.x) * 2.0f / resolution,
				(std::round(originTexels.y) - originTexels.y) * 2.0f / resolution };
			projection[3][0] += offset.x;
			projection[3][1] += offset.y;

			output.ViewProjection[index] = projection * lightView;
		}

		output.ShadowDistance = shadowDistance;
		output.CascadeCount = count;
	}
} // namespace Basalt
