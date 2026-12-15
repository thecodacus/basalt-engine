// Prefiltered specular environment map,
// docs/design/06-Renderer.md section 6.7.3.
// NOTE (M6): the split-sum prefilter arrives with the IBL milestone.

cbuffer PrefilterSpecularConstants : register(b0, space0)
{
	float4 PrefilterSpecularParams;
};

RWStructuredBuffer<float> PrefilterSpecularOutput : register(u0, space0);

[numthreads(8, 8, 1)]
void PrefilterSpecularCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	PrefilterSpecularOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = PrefilterSpecularParams.x;
}