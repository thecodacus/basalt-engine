// Spherical-harmonic projection of the radiance cubemap,
// docs/design/06-Renderer.md section 6.7.4.
// NOTE (M6): the SH projection and reduction arrive with the IBL milestone.

cbuffer ShProjectConstants : register(b0, space0)
{
	float4 ShProjectParams;
};

RWStructuredBuffer<float> ShProjectOutput : register(u0, space0);

[numthreads(8, 8, 1)]
void ShProjectCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	ShProjectOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = ShProjectParams.x;
}

[numthreads(8, 8, 1)]
void ShReduceCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	ShProjectOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = ShProjectParams.y;
}