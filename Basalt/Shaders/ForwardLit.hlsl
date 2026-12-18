// Forward mesh pass, docs/design/06-Renderer.md sections 6.5, 6.6.5 and 6.6.7.
// Draws the Opaque and Mask batches (ALPHA_MODE 0 and 1, pass 5) and the Blend
// items (ALPHA_MODE 2, pass 7) into SceneColor with the depth/normal prepass
// results as the depth source. The two passes differ only in the permutation and
// the blend state; the surface evaluation is identical.
//
// Surface evaluation is 6.5.2, the BRDF is 6.5.3, direct light is 6.5.4 and the
// ambient term is 6.5.5.

#include "Common/Bindings.hlsli"
#include "Common/Brdf.hlsli"
#include "Common/Clusters.hlsli"
#include "Common/Math.hlsli"
#include "Common/Permutations.hlsli"
#include "Common/SH.hlsli"
#include "Common/ShadowLookup.hlsli"

// The vertex streams of 6.4.1. NVRHI numbers a location by the order of the
// input layout's attributes, so with the Full layout TEXCOORD0 is location 2 and
// TANGENT is location 3 (06 section 6.4.1).
struct ForwardVSInput
{
	float3 Position : POSITION;   // location 0
	float3 Normal : NORMAL;       // location 1
	float2 TexCoord : TEXCOORD0;  // location 2
	float4 Tangent : TANGENT;     // location 3, w = handedness
};

struct ForwardVSOutput
{
	float4 Position : SV_Position;
	float3 WorldPosition : TEXCOORD1;
	float3 Normal : NORMAL;
	float3 Tangent : TEXCOORD2;
	float TangentSign : TEXCOORD3;
	float2 UV : TEXCOORD0;
	// Section 6.5.4: the shadow term applies only to an instance that receives
	// shadows. The pixel stage cannot read the instance buffer's index, so the
	// vertex stage hands the one bit it needs over.
	float ReceiveShadows : TEXCOORD4;
};

// The output of section 6.5.5's last line. Opaque and Mask write alpha 1; a
// Blend material writes premultiplied colour together with its own alpha,
// because the blend state is (One, OneMinusSrcAlpha) for colour *and* alpha
// (section 6.5.1).
float4 FinishOutput(float3 color, float alpha)
{
#if ALPHA_MODE == ALPHA_MODE_BLEND
	return float4(color * alpha, alpha);
#else
	return float4(color, 1.0);
#endif
}

ForwardVSOutput ForwardVS(ForwardVSInput input, uint instanceId : SV_InstanceID)
{
	InstanceData instance = Instances[g_Draw.InstanceOffset + instanceId];

	ForwardVSOutput output;
	const float4 world = mul(float4(input.Position, 1.0), instance.World);
	output.WorldPosition = world.xyz;
	output.Position = mul(world, View.ViewProjection);

	// The instance carries the rows of the inverse transpose of the 3x3 world
	// matrix, so the normal transform needs no inverse here and a negative
	// determinant (a mirrored instance) still gives a normal that points out.
	output.Normal = float3(dot(instance.NormalRow0.xyz, input.Normal), dot(instance.NormalRow1.xyz, input.Normal),
		dot(instance.NormalRow2.xyz, input.Normal));
	output.Tangent = float3(dot(instance.NormalRow0.xyz, input.Tangent.xyz), dot(instance.NormalRow1.xyz, input.Tangent.xyz),
		dot(instance.NormalRow2.xyz, input.Tangent.xyz));
	output.TangentSign = input.Tangent.w;
	output.UV = input.TexCoord;
	output.ReceiveShadows = (instance.Flags & InstanceFlagReceiveShadows) != 0u ? 1.0 : 0.0;
	return output;
}

