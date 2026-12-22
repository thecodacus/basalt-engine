// World-space text, docs/design/06-Renderer.md section 6.13.5 (pass 7).
//
// The glyph placement is section 6.13.2's layout, already applied on the CPU:
// WorldTextRenderer turns each TextQuad into four world-space corners in the text's
// local plane, with the §6.13.5 orientation and the +Y-up negation baked in. What
// is left here is the projection and the signed-distance edge, which is the same
// math as the overlay's mode 2 -- in linear HDR rather than in sRGB, so the text
// keeps its nominal brightness instead of being tone-mapped down like the scene.

// This file declares its own registers instead of including Common/Bindings.hlsli:
// pass 7 binds the text's own constants and its own atlas, not a material's.
cbuffer WorldTextConstants : register(b0, space0)
{
	// Column-major View * Projection.
	float4x4 ViewProjection;
	float InverseExposure;
	float2 Padding;
};

// Section 6.13.1's atlas: R8_UNORM, one channel, sampled but never written here.
Texture2D<float> GlyphAtlas : register(t0, space1);
SamplerState GlyphSampler : register(s0, space1);

struct WorldTextVSInput
{
	float3 Position : POSITION; // world space
	float2 TexCoord : TEXCOORD0;
	float4 Colour : COLOR0; // linear RGBA
};

struct WorldTextVSOutput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
	float4 Colour : COLOR0;
};

WorldTextVSOutput WorldTextVS(WorldTextVSInput input)
{
	WorldTextVSOutput output;
	output.Position = mul(float4(input.Position, 1.0), ViewProjection);
	output.UV = input.TexCoord;
	output.Colour = input.Colour;
	return output;
}

float4 WorldTextPS(WorldTextVSOutput input) : SV_Target0
{
	// Section 6.13.5's inverse exposure: like the debug lines, the text is authored
	// in linear HDR at its nominal brightness and the frame's exposure is divided
	// out, so brightening the scene does not wash the label out.
	const float3 colour = input.Colour.rgb * input.Colour.a * InverseExposure;

	// Section 6.13.3's mode 2: the atlas holds a signed distance, 0.5 is the edge,
	// and the ramp's width follows the screen-space derivative so the glyph stays
	// about one pixel wide at any distance.
	const float distance = GlyphAtlas.Sample(GlyphSampler, input.UV);
	const float width = 0.7 * fwidth(distance);
	const float coverage = smoothstep(0.5 - width, 0.5 + width, distance);

	return float4(colour, input.Colour.a * coverage);
}