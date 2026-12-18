// Field-order verification of the interop structs,
// docs/design/06-Renderer.md section 6.3.7 and 13-Testing.md section 13.3.2.
// The GPU test "ShaderInterop: layouts" fills one instance of every shared
// struct with leaf value i + 1 (declaration order), dispatches this shader
// and requires the readback to be 1, 2, 3, ... The struct order and the leaf
// order below must match the field table in Tests/Basalt/Renderer/
// ShaderInteropTests.cpp exactly; the C++ static_asserts fix the offsets.

#include "Common/ShaderInterop.hlsli"

StructuredBuffer<ViewConstants> g_Views : register(t0, space0);
StructuredBuffer<ShadowConstants> g_Shadows : register(t1, space0);
StructuredBuffer<DirectionalLightGpu> g_DirectionalLights : register(t2, space0);
StructuredBuffer<LightData> g_Lights : register(t3, space0);
StructuredBuffer<SpotShadowGpu> g_SpotShadows : register(t4, space0);
StructuredBuffer<PointShadowGpu> g_PointShadows : register(t5, space0);
StructuredBuffer<InstanceData> g_Instances : register(t6, space0);
StructuredBuffer<MaterialConstants> g_Materials : register(t7, space0);
StructuredBuffer<ClusterAABB> g_Clusters : register(t8, space0);
StructuredBuffer<IblConstants> g_Ibl : register(t9, space0);

RWStructuredBuffer<float> g_Leaves : register(u0, space0);

// Each macro appends one leaf (or one leaf per component) at `index` and
// advances it; `index` is the local counter of ShaderInteropLayoutCS.
// The write is bit-preserving (asfloat(asuint(x))): the CPU fills every leaf
// with the float (i + 1), and uint members must round-trip their raw bytes
// instead of converting them, so the readback verifies the exact memory image
// of every field.
#define LEAF(value) g_Leaves[index++] = asfloat(asuint(value));
#define LEAF2(value) LEAF(value.x) LEAF(value.y)
#define LEAF3(value) LEAF(value.x) LEAF(value.y) LEAF(value.z)
#define LEAF4(value) LEAF(value.x) LEAF(value.y) LEAF(value.z) LEAF(value.w)
// float4x4 memory is four columns; glm and HLSL agree on column-major.
#define LEAF_MAT4(value) LEAF4(value[0]) LEAF4(value[1]) LEAF4(value[2]) LEAF4(value[3])

