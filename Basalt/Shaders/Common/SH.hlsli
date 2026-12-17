// Real spherical harmonics of degree 2 and the SH prefilter constants,
// docs/design/06-Renderer.md section 6.7.4.
//
// The same table as Basalt/Source/Basalt/Math/SH.h, coefficient for coefficient:
// the projection of section 6.7.4 integrates with the basis in this file and the
// lighting term of section 6.5.5 evaluates with it, so a disagreement would
// scramble the ambient light rather than fail. Change one only with the other.
//
// The basis is real, so every coefficient is one scalar per colour channel, and
// the order is the order of section 6.7.4's table. y is up.
//
// Needs PI, so a file includes Common/Math.hlsli first. Neither header has an
// include guard: HLSL has no way to make a file-scope `static const` shared, and
// including one of them twice would be a redefinition, which the compiler
// reports rather than hides.

// The normalisation of Y_lm and the coefficients of the (2, 0) and (2, 2) terms.
static const float kShY00 = 0.282095f;
static const float kShY1 = 0.488603f;
static const float kShY2 = 1.092548f;
static const float kShY20 = 0.315392f;
static const float kShY22 = 0.546274f;

// The 9 basis values of a unit direction, in table order:
// (0,0), (1,-1), (1,0), (1,1), (2,-2), (2,-1), (2,0), (2,1), (2,2).
// HLSL has no 9-component vector, hence the out array.
void ShBasisL2(float3 direction, out float coefficients[9])
{
	const float x = direction.x;
	const float y = direction.y;
	const float z = direction.z;
	coefficients[0] = kShY00;
	coefficients[1] = kShY1 * y; // (1, -1)
	coefficients[2] = kShY1 * z; // (1, 0)
	coefficients[3] = kShY1 * x; // (1, 1)
	coefficients[4] = kShY2 * x * y; // (2, -2)
	coefficients[5] = kShY2 * y * z; // (2, -1)
	coefficients[6] = kShY20 * (3.0f * z * z - 1.0f); // (2, 0)
	coefficients[7] = kShY2 * x * z; // (2, 1)
	coefficients[8] = kShY22 * (x * x - y * y); // (2, 2)
}

// Section 6.5.5 step 3: the ambient irradiance a direction receives from the
// L2 projection of the sky. The coefficients are the ones ShProjectCS wrote,
// already divided by pi and windowed (section 6.7.4), so the sum is the
// irradiance and not the radiance. The result is clamped at 0: nine harmonics
// ring, and a negative irradiance would subtract light.
//
// Needs ShBasisL2 above, and `direction` must be unit length.
float3 ShIrradiance(float4 coefficients[9], float3 direction)
{
	float basis[9];
	ShBasisL2(direction, basis);

	float3 sum = float3(0.0, 0.0, 0.0);
	[unroll] for (uint index = 0u; index < 9u; ++index)
	{
		sum += coefficients[index].rgb * basis[index];
	}
	return max(sum, 0.0f);
}

// Section 6.7.4's cosine lobe A_l per degree l = 0, 1, 2 (Ramamoorthi &
// Hanrahan 2001) and its Hanning window h_l = (1 + cos(pi l / 4)) / 2 per
// degree (Sloan 2008). ShReduceCS multiplies both into every coefficient, which
// is why nothing downstream sees them.
static const float kShCosineLobe[3] = { PI, 2.0f * PI / 3.0f, PI / 4.0f };
static const float kShHanningWindow[3] =
{
	(1.0f + cos(0.0f)) / 2.0f,
	(1.0f + cos(PI / 4.0f)) / 2.0f,
	(1.0f + cos(PI / 2.0f)) / 2.0f
};