// Depth prepass, docs/design/06-Renderer.md sections 6.4.2 and 6.5.1.
// NOTE (M5): the full depth body (double-sided handling, mask dithering)
// arrives with the forward+ pass; this is the entry-point and binding shape.

#include "Common/Bindings.hlsli"
#include "Common/Permutations.hlsli"

struct MeshVSInput
{
	float3 Position : POSITION;
	float3 Normal : NORMAL;
	float2 TexCoord : TEXCOORD0;
};

struct MeshVSOutput
{
	float4 Position : SV_Position;
	float3 WorldPosition : TEXCOORD1;
	float3 Normal : NORMAL;
	float2 UV : TEXCOORD0;
};

MeshVSOutput TransformMeshVertex(MeshVSInput input, uint instanceId : SV_InstanceID)
{
	InstanceData instance = Instances[g_Draw.InstanceOffset + instanceId];

	MeshVSOutput output;
	float4 world = mul(float4(input.Position, 1.0), instance.World);
	output.WorldPosition = world.xyz;
	output.Position = mul(world, View.ViewProjection);
	output.Normal = normalize(float3(
		dot(instance.NormalRow0.xyz, input.Normal),
		dot(instance.NormalRow1.xyz, input.Normal),
		dot(instance.NormalRow2.xyz, input.Normal)));
	output.UV = input.TexCoord;
	return output;
}

MeshVSOutput DepthVS(MeshVSInput input, uint instanceId : SV_InstanceID)
{
	return TransformMeshVertex(input, instanceId);
}

float4 DepthPS(MeshVSOutput input) : SV_Target0
{
#if ALPHA_MODE == ALPHA_MODE_MASK
	float4 baseColor = BaseColorMap.Sample(BaseColorSampler, input.UV) * Material.BaseColorFactor;
	clip(baseColor.a - Material.AlphaCutoff);
#endif
	// The depth PSO has no colour attachment; the return value is unused.
	return float4(0.0, 0.0, 0.0, 1.0);
}