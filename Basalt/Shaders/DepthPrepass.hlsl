// Depth/normal prepass, docs/design/06-Renderer.md sections 6.6.3 and 6.4.1.
//
// Writes the reversed-Z depth into the D32_FLOAT attachment and the
// octahedral-encoded *view-space geometric normal* into the RG16_SNORM
// attachment. Normal maps are deliberately not applied here: this buffer is
// what GTAO samples (section 6.8.1), and screen-space occlusion wants the
// surface direction, not its shading detail.

#include "Common/Bindings.hlsli"
#include "Common/Permutations.hlsli"
#include "Common/Octahedral.hlsli"

struct MeshVSInput
{
	float3 Position : POSITION;
	float3 Normal : NORMAL;
	float2 TexCoord : TEXCOORD0;
};

struct MeshVSOutput
{
	float4 Position : SV_Position;
	// The world-space normal travels to the pixel stage and is rotated into
	// view space there: interpolating a unit vector then re-normalising is what
	// makes the prepass smooth-shade a low-poly mesh correctly.
	float3 Normal : NORMAL;
	float2 UV : TEXCOORD0;
};

MeshVSOutput DepthVS(MeshVSInput input, uint instanceId : SV_InstanceID)
{
	InstanceData instance = Instances[g_Draw.InstanceOffset + instanceId];
	float4 world = mul(float4(input.Position, 1.0), instance.World);

	// The object-space normal goes through the instance's inverse-transpose,
	// which is what keeps a non-uniformly scaled mesh's normals perpendicular
	// to its surface (section 6.3.7, InstanceData).
	float3 normal = float3(
		dot(instance.NormalRow0.xyz, input.Normal),
		dot(instance.NormalRow1.xyz, input.Normal),
		dot(instance.NormalRow2.xyz, input.Normal));

	MeshVSOutput output;
	output.Position = mul(world, View.ViewProjection);
	output.Normal = normal;
	output.UV = input.TexCoord;
	return output;
}

struct DepthPSOutput
{
	// The depth attachment carries the depth; the only colour target is the
	// normal buffer.
	float2 Normal : SV_Target0;
};

DepthPSOutput DepthPS(MeshVSOutput input, bool isFrontFace : SV_IsFrontFace)
{
#if ALPHA_MODE == ALPHA_MODE_MASK
	float2 uv = float2(dot(float3(input.UV, 1.0), Material.UVTransform0.xyz),
		dot(float3(input.UV, 1.0), Material.UVTransform1.xyz));
	float4 baseColor = BaseColorMap.Sample(BaseColorSampler, uv) * Material.BaseColorFactor;
	clip(baseColor.a - Material.AlphaCutoff);
#endif

	// A back face's geometric normal points away from the eye. With back-face
	// culling on there are none, so this fires for a double-sided material
	// (section 6.6.3) and for a mirrored transform, whose winding is inverted
	// along with its handedness (section 6.4.3).
	float3 worldNormal = input.Normal;
	if (!isFrontFace)
	{
		worldNormal = -worldNormal;
	}
	float3 viewNormal = normalize(mul(float4(worldNormal, 0.0), View.View).xyz);

	DepthPSOutput output;
	output.Normal = OctEncode(viewNormal);
	return output;
}
