// Anti-aliasing and resample, docs/design/06-Renderer.md section 6.10.7.
// FullscreenVS (Common/Fullscreen.hlsl) over Ldr, into Output.
//
// M5.7 delivers the FXAA = 0 half: the bilinear copy, which is also the
// RenderScale resample when the internal resolution differs from the output.
// FXAA 3.11 arrives in M8.5.

#include "Common/Bindings.hlsli"
#include "Common/Permutations.hlsli"

struct FxaaPSInput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
};

float4 FxaaPS(FxaaPSInput input) : SV_Target0
{
	// Ldr is bound in the BaseColorMap slot of set 1, as every pass of the post
	// chain does.
	//
	// NOTE (M8.5): FXAA 3.11 PC Quality, preset 29 (Lottes 2011), for FXAA_ON.
	// It reads the luma the tonemap pass left in .a and branches on FXAA here.
	return BaseColorMap.Sample(LinearClamp, input.UV);
}
