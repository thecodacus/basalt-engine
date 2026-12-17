// Radiance cube downsample, docs/design/06-Renderer.md section 6.7.2 step 3:
// one mip of the six-face intermediate of EquirectToCube.hlsl from the one
// before it, as the average of the four same-face children of every texel.
//
// Both resources are single-mip `Texture2DArray`s (one per mip level) rather
// than views into a multi-mip array, because nvrhi has no texture view API: a
// bound texture addresses its own mip 0 only. The generator copies every
// (mip, face) pair into the cube after the chain is complete.

#include "Common/ShaderInterop.hlsli"

cbuffer IblConstantsBuffer : register(b0, space0)
{
	IblConstants Ibl;
};

// Mip Ibl.MipLevel - 1: twice Ibl.FaceSize per side.
Texture2DArray<float4> SourceFaces : register(t0, space0);
// Point, clamp: the box filter reads texel centres and nothing else. DXC has no
// Load overload for an arrayed texture, so the four children come from
// SampleLevel at exact centres with a point sampler, which is the same texel.
SamplerState PointClamp : register(s0, space0);

// Mip Ibl.MipLevel: Ibl.FaceSize per side.
RWTexture2DArray<float4> Faces : register(u0, space0);

[numthreads(8, 8, 1)]
void CubeDownsampleCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	if (dispatchThreadId.x >= Ibl.FaceSize || dispatchThreadId.y >= Ibl.FaceSize)
	{
		return;
	}

	// The face size is a power of two, so the four children of every texel are
	// inside the source and the box filter needs no edge clamp.
	const float sourceSize = 2.0 * float(Ibl.FaceSize);
	float4 sum = float4(0.0, 0.0, 0.0, 0.0);
	[unroll]
	for (uint offsetY = 0u; offsetY < 2u; ++offsetY)
	{
		[unroll]
		for (uint offsetX = 0u; offsetX < 2u; ++offsetX)
		{
			const float2 child = 2.0 * float2(dispatchThreadId.xy) + float2(offsetX, offsetY);
			sum += SourceFaces.SampleLevel(PointClamp, float3(child + 0.5, float(dispatchThreadId.z)) / float3(sourceSize, sourceSize, 1.0), 0.0);
		}
	}

	Faces[dispatchThreadId] = sum * 0.25;
}