float4 ForwardPS(ForwardVSOutput input, bool isFrontFace : SV_IsFrontFace) : SV_Target0
{
	// Section 6.17's overdraw view. The pass is drawn with the depth test off and
	// additive blending while this view is on, so every fragment of every mesh adds
	// one tenth of a fragment to the frame, and the tonemap reads the count through
	// the ramp of that section. Nothing else in the surface evaluation matters.
	if (View.DebugView == DebugViewOverdraw)
	{
		return float4(0.1f, 0.1f, 0.1f, 1.0f);
	}

	// 6.5.2 step 1: the two UV transforms.
	const float2 uv = float2(dot(float3(input.UV, 1.0), Material.UVTransform0.xyz),
		dot(float3(input.UV, 1.0), Material.UVTransform1.xyz));

	// Step 2 and 3: the base colour, the mask cut for a Mask material, and the
	// alpha a Blend material carries into the blend state.
	const float4 baseColorSample = BaseColorMap.Sample(BaseColorSampler, uv);
	const float4 baseColor = baseColorSample * Material.BaseColorFactor;
	float alpha = 1.0;
#if ALPHA_MODE == ALPHA_MODE_MASK
	clip(baseColor.a - Material.AlphaCutoff);
#elif ALPHA_MODE == ALPHA_MODE_BLEND
	alpha = baseColor.a;
#endif

	// Step 4: metallic and roughness. The map's green is roughness and its blue
	// is metallic; both factors are multiplied in, and the perceptual roughness
	// is clamped away from 0 so alphaR stays positive.
	const float4 mr = MetallicRoughnessMap.Sample(MetallicRoughnessSampler, uv);
	const float metallic = Material.Metallic * mr.b;
	const float perceptualRoughness = clamp(Material.Roughness * mr.g, 0.045, 1.0);
	const float alphaR = perceptualRoughness * perceptualRoughness;

	// Step 5: the normal. The vertex normal is already flipped for a
	// double-sided material by the rasteriser's face, which is what SV_IsFrontFace
	// reports; the tangent and bitangent follow it so the normal map stays
	// consistent.
	float3 normal = normalize(input.Normal);
	float3 tangent = normalize(input.Tangent);
	const bool doubleSided = (g_Draw.DrawFlags & 1u) != 0u;
	const float facing = (isFrontFace || !doubleSided) ? 1.0 : -1.0;
	normal *= facing;
	tangent *= facing;
	const float3 bitangent = input.TangentSign * cross(normal, tangent);

	// The normal map always runs: the default FlatNormal texture is (0, 0, 1), so
	// a material without one takes the tangent-space identity.
	const float3 normalSample = NormalMap.Sample(NormalSampler, uv).xyz * 2.0f - 1.0f;
	const float3 tangentSpace = float3(normalSample.xy * Material.NormalScale, normalSample.z);
	normal = normalize(tangent * tangentSpace.x + bitangent * tangentSpace.y + normal * tangentSpace.z);

	// Section 6.17's two views that are not pictures of the lit scene at all. Both
	// leave here, before a single light is evaluated and before the unlit shortcut
	// below: what they show is the shading normal and the occlusion, and neither has
	// anything to do with the lighting.
	if (View.DebugView == DebugViewNormals)
	{
		return float4(normal * 0.5f + 0.5f, 1.0f);
	}

	const float3 view = normalize(View.CameraPosition - input.WorldPosition);

	// Step 6 and 7: occlusion and emissive.
	const float ao = lerp(1.0, OcclusionMap.Sample(OcclusionSampler, uv).r, Material.OcclusionStrength);
	const float3 emissive = Material.EmissiveFactor * Material.EmissiveStrength *
		EmissiveMap.Sample(EmissiveSampler, uv).rgb;

	if (View.DebugView == DebugViewAmbientOcclusion)
	{
		// The same visibility the ambient term below uses: the GTAO target's own
		// visibility raised to the scene's intensity, times the material's
		// occlusion. With the target absent it is the material's alone.
		float visibility = ao;
		if ((View.Flags & ViewFlagAO) != 0u)
		{
			const float4 aoTex = AmbientOcclusion.Load(int3(input.Position.xy, 0));
			visibility = pow(aoTex.a, View.AOIntensity) * ao;
		}
		return float4(visibility, visibility, visibility, 1.0f);
	}

#if UNLIT == UNLIT_ON
	// Step 9.
	return FinishOutput(baseColor.rgb + emissive, alpha);
#endif

	// Step 8.
	const float3 diffuseColor = baseColor.rgb * (1.0 - metallic);
	const float3 f0 = lerp(0.04, baseColor.rgb, metallic);

	// The BrdfLut is sampled once per pixel for every light: it depends only on
	// NoV and the roughness, and the substitute texture (6.3.6) is a constant, so
	// this costs one tap.
	const float NoV = max(dot(normal, view), 1e-4f);
	const float2 dfg = BrdfLut.Sample(LinearClamp, float2(NoV, perceptualRoughness)).rg;

	// 6.5.5 step 2. The screen-space visibility of pass 4 multiplies the
	// material's own occlusion, and the bent normal it carries bends the
	// hemisphere the ambient term is evaluated over. Without it -- AO off, or a
	// preset with no chain -- the material's occlusion is the only visibility
	// term and the SH lookup uses the shading normal, which is what both
	// branches below leave in place.
	float visibility = ao;
	float3 ambientNormal = normal;
	if ((View.Flags & ViewFlagAO) != 0u)
	{
		// The AO target is at the internal resolution, which is the resolution the
		// forward pass renders at, so this is a one-to-one read and needs neither a
		// sampler nor a screen UV.
		const float4 aoTex = AmbientOcclusion.Load(int3(input.Position.xy, 0));
		visibility = pow(aoTex.a, View.AOIntensity) * ao;

		// The bent normal arrives encoded as a view-space direction in [0, 1] and
		// has to come back into world space through the upper-left 3x3 of the
		// inverse view, which is the rotation the view matrix's own transpose is
		// the inverse of.
		const float3 bentView = aoTex.rgb * 2.0f - 1.0f;
		const float3 bentWorld = normalize(mul(float4(bentView, 0.0f), View.InverseView).xyz);
		// Section 6.9.5: a 50/50 blend, which keeps the ambient term's direction
		// close to the surface while still opening a crevice toward the sky.
		ambientNormal = normalize(lerp(normal, bentWorld, 0.5f));
	}

	// 6.5.5 steps 1 and 10, the ambient term. Step 11 adds the direct lights and
	// the emissive to it below.
	float3 color;
	if ((View.Flags & ViewFlagHasSky) != 0u)
	{
		// Step 1: every sky lookup goes through the rotation, so the irradiance and
		// the reflection agree on which way the sun is.
		const float3 rotatedNormal = RotateY(ambientNormal, View.SkyRotationCos, View.SkyRotationSin);

		// Step 3: the SH irradiance. The coefficients are already divided by pi, so
		// what comes out is irradiance and not radiance.
		const float3 irradiance = ShIrradiance(View.SkySH, rotatedNormal);

		// Step 4: the two halves of the split sum, with F0 folded into the scale.
		const float3 E = f0 * dfg.x + dfg.y;

		// Steps 5 and 6: the dominant reflection direction of Lagarde 2014, and the
		// prefiltered lobe at the roughness that direction belongs to.
		const float3 reflection = reflect(-view, normal);
		const float roughnessWeight = (1.0f - alphaR) * (sqrt(1.0f - alphaR) + alphaR);
		const float3 dominant = normalize(lerp(normal, reflection, roughnessWeight));
		const float3 prefiltered = SkyPrefiltered.SampleLevel(LinearClamp,
			RotateY(dominant, View.SkyRotationCos, View.SkyRotationSin), perceptualRoughness * View.PrefilteredMaxMip).rgb;

		// Step 8: the specular occlusion. It uses the same visibility the diffuse
		// lobe gets, which is what makes a crevice dark in the reflection too.
		const float specOcc = saturate(pow(NoV + visibility, exp2(-16.0f * alphaR - 1.0f)) - 1.0f + visibility);

		// Step 7: light that bounced off a surface before reaching this one, which
		// is what keeps an occluded crevice from going black.
		const float3 vMB = MultiBounce(visibility, diffuseColor);

		// Step 9, then the SkyIntensity of step 10.
		const float3 diffuseIBL = diffuseColor * irradiance * (1.0f - E) * vMB;
		const float3 specularIBL = prefiltered * E * EnergyCompensation(f0, dfg) * specOcc;
		color = (diffuseIBL + specularIBL) * View.SkyIntensity;
	}
	else
	{
		color = diffuseColor * View.AmbientColor * visibility;
	}

	// The directional lights live in the view constants (6.3.7); point and spot
	// lights come from the cluster lists (6.5.4).
	[unroll] for (uint k = 0u; k < View.DirectionalLightCount; ++k)
	{
		const DirectionalLightGpu light = View.DirectionalLights[k];
		const float3 lightDir = light.DirectionToLight;

		// Section 6.5.4: the shadow of 6.8, for the first shadow-casting light and
		// only on an instance that receives shadows. ShadowIndex is NoShadowIndex
		// for every other light, so this samples nothing when there is no sun.
		float shadow = 1.0;
		if (light.ShadowIndex == 0u && input.ReceiveShadows != 0.0 && (View.Flags & ViewFlagShadows) != 0u)
		{
			// The geometry normal, not the shaded one: 6.8.5's last bullet.
			shadow = DirectionalShadow(input.WorldPosition, normalize(input.Normal), input.Position.xy,
				light.TanHalfAngularDiameter, lightDir);
		}

		color += EvaluateDirect(normal, view, lightDir, f0, diffuseColor, perceptualRoughness, dfg) * light.Radiance * shadow;
	}

	// The cluster of this fragment. The binning depth is the view-space distance
	// from the eye, the same quantity ClusterBuild.hlsl built its slices from.
	const float viewDepth = abs(mul(float4(input.WorldPosition, 1.0), View.View).z);
	const uint cluster = ClusterIndexForPixel(input.Position.xy, viewDepth, View.ClusterTileSizeX, View.ClusterTileSizeY,
		(View.Flags & ViewFlagOrthographic) != 0u, View.ClusterSliceScale, View.ClusterSliceBias);

	const uint count = min(ClusterLightCounts[cluster], ClusterMaxLights);
	[loop] for (uint i = 0u; i < count; ++i)
	{
		const LightData light = Lights[ClusterLightIndices[cluster * ClusterMaxLights + i]];

		float3 lightVec = light.Position - input.WorldPosition;
		const float distanceSquared = max(dot(lightVec, lightVec), 1e-4f);
		lightVec = lightVec / sqrt(distanceSquared);

		// 6.5.4 steps 2 and 3: the Karis window, which reaches 0 at the range,
		// over the inverse-square falloff.
		const float rangeRatio = distanceSquared * light.InverseRangeSquared;
		const float windowTerm = saturate(1.0f - rangeRatio * rangeRatio);
		float attenuation = windowTerm * windowTerm / distanceSquared;

		// Step 4: the spot cone. A point light takes neither this branch nor the
		// cone factor, so it stays a plain inverse-square light with a window.
		float shadow = 1.0;
		if (light.Type == 0u)
		{
			// Section 6.8.7's lookup, for the points that got a cube of the array.
			// Every quantity it needs the light's own near, far and texel angle
			// included is in PointShadows, so the index is the whole argument.
			if (light.ShadowIndex != NoShadowIndex && input.ReceiveShadows != 0.0 && (View.Flags & ViewFlagShadows) != 0u)
			{
				shadow = PointShadow(input.WorldPosition, normalize(input.Normal), input.Position.xy, light.ShadowIndex);
			}
		}
		else if (light.Type == 1u)
		{
			const float coneCos = dot(light.Direction, -lightVec);
			const float cone = saturate((coneCos - light.CosOuterAngle) / max(light.CosInnerAngle - light.CosOuterAngle, 1e-4f));
			attenuation *= cone * cone;

			// Section 6.8.6's lookup, for the spots that got a tile of the atlas. The
			// cone factor above already takes a fragment outside the cone to zero, so
			// the shadow only ever multiplies light that is meant to be seen.
			if (light.ShadowIndex != NoShadowIndex && input.ReceiveShadows != 0.0 && (View.Flags & ViewFlagShadows) != 0u)
			{
				shadow = SpotShadow(input.WorldPosition, normalize(input.Normal), input.Position.xy, light.Position,
					normalize(light.Direction), light.ShadowIndex);
			}
		}

		const float3 radiance = light.Radiance * attenuation * shadow;

		if (light.SourceRadius <= 0.0f)
		{
			color += EvaluateDirect(normal, view, lightVec, f0, diffuseColor, perceptualRoughness, dfg) * radiance;
			continue;
		}

		// Steps 5 to 7, representative-point specular (Karis 2013). The diffuse
		// lobe keeps the centre direction; the specular lobe uses the closest
		// point of the light's sphere to the reflection ray, and D is scaled by
		// the ratio of the widened roughness to the surface's own.
		const float3 reflection = reflect(-view, normal);
		const float3 centreToRay = dot(lightVec, reflection) * reflection - lightVec;
		const float centreToRayLength = max(length(centreToRay), 1e-4f);
		const float3 closest = lightVec + centreToRay * saturate(light.SourceRadius / centreToRayLength);
		const float closestLength = max(length(closest), 1e-4f);
		const float3 specularDir = normalize(closest);

		const float alphaR = perceptualRoughness * perceptualRoughness;
		const float widened = saturate(alphaR + light.SourceRadius / (2.0f * closestLength));
		const float normalization = alphaR / max(widened * widened, 1e-4f);

		const float NoL = saturate(dot(normal, lightVec));
		color += (DiffuseLobe(diffuseColor) * NoL +
				  SpecularLobe(normal, view, specularDir, f0, perceptualRoughness, dfg, normalization) * NoL) *
				 radiance;
	}

	// 6.5.5 step 11: the ambient term, the direct lights and the emissive.
	color += emissive;

	// Section 6.17's ShadowCascades view: the lit frame, multiplied by the tint of
	// the cascade this pixel is in, so the boundaries of the splits are visible.
	// Beyond the shadow distance there is no cascade and no tint, exactly as there
	// is no shadow to sample.
	if (View.DebugView == DebugViewShadowCascades && (View.Flags & ViewFlagShadows) != 0u)
	{
		const float zLinear = -mul(float4(input.WorldPosition, 1.0), View.View).z;
		if (zLinear < Shadows.ShadowDistance && Shadows.CascadeCount != 0u)
		{
			color *= CascadeTint(CascadeIndexForDepth(zLinear));
		}
	}

	return FinishOutput(color, alpha);
}
