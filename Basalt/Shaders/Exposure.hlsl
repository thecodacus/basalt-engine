// Exposure histogram and adaptation, docs/design/06-Renderer.md section
// 6.10.3. NOTE (M8): the histogram and the temporal adaptation arrive with
// post-processing; the entry points are fixed here.

cbuffer ExposureConstants : register(b0, space0)
{
	float4 ExposureParams;
};

RWStructuredBuffer<float> ExposureOutput : register(u0, space0);

[numthreads(8, 8, 1)]
void HistogramCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	ExposureOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = ExposureParams.x;
}

[numthreads(8, 8, 1)]
void ExposureAdaptCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	ExposureOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = ExposureParams.y;
}