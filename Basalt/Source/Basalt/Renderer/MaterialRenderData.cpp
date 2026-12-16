#include "Basalt/Renderer/MaterialRenderData.h"

#include "Basalt/Asset/Material.h"

#include <glm/gtc/matrix_transform.hpp>

namespace Basalt
{
	glm::mat3 BuildUVTransform(const glm::vec2& offset, float rotationRadians, const glm::vec2& scale)
	{
		// KHR_texture_transform composes scale, then rotation, then offset, as
		// M = T x R x S. Written out (c = cos, s = sin):
		//
		//   | c*sx  -s*sy  tx |
		//   | s*sx   c*sy  ty |
		//   |   0     0     1 |
		//
		// glm::mat3 is column-major, so each assignment below is one column. The
		// third row stays (0, 0, 1): the shader feeds this matrix vec3(uv, 1), and
		// a zero row would drop w to 0 and rotate nothing.
		const float c = std::cos(rotationRadians);
		const float s = std::sin(rotationRadians);

		glm::mat3 result;
		result[0] = glm::vec3(c * scale.x, s * scale.x, 0.0f);
		result[1] = glm::vec3(-s * scale.y, c * scale.y, 0.0f);
		result[2] = glm::vec3(offset.x, offset.y, 1.0f);
		return result;
	}

	MaterialConstants BuildMaterialConstants(const MaterialParameters& parameters)
	{
		MaterialConstants constants{};

		constants.BaseColorFactor = parameters.BaseColor;
		constants.EmissiveFactor = parameters.Emissive;
		constants.EmissiveStrength = parameters.EmissiveStrength;
		constants.Metallic = parameters.Metallic;
		// Perceptual, not linear: the shader raises it to 2 for the PBR term.
		constants.Roughness = parameters.Roughness;
		constants.NormalScale = parameters.NormalScale;
		constants.OcclusionStrength = parameters.OcclusionStrength;
		constants.AlphaCutoff = parameters.AlphaCutoff;

		// Flags: bit 0 Unlit, bit 1 DoubleSided, bits 2-3 AlphaMode (06 section
		// 6.3.7). AlphaMode's enumerators already are 0, 1 and 2.
		uint32_t flags = 0;
		if (parameters.Shading == ShadingModel::Unlit) flags |= 1u << 0;
		if (parameters.DoubleSided) flags |= 1u << 1;
		flags |= (static_cast<uint32_t>(parameters.Alpha) & 0x3u) << 2;
		constants.Flags = flags;

		constants.Padding = glm::vec2(0.0f);

		// The two rows of the UV transform, each as a float4 with w = 0:
		// u' = dot(vec3(uv, 1), UVTransform0.xyz) and the same for v'.
		const glm::mat3 transform = BuildUVTransform(parameters.UVOffset, parameters.UVRotation, parameters.UVScale);
		constants.UVTransform0 = glm::vec4(transform[0][0], transform[1][0], transform[2][0], 0.0f);
		constants.UVTransform1 = glm::vec4(transform[0][1], transform[1][1], transform[2][1], 0.0f);
		return constants;
	}
} // namespace Basalt
