// Equirectangular HDRI to cubemap, docs/design/06-Renderer.md section 6.7.2.
// NOTE (M6): the conversion arrives with the IBL milestone; the entry point
// is fixed here.

cbuffer EquirectToCubeConstants : register(b0, space0)
{
	float4 EquirectToCubeParams;
};

RWStructuredBuffer<float> EquirectToCubeOutput : register(u0, space0);

[numthreads(8, 8, 1)]
void EquirectToCubeCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	EquirectToCubeOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = EquirectToCubeParams.x;
}