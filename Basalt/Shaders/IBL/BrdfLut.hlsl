// BRDF integration lookup table, docs/design/06-Renderer.md section 6.7.3.
// NOTE (M6): the 256x256 LUT arrives with the IBL milestone.

cbuffer BrdfLutConstants : register(b0, space0)
{
	float4 BrdfLutParams;
};

RWStructuredBuffer<float> BrdfLutOutput : register(u0, space0);

[numthreads(8, 8, 1)]
void BrdfLutCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	BrdfLutOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = BrdfLutParams.x;
}