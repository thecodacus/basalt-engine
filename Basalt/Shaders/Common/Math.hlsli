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

// Cube-map face layout, docs/design/06-Renderer.md section 6.7.2. This is the
// same table as Math/CubeMap.h in C++, down to the sign of every component:
// the graphics API's cube-map layout (OpenGL specification table 8.19, which
// Vulkan's "Cube Map Image Layouts" reproduces), because the radiance cube is
// a real cube texture the sampler hardware addresses. A disagreement between
// the two scrambles the skybox instead of failing, so change one only with the
// other.
//
// face: 0 = +X, 1 = -X, 2 = +Y, 3 = -Y, 4 = +Z, 5 = -Z, the EENV blob order of
// 04-AssetSystem.md section 4.6.2, which is also the order Vulkan numbers the
// faces of a cube image. uv is in [0, 1], u across the face and v down it.
//
// The two Z faces have up = +Y. That is what their rows mean to the sampler:
// its tc = -ry rule puts a direction at 1 - v for up = -Y, so a face written
// with that table reads back mirrored, and section 6.1.4's table is the one to
// copy.
static const float3 CubeFaceForward[6] =
{
	float3(1.0, 0.0, 0.0),
	float3(-1.0, 0.0, 0.0),
	float3(0.0, 1.0, 0.0),
	float3(0.0, -1.0, 0.0),
	float3(0.0, 0.0, 1.0),
	float3(0.0, 0.0, -1.0)
};

static const float3 CubeFaceRight[6] =
{
	float3(0.0, 0.0, -1.0),
	float3(0.0, 0.0, 1.0),
	float3(1.0, 0.0, 0.0),
	float3(1.0, 0.0, 0.0),
	float3(1.0, 0.0, 0.0),
	float3(-1.0, 0.0, 0.0)
};

static const float3 CubeFaceUp[6] =
{
	float3(0.0, 1.0, 0.0),
	float3(0.0, 1.0, 0.0),
	float3(0.0, 0.0, -1.0),
	float3(0.0, 0.0, 1.0),
	float3(0.0, 1.0, 0.0),
	float3(0.0, 1.0, 0.0)
};

// The unit direction a face's texel at uv looks along: the centre is the face's
// forward vector and texel (0, 0) is forward - right + up.
float3 CubeTexelToDirection(uint face, float2 uv)
{
	return normalize(CubeFaceForward[face] + (2.0 * uv.x - 1.0) * CubeFaceRight[face] + (1.0 - 2.0 * uv.y) * CubeFaceUp[face]);
}

// Section 6.5.5 step 1: the sky's rotation about +Y, which the renderer fills
// into SkyRotationCos and SkyRotationSin from SkyLight.Rotation. Every sky
// lookup goes through it, the SH irradiance and the prefiltered cube alike, so
// the two agree on which way the sun is.
float3 RotateY(float3 direction, float cosAngle, float sinAngle)
{
	return float3(cosAngle * direction.x - sinAngle * direction.z, direction.y,
		sinAngle * direction.x + cosAngle * direction.z);
}

// The inverse of section 6.7.2's equirectangular convention: the centre of the
// image (0.5, 0.5) is world -Z and v = 0 is straight up, so
// u = 0.5 + atan2(d.x, -d.z) / (2 pi) and v = acos(clamp(d.y, -1, 1)) / pi.
// u wraps, so the caller samples with LinearWrapUClampV.
float2 EquirectDirectionToUv(float3 direction)
{
	const float u = 0.5 + atan2(direction.x, -direction.z) / (2.0 * PI);
	const float v = acos(clamp(direction.y, -1.0, 1.0)) / PI;
	return float2(u, v);
}
