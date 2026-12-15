// Forward-lit mesh pass, docs/design/06-Renderer.md section 6.5.
// NOTE (M5): direct lighting, cluster light loops and IBL arrive with the
// forward+ pass; this fixes the entry points and the permutation handling.

#include "Common/Bindings.hlsli"
#include "Common/Permutations.hlsli"

struct ForwardVSInput
{
	float3 Position : POSITION;
	float3 Normal : NORMAL;
	float2 TexCoord : TEXCOORD0;
};

struct ForwardVSOutput
{
	float4 Position : SV_Position;
	float3 WorldPosition : TEXCOORD1;
	float3 Normal : NORMAL;
	float2 UV : TEXCOORD0;
};

ForwardVSOutput ForwardVS(ForwardVSInput input, uint instanceId : SV_InstanceID)
{
	InstanceData instance = Instances[g_Draw.InstanceOffset + instanceId];

	ForwardVSOutput output;
	float4 world = mul(float4(input.Position, 1.0), instance.World);
	output.WorldPosition = world.xyz;
	output.Position = mul(world, View.ViewProjection);
	float3 normal = float3(
		dot(instance.NormalRow0.xyz, input.Normal),
		dot(instance.NormalRow1.xyz, input.Normal),
		dot(instance.NormalRow2.xyz, input.Normal));
	bool doubleSided = (g_Draw.DrawFlags & 1u) != 0u;
	bool backFace = false; // NOTE (M5): SV_IsFrontFace decides once winding lands (M2.5).
	output.Normal = normalize(normal) * (doubleSided && backFace ? -1.0 : 1.0);
	output.UV = input.TexCoord;
	return output;
}

float4 ForwardPS(ForwardVSOutput input) : SV_Target0
{
	float2 uv = float2(
		dot(float3(input.UV, 1.0), Material.UVTransform0.xyz),
		dot(float3(input.UV, 1.0), Material.UVTransform1.xyz));

	float4 baseColor = BaseColorMap.Sample(BaseColorSampler, uv) * Material.BaseColorFactor;

#if ALPHA_MODE == ALPHA_MODE_MASK
	clip(baseColor.a - Material.AlphaCutoff);
#endif

#if UNLIT == UNLIT_ON
	float3 emissive = EmissiveMap.Sample(EmissiveSampler, uv).rgb * Material.EmissiveFactor * Material.EmissiveStrength;
	return float4(baseColor.rgb + emissive, 1.0);
#else
	// NOTE (M5): BRDF, direct lights and IBL arrive with the forward pass.
	float3 emissive = Material.EmissiveFactor * Material.EmissiveStrength;
	return float4(baseColor.rgb + emissive, 1.0);
#endif
}