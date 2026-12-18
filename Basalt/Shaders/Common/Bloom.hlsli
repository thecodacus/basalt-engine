// The bloom chain's shared declarations (06-Renderer.md section 6.10.2).
//
// Both entry points of Bloom.hlsl read the same constant buffer, and neither binds
// anything of set 0: a compute pass gets everything it needs from its own buffer and
// its own bindings, so neither dispatch can share a layout with the view.

cbuffer BloomConstants : register(b0, space0)
{
	float2 InvSourceSize; // 1 / the source texture's size
	float2 InvDestSize;   // 1 / the destination's
	float2 DestSize;      // the destination in texels
	float ResultScale;    // 1 / L for the finest level's upsample, 1 elsewhere
	float Padding;
};

// The chain is written through typed UAVs, so the format of the view has to be the
// format the SPIR-V declares -- the rule that makes the AO targets RGBA32_FLOAT
// (section 6.9.1).
RWTexture2D<float4> BloomOutput : register(u0, space0);

// A compute pass binds nothing of the view (section 6.3.6), so the sampler is its
// own: min/mag/mip linear with clamp-to-edge, the filter a downsample chain wants.
SamplerState LinearClampBloom : register(s0, space0);

// Every tap of section 6.10.2 is sanitised before it is averaged: SceneColor is a
// half-float HDR target, an emissive material can push a channel to infinity, and
// one NaN spreading along the chain would black out the whole frame.
float4 SanitizeTap(float4 value)
{
	return (all(isfinite(value))) ? value : float4(0.0f, 0.0f, 0.0f, 0.0f);
}

float Luminance(float3 color)
{
	return dot(color, float3(0.2126, 0.7152, 0.0722));
}
