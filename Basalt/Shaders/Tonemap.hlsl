// Tone mapping, docs/design/06-Renderer.md sections 6.10.4 and 6.10.9.
// NOTE (M8): exposure from ExposureBuffer and the four tone mappers arrive
// with post-processing; the permutation handling is fixed here. Drawn with
// FullscreenVS (Common/Fullscreen.hlsl).

#include "Common/Bindings.hlsli"
#include "Common/Permutations.hlsli"

struct TonemapPSInput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
};

float4 TonemapPS(TonemapPSInput input) : SV_Target0
{
	float3 hdr = BaseColorMap.Sample(PointClamp, input.UV).rgb;

#if TONEMAPPER == TONEMAPPER_LINEAR
	return float4(saturate(hdr), 1.0);
#else
	// NOTE (M8): ACES, AgX and Khronos PBR Neutral arrive with post.
	return float4(saturate(hdr), 1.0);
#endif
}