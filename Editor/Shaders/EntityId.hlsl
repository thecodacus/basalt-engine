// Entity ID pass for picking, docs/design/06-Renderer.md section 6.12.
// NOTE (M9): the ID encoding arrives with the editor; the entry points and
// the ALPHA_MODE permutation are fixed here. Editor shaders may include the
// engine's Common/ headers (02-RepoAndBuild.md section 2.2.7).

#include "Common/Bindings.hlsli"
#include "Common/Permutations.hlsli"

struct EntityIdVSInput
{
	float3 Position : POSITION;
	float3 Normal : NORMAL;
	float2 TexCoord : TEXCOORD0;
};

struct EntityIdVSOutput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
};

EntityIdVSOutput EntityIdVS(EntityIdVSInput input, uint instanceId : SV_InstanceID)
{
	InstanceData instance = Instances[g_Draw.InstanceOffset + instanceId];

	EntityIdVSOutput output;
	output.Position = mul(View.ViewProjection, mul(instance.World, float4(input.Position, 1.0)));
	output.UV = input.TexCoord;
	return output;
}

float4 EntityIdPS(EntityIdVSOutput input) : SV_Target0
{
	// NOTE (M9): PickId from the instance buffer becomes the RGB encoding.
#if ALPHA_MODE == ALPHA_MODE_MASK
	float4 baseColor = BaseColorMap.Sample(BaseColorSampler, input.UV) * Material.BaseColorFactor;
	clip(baseColor.a - Material.AlphaCutoff);
#endif
	return float4(1.0, 0.5, 0.0, 1.0);
}