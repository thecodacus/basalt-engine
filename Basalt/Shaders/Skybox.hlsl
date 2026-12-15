// Skybox, docs/design/06-Renderer.md section 6.11.
// NOTE (M6): full sky (SH ambient fallback, sun disc, clouds) arrives with
// the IBL milestone; this reconstructs the view ray and samples the radiance
// cube. Drawn with FullscreenVS (Common/Fullscreen.hlsl).

#include "Common/Bindings.hlsli"

struct SkyboxPSInput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
};

float4 SkyboxPS(SkyboxPSInput input) : SV_Target0
{
	// uv 0..1 with +Y down; ViewRayScale carries the cone half-angles.
	float2 ndc = input.UV * 2.0 - 1.0;
	float3 direction = normalize(mul((float3x3)View.InverseView, float3(ndc * View.ViewRayScale, 1.0)));
	float3 radiance = SkyRadiance.Sample(LinearClamp, direction).rgb;
	return float4(radiance, 1.0);
}