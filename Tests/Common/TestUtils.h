// Test utilities, docs/design/13-Testing.md section 13.2.5.
//
// Small helpers shared across the test suites: component-wise near comparison
// for the glm math types, and whole-file text I/O. The scene-aware utilities
// of section 13.2.5 (make test scene, make entity with all components, run
// frames) arrive with the scene system in M3.
//
// NOTE (M3): add MakeTestScene, MakeEntityWithAllComponents and RunFrames here.

#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <bit>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace Basalt::Testing::TestUtils
{
	// True when every component of a differs from the corresponding component
	// of b by at most eps. For quat, a is within eps of b or of -b, because q
	// and -q are the same rotation (13-Testing.md section 13.1.1). Callers wrap
	// the result in a doctest CHECK so a failure points at the call site.
	bool CheckNear(const glm::vec2& a, const glm::vec2& b, float eps = 1e-5f);
	bool CheckNear(const glm::vec3& a, const glm::vec3& b, float eps = 1e-5f);
	bool CheckNear(const glm::vec4& a, const glm::vec4& b, float eps = 1e-5f);
	bool CheckNear(const glm::mat4& a, const glm::mat4& b, float eps = 1e-5f);
	bool CheckNear(const glm::quat& a, const glm::quat& b, float eps = 1e-5f);

	// One IEEE 754 half float as a float. A staging texture holds the format's own
	// representation, so reading back an RGBA16_FLOAT image -- the BRDF / DFG
	// lookup table of 06-Renderer.md section 6.7.6, among others -- hands the test
	// these. Includes subnormals and the infinities.
	[[nodiscard]] inline float DecodeHalfFloat(uint16_t half)
	{
		const uint32_t sign = static_cast<uint32_t>(half & 0x8000u) << 16;
		const uint32_t exponent = (half >> 10) & 0x1Fu;
		const uint32_t mantissa = half & 0x3FFu;
		uint32_t bits = 0;
		if (exponent == 0u)
		{
			if (mantissa == 0u)
			{
				bits = sign;
			}
			else
			{
				// A subnormal half: shift the mantissa until its implicit one is
				// set, and take the lost shifts out of the exponent.
				uint32_t shifted = mantissa;
				uint32_t shift = 1u;
				while ((shifted & 0x400u) == 0u)
				{
					shifted <<= 1;
					shift += 1;
				}
				shifted &= 0x3FFu;
				const uint32_t biased = 127u - 15u + 1u - shift;
				bits = sign | (biased << 23) | (shifted << 13);
			}
		}
		else if (exponent == 31u)
		{
			bits = sign | 0x7F800000u | (mantissa << 13);
		}
		else
		{
			bits = sign | ((exponent + 127u - 15u) << 23) | (mantissa << 13);
		}
		return std::bit_cast<float>(bits);
	}

	// Whole-file UTF-8 read and write; throws std::runtime_error on failure.
	std::string ReadTextFile(const std::filesystem::path& path);
	void WriteTextFile(const std::filesystem::path& path, std::string_view content);
}
