// Equirectangular HDRI to the faces of the radiance cube,
// docs/design/06-Renderer.md section 6.7.2 step 2.
//
// The output is a `RWTexture2DArray<float4>` whose six layers are the six cube
// faces, not the cube itself: nvrhi's Vulkan backend gives a cube texture only
// `VK_IMAGE_VIEW_TYPE_CUBE` views (vulkan-texture.cpp
// textureDimensionToImageViewType), created without
// VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT, so there is no single-face
// RWTexture2D to bind as a UAV and one dispatch cannot address a face of a cube
// image. The generator of Renderer/IblGenerator.cpp therefore writes this
// intermediate and copies each (mip, face) pair into the cube afterwards, which
// is a plain `vkCmdCopyImage` between two 2D images: cube-ness lives in the
// image *view* type, not in the image, so the copy rules do not care.
//
// The face order of the layers is the EENV blob order of
// 04-AssetSystem.md section 4.6.2, which is also the order Vulkan numbers the
// faces of a cube image, so layer f copies to face f.

#include "Common/Math.hlsli"
#include "Common/ShaderInterop.hlsli"

cbuffer IblConstantsBuffer : register(b0, space0)
{
	IblConstants Ibl;
};

// The sanitised, 2:1, firefly-clamped source of section 6.7.2 step 1:
// RGBA32_FLOAT, no mips.
Texture2D<float4> Equirect : register(t0, space0);
// Linear, wrap U (u is an angle), clamp V (the poles), mip 0.
SamplerState LinearWrapUClampV : register(s0, space0);

RWTexture2DArray<float4> Faces : register(u0, space0);

[numthreads(8, 8, 1)]
void EquirectToCubeCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	if (dispatchThreadId.x >= Ibl.FaceSize || dispatchThreadId.y >= Ibl.FaceSize)
	{
		return;
	}

	const float3 direction = CubeTexelToDirection(dispatchThreadId.z, (dispatchThreadId.xy + 0.5) / float(Ibl.FaceSize));
	const float2 centre = EquirectDirectionToUv(direction);

	// Four sub-samples a quarter texel from the centre of this one, so a
	// one-texel firefly in the source does not land whole in one cube texel.
	const float subSampleOffset = 0.25 / float(Ibl.FaceSize);
	float3 radiance = float3(0.0, 0.0, 0.0);
	[unroll]
	for (uint sample = 0u; sample < 4u; ++sample)
	{
		const float2 offset = float2(sample & 1u ? 1.0 : -1.0, sample & 2u ? 1.0 : -1.0) * subSampleOffset;
		radiance += Equirect.SampleLevel(LinearWrapUClampV, centre + offset, 0).rgb;
	}

	Faces[dispatchThreadId] = float4(radiance * 0.25, 1.0);
}