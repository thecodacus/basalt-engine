// Bloom downsample and upsample, docs/design/06-Renderer.md section 6.10.7.
// NOTE (M8): the dual-filter chain and the Karis average arrive with
// post-processing; the entry points and the KARIS permutation are fixed.

cbuffer BloomConstants : register(b0, space0)
{
	float4 BloomParams;
};

RWStructuredBuffer<float> BloomOutput : register(u0, space0);

[numthreads(8, 8, 1)]
void BloomDownsampleCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	BloomOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = BloomParams.x;
}

[numthreads(8, 8, 1)]
void BloomUpsampleCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	BloomOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = BloomParams.y;
}