// FXAA resolve, docs/design/06-Renderer.md section 6.10.8.
// NOTE (M8): FXAA 3.11 arrives with post-processing; FXAA_OFF is the plain
// bilinear copy. Drawn with FullscreenVS (Common/Fullscreen.hlsl).

#include "Common/Bindings.hlsli"
#include "Common/Permutations.hlsli"

struct FxaaPSInput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
};

float4 FxaaPS(FxaaPSInput input) : SV_Target0
{
	// The scene texture is bound in BaseColorMap (set 1) by the post chain.
	return BaseColorMap.Sample(LinearClamp, input.UV);
}