// Radiance cubemap downsample, docs/design/06-Renderer.md section 6.7.3.
// NOTE (M6): the mip chain arrives with the IBL milestone.

cbuffer CubeDownsampleConstants : register(b0, space0)
{
	float4 CubeDownsampleParams;
};

RWStructuredBuffer<float> CubeDownsampleOutput : register(u0, space0);

[numthreads(8, 8, 1)]
void CubeDownsampleCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	CubeDownsampleOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = CubeDownsampleParams.x;
}