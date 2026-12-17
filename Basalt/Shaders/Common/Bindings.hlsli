// Set 0 and set 1 resource declarations, docs/design/06-Renderer.md section
// 6.3.6. `space` N = descriptor set N. Graphics shaders include this file and
// declare exactly the registers listed there; compute shaders declare their
// own pass-local registers instead (one set, constants in a volatile cbuffer
// at b0). When a resource does not exist this frame a 1x1 dummy of the right
// dimension and format is bound (06 section 6.3.6).

#include "Common/ShaderInterop.hlsli"

// Set 0, ViewSet: one per view per frame, visible from every stage.

cbuffer ViewConstantsBuffer : register(b0, space0)
{
	ViewConstants View;
};

cbuffer ShadowConstantsBuffer : register(b1, space0)
{
	ShadowConstants Shadows;
};

// The shadow view being recorded right now, rewritten before each cascade, spot
// tile and cube face (06-Renderer.md section 6.4.7). Slot 2 is the push-constant
// range, so this is b3.
cbuffer ShadowViewConstantsBuffer : register(b3, space0)
{
	ShadowViewConstants ShadowView;
};

StructuredBuffer<LightData> Lights : register(t0, space0);
StructuredBuffer<uint> ClusterLightCounts : register(t1, space0);
StructuredBuffer<uint> ClusterLightIndices : register(t2, space0);
StructuredBuffer<InstanceData> Instances : register(t3, space0);
Texture2DArray<float> CascadeShadowMap : register(t4, space0); // D32 as R32_FLOAT, 4 layers
Texture2D<float> SpotShadowAtlas : register(t5, space0);       // D32
TextureCubeArray<float> PointShadowCubes : register(t6, space0); // D32, 4 cubes
TextureCube<float4> SkyPrefiltered : register(t7, space0);
Texture2D<float4> BrdfLut : register(t8, space0);              // only .rg used
Texture2D<float4> AmbientOcclusion : register(t9, space0);
TextureCube<float4> SkyRadiance : register(t10, space0);
StructuredBuffer<float> ExposureBuffer : register(t11, space0); // 4 entries

SamplerState LinearClamp : register(s0, space0);
SamplerState LinearWrap : register(s1, space0);
SamplerState PointClamp : register(s2, space0);
// NVRHI's Vulkan backend fixes the compare op to LESS, so SampleCmp returns 1
// when reference < stored; with reversed-Z that means shadowed. Every lookup
// uses ShadowTap = 1 - SampleCmpLevelZero(...) to get "lit" (06 section 6.3.6).
// A comparison *state* type, not a plain SamplerState: SampleCmpLevelZero has no
// overload for the latter. The comparison itself lives in the sampler object,
// which Renderer creates with SamplerReductionType::Comparison.
SamplerComparisonState ShadowCompare : register(s3, space0);

// Set 1, MaterialSet: one per material, visible from the pixel stage (plus
// the vertex stage for Mask materials).

cbuffer MaterialConstantsBuffer : register(b0, space1)
{
	MaterialConstants Material;
};

Texture2D<float4> BaseColorMap : register(t0, space1);
Texture2D<float4> MetallicRoughnessMap : register(t1, space1);
Texture2D<float4> NormalMap : register(t2, space1);
Texture2D<float4> OcclusionMap : register(t3, space1);
Texture2D<float4> EmissiveMap : register(t4, space1);

SamplerState BaseColorSampler : register(s0, space1);
SamplerState MetallicRoughnessSampler : register(s1, space1);
SamplerState NormalSampler : register(s2, space1);
SamplerState OcclusionSampler : register(s3, space1);
SamplerState EmissiveSampler : register(s4, space1);

// Push constants for mesh draws: 8 bytes, layout per 06-Renderer.md
// section 6.3.6. Draws always use startInstance = 0, so InstanceOffset +
// SV_InstanceID is the instance index. DXC applies vk::push_constant to a
// global variable of struct type.
struct DrawConstants
{
	uint InstanceOffset; // first InstanceData index of this draw
	uint DrawFlags;      // bit 0: material is double-sided
};

[[vk::push_constant]] DrawConstants g_Draw;