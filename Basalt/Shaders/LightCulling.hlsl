// Light culling into clusters, docs/design/06-Renderer.md section 6.6.
// NOTE (M5): the cull itself arrives with the forward+ pass.

cbuffer LightCullingConstants : register(b0, space0)
{
	float4 LightCullingParams;
};

RWStructuredBuffer<float> LightCullingOutput : register(u0, space0);

[numthreads(8, 8, 1)]
void LightCullingCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	LightCullingOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = LightCullingParams.x;
}