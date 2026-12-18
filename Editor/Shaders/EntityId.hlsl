// Entity ID pass for picking, docs/design/06-Renderer.md section 6.12.
// The renderer draws the main view's opaque and mask batches through this
// pipeline into an R32_UINT target and reads one texel back to find what is
// under the cursor. The value written is the instance's PickId, which the
// frame's PickIdToEntity table maps back to an entity.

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
	// The instance the fragment came from, so the pixel shader can read its
	// PickId. Pixel shaders get no SV_InstanceID, and the value is one per
	// instance, so it does not interpolate.
	nointerpolation uint PickId : TEXCOORD1;
};

EntityIdVSOutput EntityIdVS(EntityIdVSInput input, uint instanceId : SV_InstanceID)
{
	InstanceData instance = Instances[g_Draw.InstanceOffset + instanceId];

	EntityIdVSOutput output;
	output.Position = mul(mul(float4(input.Position, 1.0), instance.World), View.ViewProjection);
	output.UV = input.TexCoord;
	output.PickId = instance.PickId;
	return output;
}

uint EntityIdPS(EntityIdVSOutput input) : SV_Target0
{
#if ALPHA_MODE == ALPHA_MODE_MASK
	// Section 6.12.1: a mask item is pickable only where it is drawn, so the
	// same alpha test the forward pass runs decides it here too.
	float4 baseColor = BaseColorMap.Sample(BaseColorSampler, input.UV) * Material.BaseColorFactor;
	clip(baseColor.a - Material.AlphaCutoff);
#endif
	// Section 6.12.1: the target is R32_UINT and the value written is the
	// instance's PickId, 0 meaning "not pickable".
	return input.PickId;
}
