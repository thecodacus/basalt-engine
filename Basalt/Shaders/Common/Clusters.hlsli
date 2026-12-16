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

// 06 section 6.6.4 step 3: clusterIndex = x + 16 * (y + 9 * slice).
uint ClusterIndex(uint x, uint y, uint slice)
{
	return x + ClusterCountX * (y + ClusterCountY * slice);
}

// A sphere of radius r at c intersects the box [aabbMin, aabbMax] when the
// squared distance from c to the closest point of the box is at most r^2.
// A negative radius is the "no light here" marker, which never intersects.
bool SphereIntersectsAABB(float3 c, float r, float3 aabbMin, float3 aabbMax)
{
	float3 d = max(max(aabbMin - c, c - aabbMax), 0.0f);
	return dot(d, d) <= r * r;
}
