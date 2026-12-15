// Editor icon billboards, docs/design/06-Renderer.md section 6.12.5.
// NOTE (M9): billboarding and the icon atlas arrive with the editor; the
// entry points and the ID_PASS permutation are fixed here.

#include "Common/Bindings.hlsli"
#include "Common/Permutations.hlsli"

struct IconsVSInput
{
	float3 Position : POSITION;
	float2 TexCoord : TEXCOORD0;
};

struct IconsVSOutput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
};

IconsVSOutput IconsVS(IconsVSInput input)
{
	// NOTE (M9): camera-facing billboard transform arrives with the editor.
	IconsVSOutput output;
	output.Position = mul(float4(input.Position, 1.0), View.ViewProjection);
	output.UV = input.TexCoord;
	return output;
}

float4 IconsPS(IconsVSOutput input) : SV_Target0
{
#if ID_PASS == ID_PASS_ICON
	// NOTE (M9): write the entity ID instead of the visible colour.
	return float4(0.0, 1.0, 0.0, 1.0);
#else
	float4 icon = BaseColorMap.Sample(BaseColorSampler, input.UV);
	return icon;
#endif
}