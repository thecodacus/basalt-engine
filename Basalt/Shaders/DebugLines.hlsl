// Debug lines and other debug geometry, docs/design/06-Renderer.md section 6.6.8.
//
// Per-vertex linear RGBA from the DebugRenderer's line buffer. The vertex stage
// projects world-space positions with the view set's ViewProjection; the pixel
// stage writes the colour, divided by the frame's exposure so an HDR line stays a
// consistent brightness through the auto-exposure of section 6.10.3.
//
// Only two resources of the view set (06-Renderer.md section 6.3.6) are read, so
// they are declared here rather than through Common/Bindings.hlsli, whose other
// registers this shader would never touch. The DebugRenderer binds the frame's
// view binding set, which fills both.
//
// OVERLAY (Common/Permutations.hlsli) picks the two passes of section 6.6.1: 0 is
// pass 8, depth-tested into the HDR SceneColor, so the colour is still linear and
// exposure-normalised; 1 is pass 13, the LDR overlay over the finished image,
// where the colour is authored in the display space and written as it is.

#include "Common/Permutations.hlsli"
#include "Common/ShaderInterop.hlsli"

cbuffer ViewConstantsBuffer : register(b0, space0)
{
	ViewConstants View;
};

StructuredBuffer<float> ExposureBuffer : register(t11, space0); // 4 entries

struct DebugVertexInput
{
	float3 Position : POSITION; // world space
	float4 Colour : COLOR0;     // linear RGBA
};

struct DebugVertexOutput
{
	float4 Position : SV_Position;
	float4 Colour : COLOR0;
};

DebugVertexOutput DebugLinesVS(DebugVertexInput input)
{
	DebugVertexOutput output;
	// Positions arrive in world space from the debug line buffer.
	output.Position = mul(float4(input.Position, 1.0), View.ViewProjection);
	output.Colour = input.Colour;
	return output;
}

float4 DebugLinesPS(DebugVertexOutput input) : SV_Target0
{
#if OVERLAY == OVERLAY_LDR
	// Pass 13: the overlay writes the finished display-space image, so the colour is
	// written as authored and the exposure has already been applied upstream.
	return float4(input.Colour.rgb, input.Colour.a);
#else
	// Pass 8: the line is drawn into the HDR SceneColor before the tonemap, so it is
	// divided by the frame's exposure the way section 6.10.3's tonemap expects.
	const float exposure = max(ExposureBuffer[0], 1e-4);
	return float4(input.Colour.rgb / exposure, input.Colour.a);
#endif
}