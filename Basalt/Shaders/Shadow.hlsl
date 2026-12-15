// Shadow map render, docs/design/06-Renderer.md sections 6.8 and 6.10.
// NOTE (M7): light-space transforms and the mask write arrive with the
// shadow milestone; this fixes the entry points and the alpha clip.

#include "Common/Bindings.hlsli"
#include "Common/Permutations.hlsli"

struct ShadowVSInput
{
	float3 Position : POSITION;
	float3 Normal : NORMAL;
	float2 TexCoord : TEXCOORD0;
};

struct ShadowVSOutput
{
	float4 Position : SV_Position;
	float3 WorldPosition : TEXCOORD1;
	float2 UV : TEXCOORD0;
};

ShadowVSOutput ShadowVS(ShadowVSInput input, uint instanceId : SV_InstanceID)
{
	InstanceData instance = Instances[g_Draw.InstanceOffset + instanceId];

	ShadowVSOutput output;
	float4 world = mul(instance.World, float4(input.Position, 1.0));
	output.WorldPosition = world.xyz;
	// NOTE (M7): the cascade view-projection comes from ShadowConstants
	// (b1) per directional light, not from the view.
	output.Position = mul(View.ViewProjection, world);
	output.UV = input.TexCoord;
	return output;
}

float4 ShadowMaskPS(ShadowVSOutput input) : SV_Target0
{
#if ALPHA_MODE == ALPHA_MODE_MASK
	float4 baseColor = BaseColorMap.Sample(BaseColorSampler, input.UV) * Material.BaseColorFactor;
	clip(baseColor.a - Material.AlphaCutoff);
#endif
	return float4(1.0, 1.0, 1.0, 1.0);
}