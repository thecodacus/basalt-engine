// Debug lines, docs/design/06-Renderer.md section 6.17.
// NOTE (M9): per-vertex colours, depth test state and the overlay variant
// arrive with the editor; the entry points and permutations are fixed here.

#include "Common/Bindings.hlsli"
#include "Common/Permutations.hlsli"

struct DebugLineVSOutput
{
	float4 Position : SV_Position;
};

DebugLineVSOutput DebugLinesVS(float3 position : POSITION)
{
	DebugLineVSOutput output;
	// Positions arrive in world space from the debug line buffer.
	output.Position = mul(float4(position, 1.0), View.ViewProjection);
	return output;
}

float4 DebugLinesPS() : SV_Target0
{
#if OVERLAY == OVERLAY_LDR
	return float4(1.0, 0.2, 0.8, 1.0);
#else
	return float4(8.0, 1.6, 6.4, 1.0); // HDR magenta; tone mapping brings it back.
#endif
}