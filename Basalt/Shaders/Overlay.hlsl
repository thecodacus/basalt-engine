// Screen-space overlay: UI, screen text and the overlay half of the debug
// geometry, docs/design/06-Renderer.md section 6.13.3.
//
// Pass 13 draws into the finished Output with no depth, so nothing here shares a
// register with a scene pass: this file declares its own set 0 constants and its
// own set 1 texture and sampler, and it includes neither Common/Bindings.hlsli
// nor Common/PostBindings.hlsli, because both claim register b0 of the set this
// shader puts OverlayConstants in.
//
// The vertex format is fixed by the section: 36 bytes, POSITION in *output
// framebuffer pixels*, TEXCOORD0, COLOR0 linear RGBA and a MODE index.

#include "Common/ColorSpace.hlsli"

// Section 6.13.3's OverlayConstants: 16 bytes, a volatile CB.
cbuffer OverlayConstants : register(b0, space0)
{
	float2 InvOutputSize; // 1 / output framebuffer size in pixels
	float2 Padding;       // 0, so the CB is 16 bytes
};

// The font's signed-distance atlas, or the texture of a DrawImage call. A new
// draw starts whenever this changes, so the binding set is rebuilt per texture
// rather than per draw.
Texture2D<float> OverlayTexture : register(t0, space1);
SamplerState OverlaySampler : register(s0, space1);

struct OverlayVSInput
{
	float2 Position : POSITION; // output framebuffer pixels
	float2 UV : TEXCOORD0;
	float4 Color : COLOR0; // linear RGBA
	uint Mode : MODE0;     // 0 solid, 1 textured, 2 SDF
};

struct OverlayVSOutput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
	float4 Color : COLOR0;
	uint Mode : MODE0;
};

OverlayVSOutput OverlayVS(OverlayVSInput input)
{
	OverlayVSOutput output;
	// One Y flip, and no more: NDC is Y-up (section 6.1.1) while the section's
	// pixel space is Y-down from the top-left of the game view.
	const float2 clip = input.Position * InvOutputSize * float2(2.0, -2.0) + float2(-1.0, 1.0);
	output.Position = float4(clip, 0.0, 1.0);
	output.UV = input.UV;
	output.Color = input.Color;
	output.Mode = input.Mode;
	return output;
}

float4 OverlayPS(OverlayVSOutput input) : SV_Target0
{
	float4 colour = input.Color;

	[branch]
	if (input.Mode == 1u)
	{
		// A UI texture is authored as sRGB, so its texel is decoded before the
		// tint and the result is encoded again on the way out.
		// The overlay's texture is one channel: a UI image is a greyscale mask or
		// an icon's alpha, and a colour image would be drawn through a material.
		// Three copies of it tint the quad without changing its hue.
		const float mask = OverlayTexture.Sample(OverlaySampler, input.UV);
		colour.rgb *= SrgbToLinear(float3(mask, mask, mask));
	}
	[branch]
	if (input.Mode == 2u)
	{
		// Section 6.13.3's SDF edge: the atlas holds a distance in [0, 1] with
		// 0.5 on the glyph's edge, and the derivative of that distance is what
		// turns the threshold into a one-pixel-wide ramp at any size.
		const float distance = OverlayTexture.Sample(OverlaySampler, input.UV).r;
		const float width = 0.7 * fwidth(distance);
		colour.a *= smoothstep(0.5 - width, 0.5 + width, distance);
	}

	// Blending happens in sRGB space on Output, the accepted convention for UI
	// (section 6.13.3), so the colour is encoded here and nowhere upstream.
	return float4(LinearToSrgb(colour.rgb), colour.a);
}
