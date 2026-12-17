// Shadow map render, docs/design/06-Renderer.md sections 6.8 and 6.10.
//
// Both entry points are shared by every shadow view -- each cascade, each spot
// atlas tile, each point cube face -- because the only thing that differs
// between them is the transform, which arrives in ShadowViewConstants (b3)
// rather than in a permutation. One compile, 44 uses per frame.
//
// Neither entry point writes a colour target. A shadow view is a depth-only
// render pass (section 6.6.1 pass 1), so ShadowMaskPS discards below the
// material's cutoff and returns nothing: a fragment output here would have to
// match a render target that does not exist.

#include "Common/Bindings.hlsli"
#include "Common/Permutations.hlsli"

#if ALPHA_MODE == ALPHA_MODE_MASK
// Section 6.8.2's Mask row runs the alpha test in the pixel stage, which needs
// the UV and so the full attribute layout.
struct ShadowVSInput
{
	float3 Position : POSITION;
	float3 Normal : NORMAL;
	float2 TexCoord : TEXCOORD0;
};

struct ShadowVSOutput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
};
#else
// Section 6.8.2's Opaque row is position-only: no pixel shader reads anything
// else, and fetching three attributes per vertex to throw two away is a real
// cost on a pass that draws every caster once per cascade.
struct ShadowVSInput
{
	float3 Position : POSITION;
};

struct ShadowVSOutput
{
	float4 Position : SV_Position;
};
#endif

ShadowVSOutput ShadowVS(ShadowVSInput input, uint instanceId : SV_InstanceID)
{
	InstanceData instance = Instances[g_Draw.InstanceOffset + instanceId];

	ShadowVSOutput output;
	float4 world = mul(float4(input.Position, 1.0), instance.World);
	// ShadowViewConstants rather than ViewConstants: this is the light's eye, not
	// the camera's, and section 6.8.3 fitted it to one cascade's bounding sphere.
	output.Position = mul(world, ShadowView.ViewProjection);
#if ALPHA_MODE == ALPHA_MODE_MASK
	output.UV = input.TexCoord;
#endif
	return output;
}

void ShadowMaskPS(ShadowVSOutput input)
{
#if ALPHA_MODE == ALPHA_MODE_MASK
	float4 baseColor = BaseColorMap.Sample(BaseColorSampler, input.UV) * Material.BaseColorFactor;
	clip(baseColor.a - Material.AlphaCutoff);
#endif
}
