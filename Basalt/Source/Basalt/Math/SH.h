// Real spherical harmonics of degree 2 (SH L2, "SH9"), the basis of the
// engine's diffuse irradiance, docs/design/06-Renderer.md section 6.7.4.
//
// The basis is real: every coefficient is a scalar per colour channel, so one
// set of 9 basis values serves rgb and the coefficients are stored as float3
// each. The order is the order of section 6.7.4's table, which is also the
// order of ViewConstants::SkySH (section 6.3.7) and of the buffer ShReduceCS
// writes.
//
// Basalt/Shaders/Common/SH.hlsli carries the same table for the two shaders
// that need it, ShProjectCS and the forward pass's irradiance term. A
// disagreement between the two scrambles the ambient light instead of failing,
// so change one only with the other; "IBL: constant environment" is what
// proves they still agree, because it evaluates the coefficients the shaders
// produced with the basis in this file.
//
// y is up, which is the engine's world up (06-Renderer.md section 6.1.1), and
// the basis is written for a unit direction: a caller with a non-unit vector
// gets coefficients for the direction it named, not for a normalised one.

#pragma once

#include <glm/glm.hpp>

#include <array>
#include <numbers>

namespace Basalt::Math
{
	// The 9 basis functions of section 6.7.4, in the order of its table:
	// (0,0), (1,-1), (1,0), (1,1), (2,-2), (2,-1), (2,0), (2,1), (2,2).
	// The first three constants are the normalisation of Y_lm; the last two are
	// the coefficients of the (2,0) and (2,2) terms.
	inline constexpr float ShY00 = 0.282095f;
	inline constexpr float ShY1 = 0.488603f;
	inline constexpr float ShY2 = 1.092548f;
	inline constexpr float ShY20 = 0.315392f;
	inline constexpr float ShY22 = 0.546274f;

	// The coefficients of an L2 SH. Each colour channel of a radiance or
	// irradiance coefficient has its own set, so a `std::array<ShCoefficients, 3>`
	// is a colour; the two shaders and ViewConstants::SkySH store them
	// interleaved as float3 instead.
	using ShCoefficients = std::array<float, 9>;

	// Y_lm of the 9 coefficients above for `direction`.
	[[nodiscard]] constexpr ShCoefficients ShBasisL2(glm::vec3 direction) noexcept
	{
		const float x = direction.x;
		const float y = direction.y;
		const float z = direction.z;
		return {
			ShY00,
			ShY1 * y,                      // (1, -1)
			ShY1 * z,                      // (1, 0)
			ShY1 * x,                      // (1, 1)
			ShY2 * x * y,                  // (2, -2)
			ShY2 * y * z,                  // (2, -1)
			ShY20 * (3.0f * z * z - 1.0f), // (2, 0)
			ShY2 * x * z,                  // (2, 1)
			ShY22 * (x * x - y * y),       // (2, 2)
		};
	}

	// Section 6.7.4's cosine lobe A_l, the eigenvalue of the cosine convolution
	// (Ramamoorthi & Hanrahan 2001), per degree l = 0, 1, 2. ShReduceCS folds it
	// into every coefficient, so a consumer of SkySH never sees it.
	inline constexpr std::array<float, 3> ShCosineLobe = {
		static_cast<float>(std::numbers::pi_v<float>),
		2.0f * static_cast<float>(std::numbers::pi_v<float>) / 3.0f,
		static_cast<float>(std::numbers::pi_v<float>) / 4.0f,
	};

	// Section 6.7.4's Hanning window h_l = (1 + cos(pi l / 4)) / 2 per degree
	// l = 0, 1, 2 (Sloan 2008): 1, 0.853553 and 0.5. It tapers the higher degrees
	// towards zero so a truncated projection does not ring. ShReduceCS folds it in
	// as well.
	//
	// cos(pi / 4) is sqrt(2) / 2 and cos(pi / 2) is 0, and they are written as
	// literals because std::cos is not constexpr before C++23 and this table has to
	// be usable in a static_assert.
	inline constexpr std::array<float, 3> ShHanningWindow = {
		1.0f,
		(1.0f + 0.70710678118654752440f) / 2.0f,
		0.5f,
	};

	// The coefficient of degree `degree` and index `index` within it, where the
	// 9 indices of ShBasisL2 run (0,0), (1,-1), (1,0), (1,1), (2,-2), ...
	[[nodiscard]] constexpr uint32_t ShCoefficientIndex(uint32_t degree, uint32_t index) noexcept
	{
		return degree == 0u ? 0u : (degree == 1u ? 1u + index : 4u + index);
	}

	// The windowed, pre-divided-by-pi coefficient a projection of radiance
	// coefficient `sum` becomes (06-Renderer.md section 6.7.4, ShReduceCS's last
	// step). `sum` is already renormalised so the whole sphere's solid angle is
	// exactly 4 pi.
	[[nodiscard]] constexpr float ShWindowedCoefficient(float sum, uint32_t degree) noexcept
	{
		return sum * ShCosineLobe[degree] * ShHanningWindow[degree] / static_cast<float>(std::numbers::pi_v<float>);
	}

	// irradiance / pi for a normal, from coefficients ShReduceCS has already
	// divided by pi (06-Renderer.md section 6.5.5 step 3 clamps the result at 0,
	// which this does not: a caller may want the unclamped sum).
	[[nodiscard]] inline float ShIrradiancePerPi(const ShCoefficients& coefficients, glm::vec3 normal) noexcept
	{
		const ShCoefficients basis = ShBasisL2(normal);
		float sum = 0.0f;
		for (size_t coefficient = 0; coefficient < coefficients.size(); ++coefficient)
		{
			sum += coefficients[coefficient] * basis[coefficient];
		}
		return sum;
	}
} // namespace Basalt::Math
