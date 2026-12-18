// Tone mapping, docs/design/06-Renderer.md sections 6.10.4, 6.10.5 and 6.10.9.
// FullscreenVS (Common/Fullscreen.hlsl) over the SceneColor, into Ldr.
//
// M5.7 delivers the temporary output of 16-ImplementationPlan.md: the linear
// clamp of step 4 and the encoding of steps 6 to 8. M8.2 adds the bloom composite
// (step 2) and with it the first two fields of TonemapConstants. The exposure
// (step 3) in M8.3. M8.4 adds the four tonemappers of step 4 and the vignette of
// step 5, which leaves step 8's debug view (section 6.17) for M8.6.

#include "Common/ColorSpace.hlsli"
#include "Common/DebugView.hlsli"
#include "Common/Math.hlsli"
#include "Common/Permutations.hlsli"
#include "Common/PostBindings.hlsli"
#include "Common/Tonemap.hlsli"

// cbuffer b0, space1, 16 bytes (section 6.10.4). A post pass binds its own
// constants here in place of MaterialConstants, because it reads no material.
cbuffer TonemapConstants : register(b0, space1)
{
	uint BloomEnabled;
	float BloomIntensity;
	float Vignette;
	// Section 6.17's debug views, which M8.6 wires up; ignored until then.
	uint DebugView;
};

// The bloom chain's finest level: t12 of set 0, next to the occlusion and the
// exposure buffer, because a post pass reads it through the frame's view.
Texture2D<float4> BloomChain : register(t12, space0);

struct TonemapPSInput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
};

float4 TonemapPS(TonemapPSInput input) : SV_Target0
{
	// Step 1. The pass input is bound in the PostInput slot of set 1, like
	// every other fullscreen pass of the post chain.
	float3 hdr = PostInput.Sample(PointClamp, input.UV).rgb;

	// Section 6.17's views that are not pictures of the frame: the normal, the
	// occlusion and the fragment count are display-referred numbers the forward pass
	// wrote directly, so steps 2 to 5 do not apply to them and the value goes
	// straight to the encode.
	float3 srgb;
	if (DebugView == DebugViewNormals || DebugView == DebugViewAmbientOcclusion)
	{
		srgb = LinearToSrgb(saturate(hdr));
	}
	else if (DebugView == DebugViewOverdraw)
	{
		// The count is accumulated in the red channel; the other two are the same
		// number, because the forward pass adds grey.
		srgb = LinearToSrgb(saturate(OverdrawRamp(hdr.r)));
	}
	else
	{
		// Step 2: the finest level of the bloom chain, mixed in rather than added, so
		// an intensity of 1 gives a pixel its own glow instead of blowing it out. The
		// pass binds a black 1x1 when the scene turned bloom off, so the branch is not
		// the only thing that makes this a no-op then.
		if (BloomEnabled != 0u)
		{
			const float3 bloom = BloomChain.Sample(LinearClamp, input.UV).rgb;
			hdr = lerp(hdr, bloom, saturate(BloomIntensity));
		}

		// Step 3: the exposure of section 6.10.3, applied before the curve so the
		// curve sees the frame's real HDR range. ExposureBuffer[0] is the multiplier
		// the adaptation wrote this frame; the forward pass reads the same buffer at
		// the same register, so a frame with no exposure pass reads the renderer's
		// neutral substitute of 1.
		hdr *= ExposureBuffer[0];

		// Step 4: the curve the scene asked for, one permutation per tonemapper, so a
		// scene that never changes it costs nothing over the linear clamp.
		const float3 tone = TonemapColor(hdr);

		// Step 5: the vignette, a squared falloff that is 1 at the corners and 0 at
		// the centre. It is applied to the tone, before the encode, because a vignette
		// is a property of the exposure rather than of the display.
		const float d = length(input.UV - 0.5) * 1.41421356;
		const float3 vignetted = tone * (1.0 - Vignette * d * d);

		// Step 6.
		srgb = LinearToSrgb(saturate(vignetted));
	}

	// Step 7: a dither before the 8-bit quantisation, so a smooth gradient does
	// not band.
	const float dither = (InterleavedGradientNoise(input.Position.xy) - 0.5) / 255.0;
	srgb = saturate(srgb + dither);

	// Step 8: alpha holds the luma of the encoded colour, which is what FXAA
	// reads in section 6.10.7.
	return float4(srgb, dot(srgb, float3(0.299, 0.587, 0.114)));
}
