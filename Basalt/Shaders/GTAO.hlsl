// Step 1 of ground-truth ambient occlusion, docs/design/06-Renderer.md
// section 6.9.2: the depth pyramid the horizon search reads. The three passes
// after it live in GTAOResolve.hlsl, which declares a different set of
// registers -- see the note there and in this file's register block.
//
// Dispatched over the AO resolution, in groups of 8x8x1 (section 6.9.1).
//
// MIP0 = 1 linearises the frame's depth buffer; MIP0 = 0 builds level k from
// level k - 1 with the rotated grid of McGuire et al. 2012, which is what keeps
// a plain box subsample from aliasing the horizon search into stripes.
//
// The pass binds no part of set 0: GTAOConstants carries everything it needs,
// down to the near and far planes the depth linearisation uses.
#include "Common/ShaderInterop.hlsli"
#include "Common/Math.hlsli"
#include "Common/GTAO.hlsli"
#include "Common/Permutations.hlsli"

// One register map serves the file's two permutations, so the SRV half of the
// image the UAV writes is bound to the level this dispatch reads rather than to
// the whole pyramid: one subresource of an image may only be in one layout at a
// time, and nvrhi derives the layout from the descriptor.
Texture2D<float> AODepthMips : register(t0, space0); // the level MIP0 = 0 reads
Texture2D<float> Depth : register(t1, space0);       // the frame's D32 depth
RWTexture2D<float> GtaoDepthDestination : register(u0, space0); // the level written

[numthreads(8, 8, 1)]
void PrefilterDepthCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	const uint2 destination = uint2(dispatchThreadId.xy);
	if (any(destination >= GtaoPyramidSize(Params.MipLevel)))
	{
		return;
	}

#if MIP0 == MIP0_FROM_DEPTH
	const uint2 source = destination * (GtaoIsHalfResolution() ? 2u : 1u);
	const uint2 internalSize = uint2(Params.FullResSize);
	if (any(source >= internalSize))
	{
		// Only reachable when the internal size is not an exact multiple of two,
		// where the AO image is a texel wider than the halved depth buffer.
		GtaoDepthDestination[destination] = Params.FarClip;
		return;
	}
	GtaoDepthDestination[destination] = GtaoLinearize(Depth.Load(int3(int2(source), 0)));
#else
	// mip_k[x, y] = mip_{k-1}[2x + ((y AND 1) XOR 1), 2y + ((x AND 1) XOR 1)].
	const uint2 sourceSize = GtaoPyramidSize(Params.MipLevel - 1u);
	const uint2 source = uint2(
		destination.x * 2u + ((destination.y & 1u) ^ 1u),
		destination.y * 2u + ((destination.x & 1u) ^ 1u));
	const uint2 clamped = min(source, sourceSize - uint2(1u, 1u));
	GtaoDepthDestination[destination] = AODepthMips.Load(int3(int2(clamped), int(Params.MipLevel - 1u)));
#endif
}