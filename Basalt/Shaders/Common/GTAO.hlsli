// The constant buffer and the geometry helpers the four GTAO entry points
// share. GTAO.hlsl and GTAOResolve.hlsl have to declare their texture
// registers separately -- see the register comment in each -- so what they have
// in common lives here: the cbuffer itself and the reconstruction the search,
// the denoise and the upsample all need.
//
// Include after Common/ShaderInterop.hlsli, which declares GTAOConstants, and
// after Common/Math.hlsli, whose linearisation the last helper wraps.

cbuffer GTAOConstantsBuffer : register(b0, space0)
{
	GTAOConstants Params;
};

// The size of one level of the depth pyramid. Every level halves the one above
// it and the base is AOResSize, so level k is ceil(AOResSize / 2^k); clamping
// to that is the PointClamp the search needs, because a coordinate inside the
// base level is not necessarily inside a smaller one.
uint2 GtaoPyramidSize(uint mip)
{
	const uint shift = min(mip, 16u);
	const uint2 divisor = uint2(1u << shift, 1u << shift);
	return max(uint2(1u, 1u), (uint2(Params.AOResSize) + divisor - uint2(1u, 1u)) / divisor);
}

// Whether the chain works at half the internal resolution. The two resolutions
// in the constants answer it exactly -- the renderer writes AOResSize as either
// half or all of FullResSize -- so no separate flag is needed and a size that
// is odd still gives the right answer.
bool GtaoIsHalfResolution()
{
	return (Params.FullResSize.x != Params.AOResSize.x) || (Params.FullResSize.y != Params.AOResSize.y);
}

// The AO-resolution pixel mapped onto the internal-resolution buffer it reads
// normals and depth from.
uint2 GtaoToInternalPixel(uint2 pixel)
{
	return pixel * (GtaoIsHalfResolution() ? 2u : 1u);
}

// A view-space point behind a pixel of the AO image, `pixel` fractional. NDC is
// Y-up (section 6.1.1), so the screen y axis is flipped here and nowhere else
// in the pass.
float3 GtaoViewPos(float2 pixel, float zLinear)
{
	const float2 ndc = float2(pixel * Params.InvAOResSize) * 2.0f - 1.0f;
	const float2 ray = ndc * Params.ViewRayScale;
	if (Params.IsOrthographic != 0u)
	{
		return float3(ray.x, ray.y, -zLinear);
	}
	return float3(ray.x * zLinear, ray.y * zLinear, -zLinear);
}

// The view-space distance behind a depth-buffer texel, in metres.
float GtaoLinearize(float depth)
{
	if (Params.IsOrthographic != 0u)
	{
		return LinearizeDepthOrtho(depth, Params.NearClip, Params.FarClip);
	}
	return LinearizeDepthPerspective(depth, Params.NearClip, Params.FarClip);
}