// Structures shared with the shaders, docs/design/06-Renderer.md section
// 6.3.7. The HLSL mirrors live in Basalt/Shaders/Common/ShaderInterop.hlsli;
// every size and offset listed there is static_asserted below, and the GPU
// test "ShaderInterop: layouts" (13-Testing.md section 13.3.2) verifies the
// field order empirically through ShaderInteropTest.hlsl.
//
// Rule: every struct is a sequence of 16-byte rows (float4/uint4, float3 +
// one 4-byte scalar, float2 + float2, or four 4-byte scalars); matrices are
// glm::mat4 (column-major, matching HLSL float4x4 memory).

#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace Basalt
{
	// 32 bytes.
	struct alignas(16) DirectionalLightGpu
	{
		glm::vec3 DirectionToLight;   // 0: toward the light, world space
		uint32_t ShadowIndex;         // 12: 0 = CSM, 0xFFFFFFFF = unshadowed
		glm::vec3 Radiance;           // 16: Color * Intensity, linear
		float TanHalfAngularDiameter; // 28: for PCSS
	};
	static_assert(sizeof(DirectionalLightGpu) == 32);
	static_assert(offsetof(DirectionalLightGpu, DirectionToLight) == 0);
	static_assert(offsetof(DirectionalLightGpu, ShadowIndex) == 12);
	static_assert(offsetof(DirectionalLightGpu, Radiance) == 16);
	static_assert(offsetof(DirectionalLightGpu, TanHalfAngularDiameter) == 28);

	// cbuffer b0, space0, 800 bytes.
	// The bits of ViewConstants::Flags. The HLSL mirrors are ViewFlag* in
	// Common/ShaderInterop.hlsli.
	namespace ViewFlag
	{
		constexpr uint32_t HasSky = 1u << 0;
		constexpr uint32_t AmbientOcclusion = 1u << 1;
		constexpr uint32_t Shadows = 1u << 2;
		constexpr uint32_t Orthographic = 1u << 3;
	}

	struct alignas(16) ViewConstants
	{
		glm::mat4 View;                           // 0: world -> view
		glm::mat4 Projection;                     // 64
		glm::mat4 ViewProjection;                 // 128
		glm::mat4 InverseView;                    // 192
		glm::mat4 InverseProjection;              // 256
		glm::mat4 InverseViewProjection;          // 320
		glm::vec3 CameraPosition;                 // 384: world
		float NearClip;                           // 396
		float FarClip;                            // 400
		float Time;                               // 404: fmod(t, 3600)
		uint32_t FrameIndex;                      // 408
		uint32_t Flags;                           // 412: bit0 HasSky, bit1 AO, bit2 Shadows, bit3 Ortho
		glm::vec2 ViewportSize;                   // 416: pixels
		glm::vec2 InverseViewportSize;            // 424
		float ClusterSliceScale;                  // 432
		float ClusterSliceBias;                   // 436
		float ClusterTileSizeX;                   // 440: pixels
		float ClusterTileSizeY;                   // 444: pixels
		uint32_t ClusterCountX;                   // 448
		uint32_t ClusterCountY;                   // 452
		uint32_t ClusterCountZ;                   // 456
		uint32_t LightCount;                      // 460
		glm::vec3 AmbientColor;                   // 464: linear
		float SkyIntensity;                       // 476
		float SkyRotationCos;                     // 480
		float SkyRotationSin;                     // 484
		float PrefilteredMaxMip;                  // 488
		uint32_t DirectionalLightCount;           // 492: 0..4
		DirectionalLightGpu DirectionalLights[4]; // 496..624
		glm::vec4 SkySH[9];                       // 624..768: rgb = C_lm, a unused
		glm::vec2 ViewRayScale;                   // 768
		uint32_t DebugView;                       // 776
		float SkyboxBlur;                         // 780: 0..1, SkyLight.SkyboxBlur
		// The AO chain writes its intensity here rather than into GTAOConstants: the
		// exponent is applied per pixel by ForwardPS (section 6.9.5 step 2), and
		// ForwardPS binds GTAOConstants nowhere.
		float AOIntensity; // 784: 1 = the measured visibility
		// The struct is alignas(16), so its size rounds 788 up to 800. The tail is a
		// field rather than slack so that both halves of the interop test see the
		// same 200 leaves, and so the padding is documented where it is.
		glm::vec3 Padding; // 788..800: never read
	};
	static_assert(sizeof(ViewConstants) == 800);
	static_assert(offsetof(ViewConstants, View) == 0);
	static_assert(offsetof(ViewConstants, Projection) == 64);
	static_assert(offsetof(ViewConstants, ViewProjection) == 128);
	static_assert(offsetof(ViewConstants, InverseView) == 192);
	static_assert(offsetof(ViewConstants, InverseProjection) == 256);
	static_assert(offsetof(ViewConstants, InverseViewProjection) == 320);
	static_assert(offsetof(ViewConstants, CameraPosition) == 384);
	static_assert(offsetof(ViewConstants, NearClip) == 396);
	static_assert(offsetof(ViewConstants, FarClip) == 400);
	static_assert(offsetof(ViewConstants, Time) == 404);
	static_assert(offsetof(ViewConstants, FrameIndex) == 408);
	static_assert(offsetof(ViewConstants, Flags) == 412);
	static_assert(offsetof(ViewConstants, ViewportSize) == 416);
	static_assert(offsetof(ViewConstants, InverseViewportSize) == 424);
	static_assert(offsetof(ViewConstants, ClusterSliceScale) == 432);
	static_assert(offsetof(ViewConstants, ClusterSliceBias) == 436);
	static_assert(offsetof(ViewConstants, ClusterTileSizeX) == 440);
	static_assert(offsetof(ViewConstants, ClusterTileSizeY) == 444);
	static_assert(offsetof(ViewConstants, ClusterCountX) == 448);
	static_assert(offsetof(ViewConstants, ClusterCountY) == 452);
	static_assert(offsetof(ViewConstants, ClusterCountZ) == 456);
	static_assert(offsetof(ViewConstants, LightCount) == 460);
	static_assert(offsetof(ViewConstants, AmbientColor) == 464);
	static_assert(offsetof(ViewConstants, SkyIntensity) == 476);
	static_assert(offsetof(ViewConstants, SkyRotationCos) == 480);
	static_assert(offsetof(ViewConstants, SkyRotationSin) == 484);
	static_assert(offsetof(ViewConstants, PrefilteredMaxMip) == 488);
	static_assert(offsetof(ViewConstants, DirectionalLightCount) == 492);
	static_assert(offsetof(ViewConstants, DirectionalLights) == 496);
	static_assert(offsetof(ViewConstants, SkySH) == 624);
	static_assert(offsetof(ViewConstants, ViewRayScale) == 768);
	static_assert(offsetof(ViewConstants, DebugView) == 776);
	static_assert(offsetof(ViewConstants, SkyboxBlur) == 780);
	static_assert(offsetof(ViewConstants, AOIntensity) == 784);
	static_assert(offsetof(ViewConstants, Padding) == 788);

	// StructuredBuffer element, 64 bytes.
	struct alignas(16) LightData
	{
		glm::vec3 Position;        // 0: world
		float Range;               // 12: metres, > 0
		glm::vec3 Radiance;        // 16
		float SourceRadius;        // 28: metres
		glm::vec3 Direction;       // 32: spot only, entity -Z, normalised
		float CosOuterAngle;       // 44
		float CosInnerAngle;       // 48
		uint32_t Type;             // 52: 0 = Point, 1 = Spot
		uint32_t ShadowIndex;      // 56: 0xFFFFFFFF = none
		float InverseRangeSquared; // 60: 1 / Range^2
	};
	static_assert(sizeof(LightData) == 64);
	static_assert(offsetof(LightData, Position) == 0);
	static_assert(offsetof(LightData, Range) == 12);
	static_assert(offsetof(LightData, Radiance) == 16);
	static_assert(offsetof(LightData, SourceRadius) == 28);
	static_assert(offsetof(LightData, Direction) == 32);
	static_assert(offsetof(LightData, CosOuterAngle) == 44);
	static_assert(offsetof(LightData, CosInnerAngle) == 48);
	static_assert(offsetof(LightData, Type) == 52);
	static_assert(offsetof(LightData, ShadowIndex) == 56);
	static_assert(offsetof(LightData, InverseRangeSquared) == 60);

	// 96 bytes.
	struct alignas(16) SpotShadowGpu
	{
		glm::mat4 ViewProjection;   // 0: world -> spot clip
		glm::vec4 AtlasScaleOffset; // 64: atlasUV = tileUV * xy + zw
		float NearClip;             // 80
		float FarClip;              // 84: = Range
		float LightSizeUV;          // 88
		float TanHalfFov;           // 92
	};
	static_assert(sizeof(SpotShadowGpu) == 96);
	static_assert(offsetof(SpotShadowGpu, ViewProjection) == 0);
	static_assert(offsetof(SpotShadowGpu, AtlasScaleOffset) == 64);
	static_assert(offsetof(SpotShadowGpu, NearClip) == 80);
	static_assert(offsetof(SpotShadowGpu, FarClip) == 84);
	static_assert(offsetof(SpotShadowGpu, LightSizeUV) == 88);
	static_assert(offsetof(SpotShadowGpu, TanHalfFov) == 92);

	// 32 bytes.
	struct alignas(16) PointShadowGpu
	{
		glm::vec3 Position; // 0: world
		float NearClip;     // 12
		float FarClip;      // 16: = Range
		float SourceRadius; // 20
		uint32_t CubeIndex; // 24: 0..3
		float TexelAngle;   // 28: 2 / faceResolution
	};
	static_assert(sizeof(PointShadowGpu) == 32);
	static_assert(offsetof(PointShadowGpu, Position) == 0);
	static_assert(offsetof(PointShadowGpu, NearClip) == 12);
	static_assert(offsetof(PointShadowGpu, FarClip) == 16);
	static_assert(offsetof(PointShadowGpu, SourceRadius) == 20);
	static_assert(offsetof(PointShadowGpu, CubeIndex) == 24);
	static_assert(offsetof(PointShadowGpu, TexelAngle) == 28);

	// cbuffer b3, space0, 80 bytes.
	//
	// The transform of the shadow view being recorded *right now*, which is why it is
	// a buffer of its own rather than a field of ShadowConstants: one frame writes up
	// to 44 of these (06-Renderer.md section 6.4.7), one per cascade, spot tile and
	// cube face, and each is written on the command list position immediately before
	// the draws that use it. A vertex shader cannot index a constant array by a value
	// only the CPU knows without being told which one, and telling it a fourth way
	// would mean a push constant per view.
	//
	// Slot 3 rather than 2: section 6.3.6 puts the 8 bytes of push constants at slot
	// 2, so the register after ShadowConstants' b1 is free and 3 follows it.
	struct alignas(16) ShadowViewConstants
	{
		glm::mat4 ViewProjection; // 0..64: world to this shadow view's clip space
		glm::vec4 Params;         // 64: x is 1 for a reflected cube face, else 0
	};
	static_assert(sizeof(ShadowViewConstants) == 80);
	static_assert(offsetof(ShadowViewConstants, ViewProjection) == 0);
	static_assert(offsetof(ShadowViewConstants, Params) == 64);

	// cbuffer b1, space0, 2016 bytes.
	struct alignas(16) ShadowConstants
	{
		glm::mat4 CascadeViewProjection[4]; // 0..256
		glm::vec4 CascadeSplits;            // 256: far linear depth per cascade
		glm::vec4 CascadeTexelWorldSize;    // 272
		glm::vec4 CascadeDepthRange;        // 288: far - near per cascade
		float ShadowDistance;               // 304
		float ShadowFadeStart;              // 308: 0.9 * ShadowDistance
		float DirectionalNormalBias;        // 312: texels
		float DirectionalConstantBias;      // 316
		uint32_t CascadeCount;              // 320: 1..4
		uint32_t BlockerSampleCount;        // 324
		uint32_t FilterSampleCount;         // 328
		float MaxPenumbraTexels;            // 332: 16
		float CascadeResolution;            // 336: texels
		float SpotAtlasResolution;          // 340: texels
		uint32_t SpotShadowCount;           // 344
		uint32_t PointShadowCount;          // 348
		SpotShadowGpu SpotShadows[16];      // 352..1888
		PointShadowGpu PointShadows[4];     // 1888..2016
	};
	static_assert(sizeof(ShadowConstants) == 2016);
	static_assert(offsetof(ShadowConstants, CascadeViewProjection) == 0);
	static_assert(offsetof(ShadowConstants, CascadeSplits) == 256);
	static_assert(offsetof(ShadowConstants, CascadeTexelWorldSize) == 272);
	static_assert(offsetof(ShadowConstants, CascadeDepthRange) == 288);
	static_assert(offsetof(ShadowConstants, ShadowDistance) == 304);
	static_assert(offsetof(ShadowConstants, ShadowFadeStart) == 308);
	static_assert(offsetof(ShadowConstants, DirectionalNormalBias) == 312);
	static_assert(offsetof(ShadowConstants, DirectionalConstantBias) == 316);
	static_assert(offsetof(ShadowConstants, CascadeCount) == 320);
	static_assert(offsetof(ShadowConstants, BlockerSampleCount) == 324);
	static_assert(offsetof(ShadowConstants, FilterSampleCount) == 328);
	static_assert(offsetof(ShadowConstants, MaxPenumbraTexels) == 332);
	static_assert(offsetof(ShadowConstants, CascadeResolution) == 336);
	static_assert(offsetof(ShadowConstants, SpotAtlasResolution) == 340);
	static_assert(offsetof(ShadowConstants, SpotShadowCount) == 344);
	static_assert(offsetof(ShadowConstants, PointShadowCount) == 348);
	static_assert(offsetof(ShadowConstants, SpotShadows) == 352);
	static_assert(offsetof(ShadowConstants, PointShadows) == 1888);

	// StructuredBuffer element, 128 bytes.
	struct alignas(16) InstanceData
	{
		glm::mat4 World;      // 0: object -> world
		glm::vec4 NormalRow0; // 64: row 0 of transpose(inverse(3x3(World))), w = 0
		glm::vec4 NormalRow1; // 80
		glm::vec4 NormalRow2; // 96
		uint32_t PickId;      // 112: 0 = not pickable
		uint32_t Flags;       // 116: bit0 ReceiveShadows
		uint32_t Padding[2];  // 120
	};
	static_assert(sizeof(InstanceData) == 128);
	static_assert(offsetof(InstanceData, World) == 0);
	static_assert(offsetof(InstanceData, NormalRow0) == 64);
	static_assert(offsetof(InstanceData, NormalRow1) == 80);
	static_assert(offsetof(InstanceData, NormalRow2) == 96);
	static_assert(offsetof(InstanceData, PickId) == 112);
	static_assert(offsetof(InstanceData, Flags) == 116);
	static_assert(offsetof(InstanceData, Padding) == 120);

	// Fills the three normal rows of an instance from a world matrix.
	//
	// The shader rebuilds the transform by dotting each of the three vectors with
	// the normal it is shading (ForwardLit.hlsl, DepthPrepass.hlsl), so the vector
	// it receives as "row 0" has to be row 0 of transpose(inverse(3x3(World))) --
	// section 6.4.7. glm's operator[] hands out COLUMNS, and the columns of the
	// normal matrix are not its rows: uploading them makes the dot products
	// reassemble the transpose of the normal matrix, which is inverse(3x3(World)),
	// so the shader turns a surface's normal the opposite way about every axis
	// but Y. That is why an upright object lit from above looks right and a rolled
	// sphere does not.
	//
	// This lives here and not in SceneRenderer.cpp so that the rule can be tested
	// against the shader's own arithmetic without a GPU.
	inline void FillInstanceNormalRows(InstanceData& data, const glm::mat4& world)
	{
		const glm::mat3 linear = glm::mat3(world);
		const glm::mat3 normalMatrix = glm::transpose(glm::inverse(linear));
		// A zero scale makes the matrix singular and the inverse all NaN. The
		// extraction of section 6.4.4 already rejects a non-finite world matrix, so
		// this is the remaining case, and falling back to the linear part gives wrong
		// normals for one degenerate object instead of NaN over every pixel it
		// touches.
		bool finite = true;
		for (int column = 0; column < 3 && finite; ++column)
		{
			for (int row = 0; row < 3 && finite; ++row)
			{
				finite = std::isfinite(normalMatrix[column][row]);
			}
		}
		// The transpose of the normal matrix has the normal matrix's rows as its
		// columns, and glm reads columns -- so indexing this reads rows.
		const glm::mat3 rows = glm::transpose(finite ? normalMatrix : linear);
		data.NormalRow0 = glm::vec4(rows[0], 0.0f);
		data.NormalRow1 = glm::vec4(rows[1], 0.0f);
		data.NormalRow2 = glm::vec4(rows[2], 0.0f);
	}

	// cbuffer b0, space1, 96 bytes.
	struct alignas(16) MaterialConstants
	{
		glm::vec4 BaseColorFactor; // 0: linear RGBA
		glm::vec3 EmissiveFactor;  // 16: linear
		float EmissiveStrength;    // 28: >= 0
		float Metallic;            // 32
		float Roughness;           // 36: perceptual
		float NormalScale;         // 40
		float OcclusionStrength;   // 44
		float AlphaCutoff;         // 48
		uint32_t Flags;            // 52: bit0 Unlit, bit1 DoubleSided, bits2-3 AlphaMode
		glm::vec2 Padding;         // 56
		glm::vec4 UVTransform0;    // 64: u' = dot(xyz, float3(u, v, 1))
		glm::vec4 UVTransform1;    // 80: v' = dot(xyz, float3(u, v, 1))
	};
	static_assert(sizeof(MaterialConstants) == 96);
	static_assert(offsetof(MaterialConstants, BaseColorFactor) == 0);
	static_assert(offsetof(MaterialConstants, EmissiveFactor) == 16);
	static_assert(offsetof(MaterialConstants, EmissiveStrength) == 28);
	static_assert(offsetof(MaterialConstants, Metallic) == 32);
	static_assert(offsetof(MaterialConstants, Roughness) == 36);
	static_assert(offsetof(MaterialConstants, NormalScale) == 40);
	static_assert(offsetof(MaterialConstants, OcclusionStrength) == 44);
	static_assert(offsetof(MaterialConstants, AlphaCutoff) == 48);
	static_assert(offsetof(MaterialConstants, Flags) == 52);
	static_assert(offsetof(MaterialConstants, Padding) == 56);
	static_assert(offsetof(MaterialConstants, UVTransform0) == 64);
	static_assert(offsetof(MaterialConstants, UVTransform1) == 80);

	// cbuffer b0, space0, 96 bytes. The four GTAO dispatches of Docs/design/06-Renderer.md
	// section 6.9 read this; ForwardPS does not, so the AO intensity and the bent
	// normal reach it through ViewConstants and the AmbientOcclusion texture instead.
	struct alignas(16) GTAOConstants
	{
		glm::vec2 AOResSize;      // 0: the resolution the AO passes work at
		glm::vec2 InvAOResSize;   // 8
		glm::vec2 FullResSize;    // 16: the internal resolution, which the upsample writes
		glm::vec2 InvFullResSize; // 24
		glm::vec2 ViewRayScale;   // 32: (tanHalfFovY * aspect, tanHalfFovY), or
								  //     (halfWidth, halfHeight) when orthographic
		float Radius;             // 40: AORadius, metres
		float RadiusToPixels;     // 44
		float FalloffMul;         // 48: -1 / falloffRange
		float FalloffAdd;         // 52: falloffFrom / falloffRange + 1
		uint32_t SliceCount;      // 56: from the preset
		uint32_t StepsPerSlice;   // 60
		uint32_t IsOrthographic;  // 64: 0 or 1
		float MaxRadiusPixels;    // 68: 0.25 * AOResSize.y
		uint32_t DenoiseStride;   // 72: 2 for the first denoise pass, 1 for the second
		uint32_t MipLevel;        // 76: the destination mip of PrefilterDepthCS
		// The depth linearisation bounds. Section 6.9's table stops at 80 bytes
		// and does not list them, but PrefilterDepthCS has to linearise the frame
		// depth and GTAOMainCS compares against the far plane, and a compute
		// shader binds nothing of set 0 -- so they travel in this buffer.
		float NearClip;    // 80: metres
		float FarClip;     // 84
		glm::vec2 Padding; // 88
	};
	static_assert(sizeof(GTAOConstants) == 96);
	static_assert(offsetof(GTAOConstants, AOResSize) == 0);
	static_assert(offsetof(GTAOConstants, InvAOResSize) == 8);
	static_assert(offsetof(GTAOConstants, FullResSize) == 16);
	static_assert(offsetof(GTAOConstants, InvFullResSize) == 24);
	static_assert(offsetof(GTAOConstants, ViewRayScale) == 32);
	static_assert(offsetof(GTAOConstants, Radius) == 40);
	static_assert(offsetof(GTAOConstants, RadiusToPixels) == 44);
	static_assert(offsetof(GTAOConstants, FalloffMul) == 48);
	static_assert(offsetof(GTAOConstants, FalloffAdd) == 52);
	static_assert(offsetof(GTAOConstants, SliceCount) == 56);
	static_assert(offsetof(GTAOConstants, StepsPerSlice) == 60);
	static_assert(offsetof(GTAOConstants, IsOrthographic) == 64);
	static_assert(offsetof(GTAOConstants, MaxRadiusPixels) == 68);
	static_assert(offsetof(GTAOConstants, DenoiseStride) == 72);
	static_assert(offsetof(GTAOConstants, MipLevel) == 76);
	static_assert(offsetof(GTAOConstants, NearClip) == 80);
	static_assert(offsetof(GTAOConstants, FarClip) == 84);

	// cbuffer b0, space0, 32 bytes. The bloom chain of section 6.10.2 reads this, one
	// write per dispatch: every dispatch has its own source and destination size. The
	// section says 16 bytes with only InvSourceSize, which works only while the shader
	// can derive the destination size from the source's; the upsampler bounds its
	// dispatch with the destination and the smallest level is clamped to 1 texel, so
	// the two are not always in a 2:1 relation. Both travel instead. ResultScale is
	// the section's own "bloom = U(0) / L": the upsample of the finest level is the
	// last writer of that level and nothing reads it afterwards, so it applies the
	// division the section places on the result, and every other dispatch sets it to
	// one because a coarser level feeds the next one up.
	struct alignas(16) BloomConstants
	{
		glm::vec2 InvSourceSize; // 0: 1 / the source texture's size
		glm::vec2 InvDestSize;   // 8: 1 / the destination's
		glm::vec2 DestSize;      // 16: the destination in texels, as floats
		float ResultScale;       // 24: 1 / L for the finest level's upsample, else 1
		float Padding;           // 28
	};
	static_assert(sizeof(BloomConstants) == 32);
	static_assert(offsetof(BloomConstants, InvSourceSize) == 0);
	static_assert(offsetof(BloomConstants, InvDestSize) == 8);
	static_assert(offsetof(BloomConstants, DestSize) == 16);
	static_assert(offsetof(BloomConstants, ResultScale) == 24);

	// cbuffer b0, space1, 16 bytes: section 6.10.4's table. A post pass binds this
	// at set 1's b0 in place of the material constants, because it reads a texture
	// and no material at all. The tonemapper itself is not here: it selects a
	// shader permutation, so it costs a pipeline rather than four bytes.
	struct alignas(16) TonemapConstants
	{
		uint32_t BloomEnabled; // 0: 0 or 1
		float BloomIntensity;  // 4: 0..1, the lerp of step 2
		float Vignette;        // 8: 0..1, the falloff of step 5
		uint32_t DebugView;    // 12: DebugViewMode, section 6.17 (M8.6)
	};
	static_assert(sizeof(TonemapConstants) == 16);
	static_assert(offsetof(TonemapConstants, BloomEnabled) == 0);
	static_assert(offsetof(TonemapConstants, BloomIntensity) == 4);
	static_assert(offsetof(TonemapConstants, Vignette) == 8);
	static_assert(offsetof(TonemapConstants, DebugView) == 12);

	// The rest of the post chain's constant buffer: what section 6.10.7's FXAA pass
	// needs and section 6.10.4's table does not. One buffer carries both passes'
	// fields -- a post pass reads a texture and no material, so set 1's b0 has a
	// single binding, and giving the anti-aliasing pass its own register would mean
	// a second layout item every other post pass ignores.
	//
	// The size of the texture in the pass's input slot, in texels: the anti-aliasing
	// pass searches neighbours in that texture, not in the one it writes.
	struct alignas(16) FxaaConstants
	{
		glm::vec2 InputTexelSize; // 0 within this struct: 1 / the input texture's size
		glm::vec2 Unused;         // 8: 0
	};
	static_assert(sizeof(FxaaConstants) == 16);
	static_assert(offsetof(FxaaConstants, InputTexelSize) == 0);

	// Common/Permutations.hlsli's two FXAA values. AntiAliasingMode lists its own
	// values the other way round -- FXAA is its zero -- so the permutation is asked
	// for by these names rather than by a cast.
	constexpr uint32_t FxaaPermutationOff = 0;
	constexpr uint32_t FxaaPermutationOn = 1;

	// The whole buffer, in the order the two passes' fields appear.
	struct PostPassConstants
	{
		TonemapConstants Tonemap;
		FxaaConstants Fxaa;
	};
	static_assert(sizeof(PostPassConstants) == 32);
	static_assert(offsetof(PostPassConstants, Fxaa) == sizeof(TonemapConstants));

	// cbuffer b0, space0, 48 bytes. Section 6.10.3's two dispatches share it: the
	// histogram reads the luminance range, the adaptation reads the percentile
	// cuts, the adaptation parameters and the mode. Both are written once a frame
	// each, from one CPU-side struct filled by RenderExposure.
	struct alignas(16) ExposureConstants
	{
		float MinLog2Luminance;     // 0: -10, the log2 of the darkest luminance binned
		float Log2LuminanceRange;   // 4: 30
		float LowPercentile;        // 8: 0.5
		float HighPercentile;       // 12: 0.95
		float DeltaTime;            // 16: unscaled frame time, seconds
		float AdaptationSpeed;      // 20: 1/s, PostProcess.AdaptationSpeed
		float ExposureCompensation; // 24: EV
		uint32_t Mode;              // 28: 0 auto, 1 manual (ExposureMode)
		float ManualExposure;       // 32: EV
		uint32_t SampleCount;       // 36: informational, the histogram's sample count
		uint32_t Reset;             // 40: 1 snaps the exposure to its target
		float Padding;              // 44
	};
	static_assert(sizeof(ExposureConstants) == 48);
	static_assert(offsetof(ExposureConstants, MinLog2Luminance) == 0);
	static_assert(offsetof(ExposureConstants, Log2LuminanceRange) == 4);
	static_assert(offsetof(ExposureConstants, LowPercentile) == 8);
	static_assert(offsetof(ExposureConstants, HighPercentile) == 12);
	static_assert(offsetof(ExposureConstants, DeltaTime) == 16);
	static_assert(offsetof(ExposureConstants, AdaptationSpeed) == 20);
	static_assert(offsetof(ExposureConstants, ExposureCompensation) == 24);
	static_assert(offsetof(ExposureConstants, Mode) == 28);
	static_assert(offsetof(ExposureConstants, ManualExposure) == 32);
	static_assert(offsetof(ExposureConstants, SampleCount) == 36);
	static_assert(offsetof(ExposureConstants, Reset) == 40);
	static_assert(offsetof(ExposureConstants, Padding) == 44);

	// 32 bytes.
	struct alignas(16) ClusterAABB
	{
		glm::vec4 Min; // xyz view-space, w = 0
		glm::vec4 Max;
	};
	static_assert(sizeof(ClusterAABB) == 32);
	static_assert(offsetof(ClusterAABB, Min) == 0);
	static_assert(offsetof(ClusterAABB, Max) == 16);

	// cbuffer b0, space0, 32 bytes. Every IBL dispatch of 06-Renderer.md
	// section 6.7.3 reads this one struct and uses the fields it needs; the
	// ones it does not are written as 0.
	struct alignas(16) IblConstants
	{
		uint32_t FaceSize;           // 0: destination face size in texels at MipLevel
		uint32_t MipLevel;           // 4: destination mip
		float Roughness;             // 8: perceptual, section 6.7.5
		uint32_t SampleCount;        // 12: section 6.7.5
		float SourceTexelSolidAngle; // 16: section 6.7.5
		float SourceMaxMip;          // 20: section 6.7.5
		uint32_t SourceWidth;        // 24: the equirect input, section 6.7.2 step 2
		uint32_t SourceHeight;       // 28
	};
	static_assert(sizeof(IblConstants) == 32);
	static_assert(offsetof(IblConstants, FaceSize) == 0);
	static_assert(offsetof(IblConstants, MipLevel) == 4);
	static_assert(offsetof(IblConstants, Roughness) == 8);
	static_assert(offsetof(IblConstants, SampleCount) == 12);
	static_assert(offsetof(IblConstants, SourceTexelSolidAngle) == 16);
	static_assert(offsetof(IblConstants, SourceMaxMip) == 20);
	static_assert(offsetof(IblConstants, SourceWidth) == 24);
	static_assert(offsetof(IblConstants, SourceHeight) == 28);

	// Light source types, the 52 field of LightData (06-Renderer.md 6.3.7).
	// LightData is declared next to ViewConstants, above; these two
	// constants go with the cluster code that fills the buffer.
	enum class LightType : uint32_t
	{
		Point = 0,
		Spot = 1,
	};

	// No shadow map yet: the field says "none" until M5.8 fills it in.
	constexpr uint32_t NoShadowIndex = 0xFFFFFFFFu;

	// The 8 bytes of push constants every mesh draw carries (06-Renderer.md
	// section 6.3.6). In HLSL it is the [[vk::push_constant]] global g_Draw of
	// Bindings.hlsli; the Vulkan backend fixes the push-constant range at
	// 0..size, so the slot only has to avoid b0 and b1 for nvrhi's validation.
	struct DrawConstants
	{
		uint32_t InstanceOffset; // 0: first InstanceData index of this draw
		uint32_t DrawFlags;      // 4: bit 0, the material is double-sided
	};
	static_assert(sizeof(DrawConstants) == 8);
	static_assert(offsetof(DrawConstants, InstanceOffset) == 0);
	static_assert(offsetof(DrawConstants, DrawFlags) == 4);
}
