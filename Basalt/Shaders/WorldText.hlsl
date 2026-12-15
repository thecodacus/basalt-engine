// World-space text labels, docs/design/06-Renderer.md section 6.16.
// NOTE (M9): glyph atlas sampling and billboarding arrive with the label
// system; the entry points are fixed here.

#include "Common/Bindings.hlsli"

struct WorldTextVSInput
{
	float3 Position : POSITION;
	float2 TexCoord : TEXCOORD0;
};

struct WorldTextVSOutput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
};

WorldTextVSOutput WorldTextVS(WorldTextVSInput input)
{
	// NOTE (M9): billboard transform from ViewConstants arrives with the
	// label pass; for now the quad is drawn in world space.
	WorldTextVSOutput output;
	output.Position = mul(View.ViewProjection, float4(input.Position, 1.0));
	output.UV = input.TexCoord;
	return output;
}

float4 WorldTextPS(WorldTextVSOutput input) : SV_Target0
{
	// NOTE (M9): the glyph atlas is bound in BaseColorMap (set 1).
	float4 glyph = BaseColorMap.Sample(BaseColorSampler, input.UV);
	return float4(glyph.aaa, glyph.a);
}