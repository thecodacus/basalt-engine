// Structures shared with C++, docs/design/06-Renderer.md section 6.3.7.
//
// Rule: every struct is a sequence of 16-byte rows (float4/uint4, float3 +
// one 4-byte scalar, float2 + float2, or four 4-byte scalars); matrices are
// float4x4 only. Under that rule HLSL cbuffer packing, D3D structured-buffer
// layout and std430 coincide. The C++ mirrors are in Renderer/ShaderInterop.h
// with static_asserts for every size and offset; the GPU test "ShaderInterop:
// layouts" verifies the field order empirically.
#ifndef BASALT_SHADER_INTEROP_HLSLI
#define BASALT_SHADER_INTEROP_HLSLI

#include "DebugView.hlsli"

struct DirectionalLightGpu
{
	float3 DirectionToLight;           // 0: toward the light, world space
	uint ShadowIndex;                  // 12: 0 = CSM, 0xFFFFFFFF = unshadowed
	float3 Radiance;                   // 16: Color * Intensity, linear
	float TanHalfAngularDiameter;      // 28: for PCSS
};

struct ViewConstants                 // cbuffer b0, space0, 800 bytes
{
	float4x4 View;                    // 0: world -> view
	float4x4 Projection;              // 64
	float4x4 ViewProjection;          // 128
	float4x4 InverseView;             // 192
	float4x4 InverseProjection;       // 256
	float4x4 InverseViewProjection;   // 320
	float3 CameraPosition;            // 384: world
	float NearClip;                   // 396
	float FarClip;                    // 400
	float Time;                       // 404: fmod(t, 3600)
	uint FrameIndex;                  // 408
	uint Flags;                       // 412: bit0 HasSky, bit1 AO, bit2 Shadows, bit3 Ortho
	float2 ViewportSize;              // 416: pixels
	float2 InverseViewportSize;       // 424
	float ClusterSliceScale;          // 432
	float ClusterSliceBias;           // 436
	float ClusterTileSizeX;           // 440: pixels
	float ClusterTileSizeY;           // 444: pixels
	uint ClusterCountX;               // 448
	uint ClusterCountY;               // 452
	uint ClusterCountZ;               // 456
	uint LightCount;                  // 460
	float3 AmbientColor;              // 464: linear
	float SkyIntensity;               // 476
	float SkyRotationCos;             // 480
	float SkyRotationSin;             // 484
	float PrefilteredMaxMip;          // 488
	uint DirectionalLightCount;       // 492: 0..4
	DirectionalLightGpu DirectionalLights[4]; // 496..624
	float4 SkySH[9];                  // 624..768: rgb = C_lm, a unused
	float2 ViewRayScale;              // 768
	uint DebugView;                   // 776
	float SkyboxBlur;                // 780: 0..1, SkyLight.SkyboxBlur
	float AOIntensity;               // 784: the exponent of the AO visibility
	// The C++ struct is alignas(16), so its size rounds 788 up to 800. A
	// StructuredBuffer element does not get that padding for free -- DXC gives it
	// the standard-layout stride of 788 -- so the tail is written out here and the
	// two agree byte for byte.
	float3 Padding;                 // 788..800
};

// The bits of ViewConstants::Flags. The C++ mirrors are ViewFlag* in
// Renderer/ShaderInterop.h.
#define ViewFlagHasSky     1u  // bit 0
#define ViewFlagAO         2u  // bit 1
#define ViewFlagShadows    4u  // bit 2
#define ViewFlagOrthographic 8u // bit 3

// The bits of InstanceData::Flags (06-Renderer.md section 6.4.7).
#define InstanceFlagReceiveShadows 1u // bit 0

// The ShadowIndex value that means "this light casts nothing" (06-Renderer.md
// section 6.4.4). Mirrors Basalt::NoShadowIndex.
#define NoShadowIndex 0xFFFFFFFFu

struct LightData                     // StructuredBuffer element, 64 bytes
{
	float3 Position;                  // 0: world
	float Range;                      // 12: metres, > 0
	float3 Radiance;                  // 16
	float SourceRadius;               // 28: metres
	float3 Direction;                 // 32: spot only, entity -Z, normalised
	float CosOuterAngle;              // 44
	float CosInnerAngle;              // 48
	uint Type;                        // 52: 0 = Point, 1 = Spot
	uint ShadowIndex;                 // 56: 0xFFFFFFFF = none
	float InverseRangeSquared;        // 60: 1 / Range^2
};

struct SpotShadowGpu                 // 96 bytes
{
	float4x4 ViewProjection;          // 0: world -> spot clip
	float4 AtlasScaleOffset;          // 64: atlasUV = tileUV * xy + zw
	float NearClip;                   // 80
	float FarClip;                    // 84: = Range
	float LightSizeUV;                // 88
	float TanHalfFov;                 // 92
};

