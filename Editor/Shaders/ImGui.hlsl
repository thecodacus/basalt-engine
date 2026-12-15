// ImGui draw pass, docs/design/06-Renderer.md section 6.13 (editor UI).
// NOTE (M9): the real ImGui shader samples the font atlas with ImGui's own
// vertex format; this fixes the entry points. The pass binds the atlas in
// BaseColorMap (set 1).

#include "Common/Bindings.hlsli"

struct ImGuiVSInput
{
	float2 Position : POSITION; // clip-space, filled by ImGui
	float2 UV : TEXCOORD0;
	float4 Color : COLOR0;
};

struct ImGuiVSOutput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
	float4 Color : COLOR0;
};

ImGuiVSOutput ImGuiVS(ImGuiVSInput input)
{
	ImGuiVSOutput output;
	output.Position = float4(input.Position, 0.0, 1.0);
	output.UV = input.UV;
	output.Color = input.Color;
	return output;
}

float4 ImGuiPS(ImGuiVSOutput input) : SV_Target0
{
	float4 texel = BaseColorMap.Sample(PointClamp, input.UV);
	return input.Color * texel;
}