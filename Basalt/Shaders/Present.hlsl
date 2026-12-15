// Final blit to the swapchain, docs/design/06-Renderer.md section 6.10.9.
// FullscreenVS + a 1:1 copy through Output (handles the RGBA -> BGRA
// swizzle). The present pass has its own single binding: the scene texture
// and a point sampler (no view or material bindings).

Texture2D<float4> g_Scene : register(t0, space0);
SamplerState g_PointClamp : register(s0, space0);

struct PresentPSInput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
};

float4 PresentPS(PresentPSInput input) : SV_Target0
{
	return float4(g_Scene.Sample(g_PointClamp, input.UV).rgb, 1.0);
}