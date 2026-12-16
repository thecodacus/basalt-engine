// Cluster grid constants and the sphere-versus-AABB test, docs/design/
// 06-Renderer.md section 6.6.4. Shared by ClusterBuild.hlsl and
// LightCulling.hlsl; the C++ mirrors the constants in ShaderInterop.h.

#define ClusterCountX 16u
#define ClusterCountY 9u
#define ClusterCountZ 24u
#define ClusterCount (ClusterCountX * ClusterCountY * ClusterCountZ)

// Lights are gathered 128 at a time into groupshared memory, and no cluster
// keeps more than 128 of them (06 section 6.6.4).
#define ClusterLightBatch 128u
#define ClusterMaxLights 128u

#include "Common/ShaderInterop.hlsli"

// 06 section 6.6.4 step 3: clusterIndex = x + 16 * (y + 9 * slice).
uint ClusterIndex(uint x, uint y, uint slice)
{
	return x + ClusterCountX * (y + ClusterCountY * slice);
}

// The same index for a fragment, which is what the forward pass needs. SV_Position
// is in framebuffer coordinates with y pointing down from the top-left, the same
// origin ClusterBuild.hlsl measures its tiles from, so the tile indices are the
// plain floor of the position over the tile size. zLinear is the view-space
// distance from the eye in metres; an orthographic camera bins it linearly and a
// perspective one logarithmically (06 section 6.6.4).
uint ClusterIndexForPixel(
	float2 pixelPosition, float zLinear, float tileSizeX, float tileSizeY, bool isOrthographic, float sliceScale, float sliceBias)
{
	const uint x = min(uint(floor(pixelPosition.x / max(tileSizeX, 1e-4f))), ClusterCountX - 1u);
	const uint y = min(uint(floor(pixelPosition.y / max(tileSizeY, 1e-4f))), ClusterCountY - 1u);
	const float binned = isOrthographic ? (max(zLinear, 0.0f) * sliceScale + sliceBias)
									   : (log(max(zLinear, 1e-4f)) * sliceScale + sliceBias);
	const uint slice = uint(clamp(floor(binned), 0.0f, float(ClusterCountZ - 1u)));
	return ClusterIndex(x, y, slice);
}

// A sphere of radius r at c intersects the box [aabbMin, aabbMax] when the
// squared distance from c to the closest point of the box is at most r^2.
// A negative radius is the "no light here" marker, which never intersects.
bool SphereIntersectsAABB(float3 c, float r, float3 aabbMin, float3 aabbMax)
{
	float3 d = max(max(aabbMin - c, c - aabbMax), 0.0f);
	return dot(d, d) <= r * r;
}
