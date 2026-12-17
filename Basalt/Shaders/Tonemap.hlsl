// Tone mapping, docs/design/06-Renderer.md sections 6.10.4, 6.10.5 and 6.10.9.
// FullscreenVS (Common/Fullscreen.hlsl) over the SceneColor, into Ldr.
//
// M5.7 delivers the temporary output of 16-ImplementationPlan.md: the linear
// clamp of step 4 and the encoding of steps 6 to 8. Bloom (step 2), the exposure
// (step 3) and the vignette (step 5) arrive with post-processing in M8, and with
// them TonemapConstants, which is why this pass binds no constant buffer.

#include "Common/Bindings.hlsli"
#include "Common/ColorSpace.hlsli"
#include "Common/Math.hlsli"
#include "Common/Permutations.hlsli"

struct TonemapPSInput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
};

float4 TonemapPS(TonemapPSInput input) : SV_Target0
{
	// Step 1. The pass input is bound in the BaseColorMap slot of set 1, like
	// every other fullscreen pass of the post chain.
	const float3 hdr = BaseColorMap.Sample(PointClamp, input.UV).rgb;

	// Step 4. The temporary tonemapper is the linear clamp; M8.4 replaces the
	// three non-linear branches below with ACES, AgX and Khronos PBR Neutral.
#if TONEMAPPER == TONEMAPPER_LINEAR
	const float3 tone = saturate(hdr);
#else
	// NOTE (M8.4): the tonemappers of section 6.10.4.
	const float3 tone = saturate(hdr);
#endif

	// Step 6, and the vignette of step 5, which is zero until M8.4 lands.
	float3 srgb = LinearToSrgb(saturate(tone));

	// Step 7: a dither before the 8-bit quantisation, so a smooth gradient does
	// not band.
	const float dither = (InterleavedGradientNoise(input.Position.xy) - 0.5) / 255.0;
	srgb = saturate(srgb + dither);

	// Step 8: alpha holds the luma of the encoded colour, which is what FXAA
	// reads in section 6.10.7.
	return float4(srgb, dot(srgb, float3(0.299, 0.587, 0.114)));
}
