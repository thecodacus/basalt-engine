// Cluster light build, docs/design/06-Renderer.md sections 6.6 and 6.5.3.
// NOTE (M5): the hierarchical Z build and light binning arrive with the
// forward+ pass; the entry point and pass-local binding shape are fixed.

cbuffer ClusterBuildConstants : register(b0, space0)
{
	float4 ClusterBuildParams;
};

RWStructuredBuffer<float> ClusterBuildOutput : register(u0, space0);

[numthreads(8, 8, 1)]
void ClusterBuildCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	ClusterBuildOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = ClusterBuildParams.x;
}