struct PointShadowGpu                // 32 bytes
{
	float3 Position;                  // 0: world
	float NearClip;                   // 12
	float FarClip;                    // 16: = Range
	float SourceRadius;               // 20
	uint CubeIndex;                   // 24: 0..3
	float TexelAngle;                 // 28: 2 / faceResolution
};

struct ShadowViewConstants           // cbuffer b3, space0, 80 bytes
{
	float4x4 ViewProjection;          // 0..64: world to this shadow view's clip space
	float4 Params;                    // 64: x is 1 for a reflected cube face, else 0
};

struct ShadowConstants               // cbuffer b1, space0, 2016 bytes
{
	float4x4 CascadeViewProjection[4]; // 0..256
	float4 CascadeSplits;             // 256: far linear depth per cascade
	float4 CascadeTexelWorldSize;     // 272
	float4 CascadeDepthRange;         // 288: far - near per cascade
	float ShadowDistance;             // 304
	float ShadowFadeStart;            // 308: 0.9 * ShadowDistance
	float DirectionalNormalBias;      // 312: texels
	float DirectionalConstantBias;    // 316
	uint CascadeCount;                // 320: 1..4
	uint BlockerSampleCount;          // 324
	uint FilterSampleCount;           // 328
	float MaxPenumbraTexels;          // 332: 16
	float CascadeResolution;          // 336: texels
	float SpotAtlasResolution;        // 340: texels
	uint SpotShadowCount;             // 344
	uint PointShadowCount;            // 348
	SpotShadowGpu SpotShadows[16];    // 352..1888
	PointShadowGpu PointShadows[4];   // 1888..2016
};

struct InstanceData                  // StructuredBuffer element, 128 bytes
{
	float4x4 World;                   // 0: object -> world
	float4 NormalRow0;                // 64: row 0 of transpose(inverse(3x3(World))), w = 0
	float4 NormalRow1;                // 80
	float4 NormalRow2;                // 96
	uint PickId;                      // 112: 0 = not pickable
	uint Flags;                       // 116: bit0 ReceiveShadows
	uint2 Padding;                    // 120
};

struct MaterialConstants             // cbuffer b0, space1, 96 bytes
{
	float4 BaseColorFactor;           // 0: linear RGBA
	float3 EmissiveFactor;            // 16: linear
	float EmissiveStrength;           // 28: >= 0
	float Metallic;                   // 32
	float Roughness;                  // 36: perceptual
	float NormalScale;                // 40
	float OcclusionStrength;          // 44
	float AlphaCutoff;                // 48
	uint Flags;                       // 52: bit0 Unlit, bit1 DoubleSided, bits2-3 AlphaMode
	float2 Padding;                   // 56
	float4 UVTransform0;              // 64: u' = dot(xyz, float3(u, v, 1))
	float4 UVTransform1;              // 80: v' = dot(xyz, float3(u, v, 1))
};

struct IblConstants                  // cbuffer b0, space0, 32 bytes
{
	uint FaceSize;                    // 0: destination face size in texels at MipLevel
	uint MipLevel;                    // 4: destination mip
	float Roughness;                  // 8: perceptual, 06-Renderer.md 6.7.5
	uint SampleCount;                 // 12: 06-Renderer.md 6.7.5
	float SourceTexelSolidAngle;      // 16: 06-Renderer.md 6.7.5
	float SourceMaxMip;               // 20: 06-Renderer.md 6.7.5
	uint SourceWidth;                 // 24: the equirect input, 06-Renderer.md 6.7.2
	uint SourceHeight;                // 28
};

struct GTAOConstants                // cbuffer b0, space0, 96 bytes
{
	float2 AOResSize;                 // 0: the resolution the AO passes work at
	float2 InvAOResSize;              // 8
	float2 FullResSize;               // 16: the internal resolution the upsample writes
	float2 InvFullResSize;            // 24
	float2 ViewRayScale;              // 32
	float Radius;                     // 40: metres
	float RadiusToPixels;             // 44
	float FalloffMul;                 // 48
	float FalloffAdd;                 // 52
	uint SliceCount;                  // 56
	uint StepsPerSlice;               // 60
	uint IsOrthographic;              // 64
	float MaxRadiusPixels;            // 68
	uint DenoiseStride;               // 72: 2 for the first pass, 1 for the second
	uint MipLevel;                    // 76: the destination mip of PrefilterDepthCS
	float NearClip;                  // 80: metres
	float FarClip;                   // 84
	float2 Padding;                  // 88
};

struct ClusterAABB                   // 32 bytes
{
	float4 Min;                       // xyz view-space, w = 0
	float4 Max;
};

#endif // BASALT_SHADER_INTEROP_HLSLI
