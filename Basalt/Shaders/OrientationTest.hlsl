// Orientation test shader, docs/design/06-Renderer.md section 6.1.5
// ("Renderer: clip-space orientation and winding"). Draws world-space quads
// through the real per-view path (ViewConstants.ViewProjection, the same
// register DebugLines.hlsl reads), so the test exercises the projection
// matrices, the Y-up NDC convention, front-face winding and reversed-Z depth
// in an actual pipeline. The engine never uses this file; the test's texture render
// pairs Common/Fullscreen.hlsl's FullscreenVS with Present.hlsl's PresentPS
// instead. No permutations (13-Testing.md section 13.3.2).

#include "Common/Bindings.hlsli"

struct OrientationVSInput
{
	float3 Position : POSITION;
	float4 Color : COLOR0;
};

struct OrientationVSOutput
{
	float4 Position : SV_Position;
	float4 Color : COLOR0;
};

OrientationVSOutput OrientationVS(OrientationVSInput input)
{
	OrientationVSOutput output;
	output.Position = mul(float4(input.Position, 1.0), View.ViewProjection);
	output.Color = input.Color;
	return output;
}

float4 OrientationPS(OrientationVSOutput input) : SV_Target0
{
	return input.Color;
}
