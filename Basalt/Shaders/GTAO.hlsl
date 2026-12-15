// GTAO, docs/design/06-Renderer.md section 6.9.
// NOTE (M8): horizon search, prefilter and denoise arrive with
// post-processing; the four entry points and the MIP0 permutation are
// fixed here.

cbuffer GTAOConstants : register(b0, space0)
{
	float4 GTaoParams;
};

RWStructuredBuffer<float> GTAOOutput : register(u0, space0);

[numthreads(8, 8, 1)]
void PrefilterDepthCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	GTAOOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = GTaoParams.x;
}

[numthreads(8, 8, 1)]
void GTAOMainCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	GTAOOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = GTaoParams.x;
}

[numthreads(8, 8, 1)]
void GTAODenoiseCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	GTAOOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = GTaoParams.x;
}

[numthreads(8, 8, 1)]
void GTAOUpsampleCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	GTAOOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = GTaoParams.x;
}