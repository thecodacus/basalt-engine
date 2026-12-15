// Shared math helpers, docs/design/06-Renderer.md section 6.3.8.

static const float PI = 3.14159265358979;

float Square(float x)
{
	return x * x;
}

float Pow5(float x)
{
	float y = x * x;
	return y * y * x;
}

float Luminance(float3 rgb)
{
	return dot(rgb, float3(0.2126, 0.7152, 0.0722));
}

// Jimenez 2014 interleaved gradient noise.
float InterleavedGradientNoise(float2 pixel)
{
	return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

// Vogel disk sample i of n, rotated by phi (radians), in the unit disk.
float2 VogelDiskSample(uint i, uint n, float phi)
{
	float radius = sqrt((float(i) + 0.5) / float(n));
	float angle = float(i) * 2.39996322972865332 + phi; // golden angle
	return float2(cos(angle), sin(angle)) * radius;
}

float RadicalInverseBase2(uint bits)
{
	float result = 0.0;
	float scale = 0.5;
	[loop]
	for (uint i = 0u; i < 32u; ++i)
	{
		result += scale * float(bits & 1u);
		bits >>= 1u;
		scale *= 0.5;
	}
	return result;
}

// Hammersley point set: i of n.
float2 Hammersley(uint i, uint n)
{
	return float2(float(i) / float(n), RadicalInverseBase2(i));
}

// Reversed-Z depth (d in [0, 1], 1 = near) to view-space distance in metres.
// NOTE (M2.5): the projection convention these linearise is fixed by
// Math::PerspectiveReversedZ / OrthographicReversedZ (06 section 6.1.2).
float LinearizeDepthPerspective(float d, float nearZ, float farZ)
{
	// Reversed-Z with z_view = -near * far / ((far - near) * z_buf - far);
	// for the engine's reversed-Z projection this reduces to near / d.
	(void)farZ;
	return nearZ / max(d, 1e-8);
}

float LinearizeDepthOrtho(float d, float nearZ, float farZ)
{
	return farZ - d * (farZ - nearZ);
}