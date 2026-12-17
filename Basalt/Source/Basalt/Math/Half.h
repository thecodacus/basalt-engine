// IEEE 754 binary16 conversion, for the EnvironmentMap runtime blob: the EENV of
// 04-AssetSystem.md section 4.6.2 stores every cube texel as RGBA16_FLOAT while
// the IBL passes of 06-Renderer.md section 6.7.2 compute in RGBA32_FLOAT, so the
// import converts on the way out and the loader converts nothing at all (the blob
// is already what the GPU wants).
//
// The conversion is on the CPU rather than on the GPU on purpose: a blob is
// cached derived data (04-AssetSystem.md section 4.5) and a package built on one
// machine is loaded on another, so its bytes have to be identical everywhere. A
// compute shader would leave the rounding to the driver.
//
// Round-to-nearest-even throughout, which is what binary16 specifies and what
// every other format in the engine's converters already does.

#pragma once

#include "Basalt/Core/Base.h"

#include <cstdint>
#include <cstring>

namespace Basalt::Math
{
	// One float to one binary16 bit pattern.
	//
	// Infinities survive, a NaN keeps a single payload bit so it stays quiet, and
	// anything past the largest finite half (65504) becomes an infinity rather than
	// saturating: an environment map is radiance and a firefly that survived the
	// importer's clamp is still brighter than anything half can hold.
	[[nodiscard]] inline uint16_t FloatToHalf(float value) noexcept
	{
		uint32_t bits = 0;
		std::memcpy(&bits, &value, sizeof(bits));

		const uint32_t sign = (bits >> 16u) & 0x8000u;
		const int32_t sourceExponent = static_cast<int32_t>((bits >> 23u) & 0xFFu);
		const uint32_t mantissa = bits & 0x007FFFFFu;

		if (sourceExponent == 0x000000FFu)
		{
			return static_cast<uint16_t>(sign | 0x7C00u | (mantissa != 0u ? 0x0200u : 0u));
		}

		// The unbiased exponent rebased on binary16's bias of 15.
		const int32_t exponent = sourceExponent - 127 + 15;

		if (exponent >= 0x1F)
		{
			// Past the range binary16 can express at all. The largest finite half
			// is just under 2^16, so anything at or above 2^16 is certainly out,
			// and the values in between round to infinity in the branch below.
			return static_cast<uint16_t>(sign | 0x7C00u);
		}

		if (exponent <= 0)
		{
			// Subnormal or zero. Ten mantissa bits and an exponent of 1 leave the
			// smallest subnormal at 2^-24; a value below 2^-25 rounds to zero and
			// one at exactly 2^-25 is a tie between zero and 2^-24, which goes to
			// the even one, zero. Exponent -11 is therefore the last that matters.
			if (exponent < -10)
			{
				return static_cast<uint16_t>(sign);
			}
			// Put the implicit bit back so one shift describes the whole denormal.
			const uint32_t combined = mantissa | 0x00800000u;
			const uint32_t shift = static_cast<uint32_t>(14 - exponent);
			const uint32_t truncated = combined >> shift;
			const uint32_t remainder = combined & ((1u << shift) - 1u);
			uint32_t result = truncated;
			if (remainder > (1u << (shift - 1u)) || (remainder == (1u << (shift - 1u)) && (truncated & 1u) != 0u))
			{
				++result;
			}
			return static_cast<uint16_t>(sign | result);
		}

		// Normal: keep the top 10 mantissa bits and round the other 13.
		const uint32_t kept = mantissa >> 13u;
		const uint32_t remainder = mantissa & 0x00001FFFu;
		uint32_t significand = kept;
		if (remainder > 0x00001000u || (remainder == 0x00001000u && (kept & 1u) != 0u))
		{
			++significand;
		}
		uint32_t exponentField = static_cast<uint32_t>(exponent);
		if (significand == 0x00000400u)
		{
			// The mantissa carried out of its field, which is the right thing
			// numerically: one more in the exponent and a zero significand. Only a
			// second carry past the format's own exponent range is an infinity.
			++exponentField;
			significand = 0u;
		}
		if (exponentField >= 0x1Fu)
		{
			return static_cast<uint16_t>(sign | 0x7C00u);
		}
		return static_cast<uint16_t>(sign | (exponentField << 10u) | significand);
	}

	// One binary16 bit pattern back to a float. Exact in both directions: every
	// binary16 value is a binary32 value, so nothing is rounded here.
	[[nodiscard]] inline float HalfToFloat(uint16_t value) noexcept
	{
		const uint32_t sign = static_cast<uint32_t>(value & 0x8000u) << 16u;
		const uint32_t exponent = (value >> 10u) & 0x1Fu;
		const uint32_t mantissa = value & 0x03FFu;

		uint32_t bits = 0;
		if (exponent == 0x1Fu)
		{
			bits = sign | 0x7F800000u | (mantissa << 13u);
		}
		else if (exponent != 0u)
		{
			bits = sign | ((exponent + (127 - 15)) << 23u) | (mantissa << 13u);
		}
		else if (mantissa != 0u)
		{
			// Subnormal: find the highest set bit and renormalise.
			uint32_t m = mantissa;
			uint32_t shift = 10u;
			while ((m & 0x0400u) == 0u)
			{
				m <<= 1;
				--shift;
			}
			m &= 0x03FFu;
			// A subnormal's exponent is fixed at 2^-24, not at binary32's 2^-23, so
			// the rebasing here is against a bias of 24 rather than 15.
			bits = sign | ((127 - 24 + static_cast<int32_t>(shift)) << 23u) | (m << 13u);
		}
		else
		{
			bits = sign;
		}

		float result = 0.0f;
		std::memcpy(&result, &bits, sizeof(result));
		return result;
	}
} // namespace Basalt::Math
