// The tests of Math/SH.h, the real-spherical-harmonic basis of
// docs/design/06-Renderer.md section 6.7.4.
//
// "IBL: constant environment" checks the shaders' projection against the closed
// forms of the sphere integrals, but it derives those forms from this file's
// constants, so a constant that is wrong here and copied wrongly into
// Common/SH.hlsli still projects a sky that looks plausible. These checks are the
// ones no GPU run can make: the constants against their closed forms, the basis
// against orthogonality over the sphere, and the window against the contract
// that a uniform environment of 1.0 comes back as irradiance / pi of 1.

#include "Basalt/Math/SH.h"

#include <doctest.h>

#include <cmath>
#include <numbers>
#include <vector>

namespace
{
	constexpr float Epsilon = 1.0e-5f;

	// Directions spread over the sphere by the Fibonacci spiral, which puts every
	// point in a cell of nearly the same area and so makes an unweighted sum
	// proportional to the sphere integral.
	std::vector<glm::vec3> FibonacciDirections(uint32_t count)
	{
		std::vector<glm::vec3> directions;
		directions.reserve(count);
		const float goldenAngle = static_cast<float>(std::numbers::pi_v<double>) * static_cast<float>(3.0 - std::sqrt(5.0));
		for (uint32_t index = 0; index < count; ++index)
		{
			const float z = 1.0f - 2.0f * (static_cast<float>(index) + 0.5f) / static_cast<float>(count);
			const float radius = std::sqrt(std::max(0.0f, 1.0f - z * z));
			const float angle = goldenAngle * static_cast<float>(index);
			directions.push_back({ std::cos(angle) * radius, z, std::sin(angle) * radius });
		}
		return directions;
	}
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Math: SH basis")
	{
		SUBCASE("the normalisation constants are the closed forms of Y_lm")
		{
			const float pi = static_cast<float>(std::numbers::pi_v<double>);
			CHECK(Basalt::Math::ShY00 == doctest::Approx(1.0f / (2.0f * std::sqrt(pi))));         // Y_00
			CHECK(Basalt::Math::ShY1 == doctest::Approx(std::sqrt(3.0f / (4.0f * pi))));          // Y_1m
			CHECK(Basalt::Math::ShY2 == doctest::Approx(std::sqrt(15.0f / (4.0f * pi))));         // Y_2m
			CHECK(Basalt::Math::ShY20 == doctest::Approx(std::sqrt(5.0f / (16.0f * pi))));        // Y_20
			CHECK(Basalt::Math::ShY22 == doctest::Approx(std::sqrt(15.0f / (4.0f * pi)) * 0.5f)); // Y_22
			// The literals in Math/SH.h are rounded to nine significant digits, so they
			// sit a few 1e-7 from the values computed here; a wrong normalisation is
			// orders of magnitude further away.
		}

		SUBCASE("the basis is orthonormal over the sphere")
		{
			// Section 6.7.4's projection only recovers a field's coefficients when the
			// basis is orthonormal: the Gram matrix of Y_lm integrated over the sphere
			// is the identity. A constant with the wrong normalisation, a basis function
			// with a swapped factor or the (2, 0) term written without its (3z^2 - 1)
			// all show up as an off-diagonal or a diagonal that is not 1.
			constexpr uint32_t directionCount = 4096u;
			const std::vector<glm::vec3> directions = FibonacciDirections(directionCount);
			const float cellSolidAngle = 4.0f * static_cast<float>(std::numbers::pi_v<double>) / static_cast<float>(directionCount);
			for (uint32_t left = 0; left < 9u; ++left)
			{
				for (uint32_t right = 0; right < 9u; ++right)
				{
					double integral = 0.0;
					for (const glm::vec3& direction : directions)
					{
						const Basalt::Math::ShCoefficients basis = Basalt::Math::ShBasisL2(direction);
						integral += static_cast<double>(basis[left]) * basis[right];
					}
					integral *= cellSolidAngle;
					const double expected = left == right ? 1.0 : 0.0;
					// The measured worst deviation at this point count is 1.8e-5, which
					// is the quadrature's own error and float32 accumulation, not the
					// basis's; the bound is fifty times it.
					CHECK_MESSAGE(std::abs(integral - expected) < 1.0e-3, "Y_", left, " and Y_", right, " integrate to ", integral,
						", expected ", expected);
				}
			}
		}

		SUBCASE("the cosine lobe and the Hanning window are the closed forms")
		{
			const float pi = static_cast<float>(std::numbers::pi_v<double>);
			CHECK(Basalt::Math::ShCosineLobe[0] == doctest::Approx(pi));                                                            // A_0
			CHECK(Basalt::Math::ShCosineLobe[1] == doctest::Approx(2.0f * pi / 3.0f));                                              // A_1
			CHECK(Basalt::Math::ShCosineLobe[2] == doctest::Approx(pi / 4.0f));                                                     // A_2
			CHECK(Basalt::Math::ShHanningWindow[0] == doctest::Approx(1.0f));                                                       // h_0
			CHECK(Basalt::Math::ShHanningWindow[1] == doctest::Approx(0.5f * (1.0f + std::cos(std::numbers::pi_v<double> / 4.0)))); // h_1
			CHECK(Basalt::Math::ShHanningWindow[2] == doctest::Approx(0.5f));                                                       // h_2
			CHECK(Basalt::Math::ShHanningWindow[1] < 1.0f); // it tapers
			CHECK(Basalt::Math::ShHanningWindow[2] < Basalt::Math::ShHanningWindow[1]);
		}

		SUBCASE("ShWindowedCoefficient is the lobe and the window over pi")
		{
			for (uint32_t degree = 0; degree <= 2u; ++degree)
			{
				CHECK(Basalt::Math::ShWindowedCoefficient(1.0f, degree) ==
					doctest::Approx(Basalt::Math::ShCosineLobe[degree] * Basalt::Math::ShHanningWindow[degree] /
						static_cast<float>(std::numbers::pi_v<double>)));
			}
			CHECK(Basalt::Math::ShWindowedCoefficient(0.0f, 2u) == 0.0f);
		}

		SUBCASE("the coefficient index covers the nine slots once each")
		{
			bool seen[9] = { false, false, false, false, false, false, false, false, false };
			for (uint32_t degree = 0; degree <= 2u; ++degree)
			{
				const uint32_t width = degree == 0u ? 1u : (degree == 1u ? 3u : 5u);
				for (uint32_t index = 0; index < width; ++index)
				{
					const uint32_t slot = Basalt::Math::ShCoefficientIndex(degree, index);
					CHECK_MESSAGE(slot < 9u, "degree ", degree, " index ", index, " maps outside the basis");
					if (slot < 9u)
					{
						CHECK_MESSAGE(!seen[slot], "degree ", degree, " index ", index, " shares slot ", slot);
						seen[slot] = true;
					}
				}
			}
			for (bool slot : seen)
			{
				CHECK(slot);
			}
		}

		SUBCASE("a uniform environment comes back as irradiance / pi of 1")
		{
			// Section 6.7.4's finalisation applied to a constant field of 1. Its only
			// nonzero radiance coefficient is C_00 = 4 pi * Y_00, because a basis
			// function of degree above 0 integrates to zero over the sphere. The cosine
			// lobe of degree 0 is pi, which divides it back out, and what is left is
			// Y_00^2 * 4 pi = 1: the contract "IBL: constant environment" checks the
			// shader against, evaluated here with this file's own basis.
			Basalt::Math::ShCoefficients projected{};
			projected[Basalt::Math::ShCoefficientIndex(0u, 0u)] =
				Basalt::Math::ShWindowedCoefficient(4.0f * static_cast<float>(std::numbers::pi_v<double>) * Basalt::Math::ShY00, 0u);
			for (const glm::vec3& direction : FibonacciDirections(64u))
			{
				const float irradiance = Basalt::Math::ShIrradiancePerPi(projected, direction);
				CHECK_MESSAGE(std::abs(irradiance - 1.0f) < Epsilon, "irradiance / pi is ", irradiance, " in ", direction);
			}
			// The same coefficients in the opposite direction of travel: an L2 field
			// evaluates to itself, so a projection that put its coefficients in the
			// wrong slots does not come back as the field it was made from.
			const Basalt::Math::ShCoefficients field = Basalt::Math::ShBasisL2({ 0.3f, -0.5f, 0.81f });
			for (const glm::vec3& direction : FibonacciDirections(32u))
			{
				const float evaluated = Basalt::Math::ShIrradiancePerPi(field, direction);
				const float direct = [&]()
				{
					const Basalt::Math::ShCoefficients basis = Basalt::Math::ShBasisL2(direction);
					float sum = 0.0f;
					for (uint32_t coefficient = 0; coefficient < 9u; ++coefficient)
					{
						sum += field[coefficient] * basis[coefficient];
					}
					return sum;
				}();
				CHECK_MESSAGE(std::abs(evaluated - direct) < Epsilon, "direction ", direction, " evaluates to ", evaluated);
			}
		}
	}
}