[numthreads(1, 1, 1)]
void ShaderInteropLayoutCS()
{
	uint index = 0u;

	// ViewConstants (800 bytes, 200 leaves).
	const ViewConstants view = g_Views[0];
	LEAF_MAT4(view.View)
	LEAF_MAT4(view.Projection)
	LEAF_MAT4(view.ViewProjection)
	LEAF_MAT4(view.InverseView)
	LEAF_MAT4(view.InverseProjection)
	LEAF_MAT4(view.InverseViewProjection)
	LEAF3(view.CameraPosition)
	LEAF(view.NearClip)
	LEAF(view.FarClip)
	LEAF(view.Time)
	LEAF(view.FrameIndex)
	LEAF(view.Flags)
	LEAF2(view.ViewportSize)
	LEAF2(view.InverseViewportSize)
	LEAF(view.ClusterSliceScale)
	LEAF(view.ClusterSliceBias)
	LEAF(view.ClusterTileSizeX)
	LEAF(view.ClusterTileSizeY)
	LEAF(view.ClusterCountX)
	LEAF(view.ClusterCountY)
	LEAF(view.ClusterCountZ)
	LEAF(view.LightCount)
	LEAF3(view.AmbientColor)
	LEAF(view.SkyIntensity)
	LEAF(view.SkyRotationCos)
	LEAF(view.SkyRotationSin)
	LEAF(view.PrefilteredMaxMip)
	LEAF(view.DirectionalLightCount)
	[unroll]
	for (uint lightIndex = 0u; lightIndex < 4u; ++lightIndex)
	{
		const DirectionalLightGpu light = view.DirectionalLights[lightIndex];
		LEAF3(light.DirectionToLight)
		LEAF(light.ShadowIndex)
		LEAF3(light.Radiance)
		LEAF(light.TanHalfAngularDiameter)
	}
	[unroll]
	for (uint shIndex = 0u; shIndex < 9u; ++shIndex)
	{
		LEAF4(view.SkySH[shIndex])
	}
	LEAF2(view.ViewRayScale)
	LEAF(view.DebugView)
	LEAF(view.SkyboxBlur)
	LEAF(view.AOIntensity)
	// The tail of the struct, which nothing reads: three leaves so that every byte
	// of every struct is a leaf and the numbering stays contiguous across them.
	LEAF3(view.Padding)

	// ShadowConstants (2016 bytes, 504 leaves).
	const ShadowConstants shadows = g_Shadows[0];
	[unroll]
	for (uint cascadeIndex = 0u; cascadeIndex < 4u; ++cascadeIndex)
	{
		LEAF_MAT4(shadows.CascadeViewProjection[cascadeIndex])
	}
	LEAF4(shadows.CascadeSplits)
	LEAF4(shadows.CascadeTexelWorldSize)
	LEAF4(shadows.CascadeDepthRange)
	LEAF(shadows.ShadowDistance)
	LEAF(shadows.ShadowFadeStart)
	LEAF(shadows.DirectionalNormalBias)
	LEAF(shadows.DirectionalConstantBias)
	LEAF(shadows.CascadeCount)
	LEAF(shadows.BlockerSampleCount)
	LEAF(shadows.FilterSampleCount)
	LEAF(shadows.MaxPenumbraTexels)
	LEAF(shadows.CascadeResolution)
	LEAF(shadows.SpotAtlasResolution)
	LEAF(shadows.SpotShadowCount)
	LEAF(shadows.PointShadowCount)
	[unroll]
	for (uint spotIndex = 0u; spotIndex < 16u; ++spotIndex)
	{
		const SpotShadowGpu spot = shadows.SpotShadows[spotIndex];
		LEAF_MAT4(spot.ViewProjection)
		LEAF4(spot.AtlasScaleOffset)
		LEAF(spot.NearClip)
		LEAF(spot.FarClip)
		LEAF(spot.LightSizeUV)
		LEAF(spot.TanHalfFov)
	}
	[unroll]
	for (uint pointIndex = 0u; pointIndex < 4u; ++pointIndex)
	{
		const PointShadowGpu pointShadowData = shadows.PointShadows[pointIndex];
		LEAF3(pointShadowData.Position)
		LEAF(pointShadowData.NearClip)
		LEAF(pointShadowData.FarClip)
		LEAF(pointShadowData.SourceRadius)
		LEAF(pointShadowData.CubeIndex)
		LEAF(pointShadowData.TexelAngle)
	}

	// DirectionalLightGpu (32 bytes, 8 leaves).
	const DirectionalLightGpu directional = g_DirectionalLights[0];
	LEAF3(directional.DirectionToLight)
	LEAF(directional.ShadowIndex)
	LEAF3(directional.Radiance)
	LEAF(directional.TanHalfAngularDiameter)

	// LightData (64 bytes, 16 leaves).
	const LightData lightData = g_Lights[0];
	LEAF3(lightData.Position)
	LEAF(lightData.Range)
	LEAF3(lightData.Radiance)
	LEAF(lightData.SourceRadius)
	LEAF3(lightData.Direction)
	LEAF(lightData.CosOuterAngle)
	LEAF(lightData.CosInnerAngle)
	LEAF(lightData.Type)
	LEAF(lightData.ShadowIndex)
	LEAF(lightData.InverseRangeSquared)

	// SpotShadowGpu (96 bytes, 24 leaves).
	const SpotShadowGpu spotShadow = g_SpotShadows[0];
	LEAF_MAT4(spotShadow.ViewProjection)
	LEAF4(spotShadow.AtlasScaleOffset)
	LEAF(spotShadow.NearClip)
	LEAF(spotShadow.FarClip)
	LEAF(spotShadow.LightSizeUV)
	LEAF(spotShadow.TanHalfFov)

	// PointShadowGpu (32 bytes, 8 leaves).
	const PointShadowGpu pointShadow = g_PointShadows[0];
	LEAF3(pointShadow.Position)
	LEAF(pointShadow.NearClip)
	LEAF(pointShadow.FarClip)
	LEAF(pointShadow.SourceRadius)
	LEAF(pointShadow.CubeIndex)
	LEAF(pointShadow.TexelAngle)

	// InstanceData (128 bytes, 32 leaves).
	const InstanceData instance = g_Instances[0];
	LEAF_MAT4(instance.World)
	LEAF4(instance.NormalRow0)
	LEAF4(instance.NormalRow1)
	LEAF4(instance.NormalRow2)
	LEAF(instance.PickId)
	LEAF(instance.Flags)
	LEAF2(instance.Padding)

	// MaterialConstants (96 bytes, 24 leaves).
	const MaterialConstants material = g_Materials[0];
	LEAF4(material.BaseColorFactor)
	LEAF3(material.EmissiveFactor)
	LEAF(material.EmissiveStrength)
	LEAF(material.Metallic)
	LEAF(material.Roughness)
	LEAF(material.NormalScale)
	LEAF(material.OcclusionStrength)
	LEAF(material.AlphaCutoff)
	LEAF(material.Flags)
	LEAF2(material.Padding)
	LEAF4(material.UVTransform0)
	LEAF4(material.UVTransform1)

	// ClusterAABB (32 bytes, 8 leaves).
	const ClusterAABB cluster = g_Clusters[0];
	LEAF4(cluster.Min)
	LEAF4(cluster.Max)

	// IblConstants (32 bytes, 8 leaves): the four uint32 fields go through
	// asfloat(asuint(...)) like every other leaf, so their raw bytes are what the
	// readback checks.
	const IblConstants ibl = g_Ibl[0];
	LEAF(ibl.FaceSize)
	LEAF(ibl.MipLevel)
	LEAF(ibl.Roughness)
	LEAF(ibl.SampleCount)
	LEAF(ibl.SourceTexelSolidAngle)
	LEAF(ibl.SourceMaxMip)
	LEAF(ibl.SourceWidth)
	LEAF(ibl.SourceHeight)
}