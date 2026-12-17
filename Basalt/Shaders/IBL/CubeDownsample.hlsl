// Radiance cubemap downsample, docs/design/06-Renderer.md section 6.7.2 step 3.
// NOTE (M6.2): the mip chain arrives here, and with the same question as
// EquirectToCube.hlsl: a box filter over the four children of a cube face needs
// either a `RWTexture2DArray` in between or a radiance cube that is one.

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
