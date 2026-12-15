// Screen-space editor overlay, docs/design/06-Renderer.md section 6.13.
// NOTE (M9): the overlay quad list and OverlayConstants arrive with the
// editor; the entry points and the vertex format are fixed here. The vertex
// shader outputs clip-space positions directly (OverlayVS, 06 section 6.13).

struct OverlayVSInput
{
	float2 Position : POSITION; // already clip-space, from OverlayConstants
	float2 UV : TEXCOORD0;
	float4 Color : COLOR0;
};

struct OverlayVSOutput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
	float4 Color : COLOR0;
};

OverlayVSOutput OverlayVS(OverlayVSInput input)
{
	OverlayVSOutput output;
	output.Position = float4(input.Position, 0.0, 1.0);
	output.UV = input.UV;
	output.Color = input.Color;
	return output;
}

float4 OverlayPS(OverlayVSOutput input) : SV_Target0
{
	// Mode 0 solid, 1 textured, 2 SDF: the colour is pre-multiplied on the
	// CPU except for the textured modes (06 section 6.13).
	return input.Color;
}