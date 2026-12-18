// Shadow lookups, docs/design/06-Renderer.md section 6.8.5, on the sampling
// patterns of 6.8.4. The directional path is what exists today; the spot atlas
// (6.8.6) and the point cubes (6.8.7) join this file with M7.4 and M7.5.
//
// Like every other file in Common this one declares globals-free functions only
// and includes nothing: the shader that uses it includes Common/Bindings.hlsli,
// Common/Math.hlsli and Common/Permutations.hlsli first, because none of them
// carries an include guard and a second inclusion is a redefinition.

// The smallest cosine of incidence the normal offset of 6.8.5 step 4 divides by.
static const float MinNormalBiasIncidence = 0.1;

// Section 6.3.6: NVRHI's Vulkan backend fixes the comparison operator to LESS,
// so SampleCmpLevelZero returns 1 when reference < stored, which with reversed-Z
// means the receiver is farther from the light than the stored depth: shadowed.
// Inverting it is what makes every caller below read "lit".
float ShadowTap(Texture2DArray<float> map, float3 uvw, float reference)
{
	return 1.0 - map.SampleCmpLevelZero(ShadowCompare, uvw, reference);
}

// The same tap for section 6.8.7's cube array, where the coordinate is a direction
// and a cube index rather than a UV and a layer.
float ShadowTapCube(TextureCubeArray<float> map, float4 uvw, float reference)
{
	return 1.0 - map.SampleCmpLevelZero(ShadowCompare, uvw, reference);
}

// Section 6.8.5, the directional lookup. `worldPosition` is the shaded point,
// The tint section 6.17's ShadowCascades view multiplies the frame by, per cascade.
// A cascade beyond the three named ones takes the last of them.
float3 CascadeTint(uint cascade)
{
	const float3 tints[4] = {
		float3(1.00, 0.25, 0.25),
		float3(0.25, 1.00, 0.25),
		float3(0.25, 0.25, 1.00),
		float3(1.00, 1.00, 0.25)
	};
	return tints[min(cascade, 3u)];
}

// The cascade a linear view-space depth falls in: 6.8.4 step 2's search on its own.
// Entries of CascadeSplits beyond CascadeCount hold the shadow distance itself
// (6.8.3 step 1), so the search stops at the last cascade that was rendered rather
// than reading one that does not exist. Section 6.17's ShadowCascades view tints the
// frame by the same index, so the two cannot disagree about which cascade a pixel is
// in. A caller that has not already excluded the depths with no cascade at all
// (beyond the shadow distance, or CascadeCount == 0) has to do so itself.
uint CascadeIndexForDepth(float zLinear)
{
	uint cascade = Shadows.CascadeCount - 1u;
	[unroll] for (uint index = 0u; index < Shadows.CascadeCount; ++index)
	{
		if (zLinear < Shadows.CascadeSplits[index])
		{
			cascade = index;
			break;
		}
	}
	return cascade;
}

// `normalGeometry` the interpolated vertex normal before normal mapping, and
// `pixel` the fragment coordinate in framebuffer pixels -- the noise of 6.8.4's
// per-pixel rotation is a function of it and of nothing else.
//
// The light's ShadowIndex is the caller's decision (6.5.4): this function does
// not know which light it is shadowing, it shadows the first one. `directionToLight`
// is the unit vector from the surface towards the sun, which step 4 needs to weigh
// the normal offset by the incidence angle.
float DirectionalShadow(float3 worldPosition, float3 normalGeometry, float2 pixel, float tanHalfAngularDiameter,
	float3 directionToLight)
{
	// Step 1. Beyond the shadow distance there is nothing to sample and the surface
	// is lit; the cascade maps do not cover it.
	const float3 viewPosition = mul(float4(worldPosition, 1.0), View.View).xyz;
	const float zLinear = -viewPosition.z;
	if (zLinear >= Shadows.ShadowDistance || Shadows.CascadeCount == 0u)
	{
		return 1.0;
	}

	// Step 2. Step 3 may move the receiver into the next cascade, so the index is
	// not final here.
	uint cascade = CascadeIndexForDepth(zLinear);

	// Step 3. The last tenth of a cascade dithers into the next one. The two maps
	// have a different texel world size, so a hard switch is a seam in the detail
	// of the shadow; a per-pixel choice between them, weighted by how far into the
	// band the receiver is, turns that seam into noise, and InterleavedGradientNoise
	// is stable in screen space so the noise does not shimmer between frames.
	// Cascade 0 measures its band from the camera's near plane, which is the near
	// bound the fit distributed the splits from (6.8.3).
	if (cascade + 1u < Shadows.CascadeCount)
	{
		const float previousSplit = cascade == 0u ? View.NearClip : Shadows.CascadeSplits[cascade - 1u];
		const float split = Shadows.CascadeSplits[cascade];
		const float bandStart = split - 0.1 * (split - previousSplit);
		const float bandFraction = (zLinear - bandStart) / (split - bandStart);
		if (zLinear > bandStart && InterleavedGradientNoise(pixel) < bandFraction)
		{
			cascade += 1u;
		}
	}

	// Step 4. The normal offset moves the receiver off a surface that is about to
	// shadow itself, in units of this cascade's texels.
	//
	// The offset only relieves self-shadowing by how far it moves the receiver along
	// the light, which is its length times the cosine of the incidence. A texel of the
	// cascade map spans half a texel of depth, so a half-texel offset is exactly
	// enough on a surface facing the sun and ten times too little on one the sun
	// grazes at 84 degrees, where it buys a twentieth. Dividing by the cosine makes
	// the relief constant in depth instead of constant in texels, which is what a
	// depth comparison measures.
	// The floor bounds the push at ten times the component's NormalBias; below it the
	// surface receives no direct light anyway (6.5.3 clamps N.L to zero).
	const float texelWorld = Shadows.CascadeTexelWorldSize[cascade];
	const float incidence = max(dot(normalGeometry, directionToLight), MinNormalBiasIncidence);
	const float3 offsetWorld = normalGeometry * (Shadows.DirectionalNormalBias * texelWorld / incidence);
	const float4 projected = mul(float4(worldPosition + offsetWorld, 1.0), Shadows.CascadeViewProjection[cascade]);
	// Section 6.1.1's NDC-to-UV conversion, which flips Y: NVRHI renders into a
	// top-left-origin texture, so the map's v grows downwards while NDC y grows
	// upwards. Skipping the flip samples the mirror image of the cascade.
	const float2 uv = float2(projected.x * 0.5 + 0.5, 0.5 - projected.y * 0.5);
	// Toward the light is a larger reversed-Z depth, so adding the bias makes the
	// receiver claim to be nearer the light than it is and sheds self-shadowing.
	const float receiverDepth = projected.z + Shadows.DirectionalConstantBias;

	float shadow;
#if SHADOW_QUALITY == SHADOW_QUALITY_HIGH
	// Step 6.1: the blocker search. Point samples on a Vogel disk of the largest
	// penumbra the preset allows, because what is being measured here is how far
	// away the occluders are, not how bright the surface is.
	const float searchUv = Shadows.MaxPenumbraTexels / Shadows.CascadeResolution;
	const float phi = 6.28318530718 * InterleavedGradientNoise(pixel);
	float blockerSum = 0.0;
	uint blockerCount = 0u;
	[loop] for (uint sampleIndex = 0u; sampleIndex < Shadows.BlockerSampleCount; ++sampleIndex)
	{
		const float2 offset = VogelDiskSample(sampleIndex, Shadows.BlockerSampleCount, phi);
		const float stored = CascadeShadowMap.SampleLevel(PointClamp, float3(uv + offset * searchUv, float(cascade)), 0.0).r;
		// A blocker is a stored depth greater than the receiver's: closer to the
		// light under reversed-Z.
		if (stored > receiverDepth)
		{
			blockerSum += stored;
			++blockerCount;
		}
	}

	if (blockerCount == 0u)
	{
		// Step 6.2: nothing between the receiver and the light.
		shadow = 1.0;
	}
	else
	{
		// Step 6.3. The stored depths are reversed-Z fractions of the cascade's own
		// range, so the difference converts to metres with CascadeDepthRange.
		const float deltaWorld = (blockerSum / float(blockerCount) - receiverDepth) * Shadows.CascadeDepthRange[cascade];
		const float widthTexels = deltaWorld * 2.0 * tanHalfAngularDiameter / texelWorld;
		const float radiusUv = clamp(0.5 * widthTexels, 1.0, Shadows.MaxPenumbraTexels) / Shadows.CascadeResolution;
		float sum = 0.0;
		[loop] for (uint sampleIndex = 0u; sampleIndex < Shadows.FilterSampleCount; ++sampleIndex)
		{
			const float2 offset = VogelDiskSample(sampleIndex, Shadows.FilterSampleCount, phi);
			sum += ShadowTap(CascadeShadowMap, float3(uv + offset * radiusUv, float(cascade)), receiverDepth);
		}
		shadow = sum / float(Shadows.FilterSampleCount);
	}
#else
	// Step 5, the low path: a 3x3 grid at integer texel offsets, equally weighted.
	// No penumbra estimate, so the width never grows with the occluder distance.
	float sum = 0.0;
	[unroll] for (int offsetY = -1; offsetY <= 1; ++offsetY)
	{
		[unroll] for (int offsetX = -1; offsetX <= 1; ++offsetX)
		{
			const float2 offset = float2(float(offsetX), float(offsetY)) / Shadows.CascadeResolution;
			sum += ShadowTap(CascadeShadowMap, float3(uv + offset, float(cascade)), receiverDepth);
		}
	}
	shadow = sum / 9.0;
#endif

	// Step 7: the fade over the last tenth of the shadow distance, so a caster
	// leaving the fitted region does not leave a visible edge behind it.
	const float fade = saturate((zLinear - Shadows.ShadowFadeStart) / max(Shadows.ShadowDistance - Shadows.ShadowFadeStart, 1e-4));
	return lerp(shadow, 1.0, fade);
}

// Section 6.8.6 step 4: a tile's UV into the atlas's, clamped half a texel in from
// the tile's edge so a tap at the border cannot read the neighbour's tile.
float2 ToAtlasUv(float2 tileUv, float tileResolution, float4 atlasScaleOffset)
{
	const float halfTexel = 0.5 / tileResolution;
	return clamp(tileUv, halfTexel, 1.0 - halfTexel) * atlasScaleOffset.xy + atlasScaleOffset.zw;
}

// Section 6.8.6, the spot lookup. `worldPosition`, `normalGeometry` and `pixel`
// mean what they do in DirectionalShadow; `lightPosition` and `lightDirection`
// are the spot's own eye and axis, which step 2's normal offset needs to turn a
// texel count into a world distance; `shadowIndex` is the tile the CPU gave this
// light, or 0xFFFFFFFF when it cast none.
//
// The atlas is one texture shared by every shadow-casting spot (6.8.1), so every
// step works in the tile's own [0, 1) UV space and step 4 maps it into the atlas.
float SpotShadow(float3 worldPosition, float3 normalGeometry, float2 pixel, float3 lightPosition, float3 lightDirection,
	uint shadowIndex)
{
	// Section 6.5.4: no index, no shadow.
	if (shadowIndex >= Shadows.SpotShadowCount || Shadows.SpotShadowCount == 0u)
	{
		return 1.0;
	}
	const SpotShadowGpu spot = Shadows.SpotShadows[shadowIndex];

	// Step 1. The tile's resolution in texels, from the scale the CPU wrote: the tile
	// is a fraction of the atlas and the atlas has a known edge.
	const float tileResolution = spot.AtlasScaleOffset.x * Shadows.SpotAtlasResolution;

	// Step 2. The normal offset. A tile texel covers 2 * zLin * TanHalfFov / tileRes
	// metres at the receiver's distance along the spot axis, so 1.5 of them scale
	// with depth exactly as a screen-space texel does.
	const float zLin = max(dot(worldPosition - lightPosition, lightDirection), 1e-4);
	const float3 offsetWorld = normalGeometry * (1.5 * (2.0 * zLin * spot.TanHalfFov / tileResolution));
	const float4 projected = mul(float4(worldPosition + offsetWorld, 1.0), spot.ViewProjection);
	// Step 3. NDC to the tile's UV space, with 6.1.1's Y flip.
	const float3 ndc = projected.xyz / projected.w;
	const float2 tileUv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
	const float receiverDepth = ndc.z;
	const float receiverDistance = LinearizeDepthPerspective(receiverDepth, spot.NearClip, spot.FarClip);

	// Step 4's mapping, declared outside the function because HLSL has no lambdas.

	float shadow;
#if SHADOW_QUALITY == SHADOW_QUALITY_HIGH
	// Step 5. The blocker search, on a Vogel disk of the light's own angular size
	// scaled to how much of it is between the receiver and the light.
	const float searchUv = spot.LightSizeUV * (receiverDistance - spot.NearClip) / max(receiverDistance, 1e-4);
	const float phi = 6.28318530718 * InterleavedGradientNoise(pixel);
	float blockerSum = 0.0;
	uint blockerCount = 0u;
	[loop] for (uint sampleIndex = 0u; sampleIndex < Shadows.BlockerSampleCount; ++sampleIndex)
	{
		const float2 offset = VogelDiskSample(sampleIndex, Shadows.BlockerSampleCount, phi);
		const float stored = SpotShadowAtlas.SampleLevel(PointClamp, ToAtlasUv(tileUv + offset * searchUv, tileResolution, spot.AtlasScaleOffset), 0.0).r;
		// Reversed-Z: a stored depth greater than the receiver's is nearer the light.
		if (stored > receiverDepth)
		{
			blockerSum += stored;
			++blockerCount;
		}
	}

	if (blockerCount == 0u)
	{
		shadow = 1.0;
	}
	else
	{
		// Step 6. The penumbra width, from how far the blockers sit behind the
		// receiver, in tile UVs and clamped to what the filter can resolve.
		const float blockerDistance = LinearizeDepthPerspective(blockerSum / float(blockerCount), spot.NearClip, spot.FarClip);
		const float radiusTexels =
			clamp((receiverDistance - blockerDistance) / max(blockerDistance, 1e-4) * spot.LightSizeUV * spot.NearClip
					/ max(receiverDistance, 1e-4),
				1.0, Shadows.MaxPenumbraTexels);
		const float radiusUv = radiusTexels / tileResolution;
		// Step 7.
		float sum = 0.0;
		[loop] for (uint sampleIndex = 0u; sampleIndex < Shadows.FilterSampleCount; ++sampleIndex)
		{
			const float2 offset = VogelDiskSample(sampleIndex, Shadows.FilterSampleCount, phi);
			sum += 1.0 - SpotShadowAtlas.SampleCmpLevelZero(ShadowCompare, ToAtlasUv(tileUv + offset * radiusUv, tileResolution, spot.AtlasScaleOffset), receiverDepth);
		}
		shadow = sum / float(Shadows.FilterSampleCount);
	}
#else
	// The low path: a 3x3 PCF in the tile, the same grid 6.8.5 step 5 uses.
	float sum = 0.0;
	[unroll] for (int offsetY = -1; offsetY <= 1; ++offsetY)
	{
		[unroll] for (int offsetX = -1; offsetX <= 1; ++offsetX)
		{
			const float2 offset = float2(float(offsetX), float(offsetY)) / tileResolution;
			sum += 1.0 - SpotShadowAtlas.SampleCmpLevelZero(ShadowCompare, ToAtlasUv(tileUv + offset, tileResolution, spot.AtlasScaleOffset), receiverDepth);
		}
	}
	shadow = sum / 9.0;
#endif
	return shadow;
}

// Section 6.8.7, the point lookup. `worldPosition` and `normalGeometry` mean what
// they do in DirectionalShadow, and `shadowIndex` is the light's cube in
// PointShadowCubes. A point light has one map seen from the inside, so the
// receiver picks the face by its major axis and the taps move in world space
// rather than in the map's.
float PointShadow(float3 worldPosition, float3 normalGeometry, float2 pixel, uint cubeIndex)
{
	// Section 6.5.4: no cube, no shadow.
	if (cubeIndex >= Shadows.PointShadowCount)
	{
		return 1.0;
	}
	const PointShadowGpu shadow = Shadows.PointShadows[cubeIndex];
	const float3 lightPosition = shadow.Position;
	const float sourceRadius = shadow.SourceRadius;
	const float nearClip = shadow.NearClip;
	const float farClip = shadow.FarClip;
	const float texelAngle = shadow.TexelAngle;

	// Step 1. The major axis decides both the face and the world size of a texel:
	// a face covers 90 degrees, so a texel is TexelAngle radians wide and the
	// receiver is TexelAngle * zMajor metres from the light along that axis.
	const float3 v0 = worldPosition - lightPosition;
	const float zMajor0 = max(max(abs(v0.x), abs(v0.y)), abs(v0.z));
	const float texel = texelAngle * zMajor0;

	// Step 2. The normal offset, in world space this time: a point light's map has
	// no texel-per-metre the way a cascade does, so the offset scales with distance.
	const float3 offsetWorld = worldPosition + normalGeometry * (1.5 * texel);
	const float3 v = offsetWorld - lightPosition;
	const float zMajor = max(max(abs(v.x), abs(v.y)), abs(v.z));

	// Step 3. Reversed-Z depth on the major face. A point face's projection has no
	// w to divide by in the usual way, so the depth is the reversed-Z formula
	// applied to the linear distance.
	const float receiverDepth = nearClip * (farClip - zMajor) / max((farClip - nearClip) * zMajor, 1e-6);

	// Step 4. The two axes the taps move along, perpendicular to the direction to
	// the receiver, built the way section 6.7.5 step 2 builds one.
	const float distanceToReceiver = max(length(v), 1e-6f);
	const float3 direction = v / distanceToReceiver;
	const float3 up = abs(direction.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
	const float3 tangent = normalize(cross(up, direction));
	const float3 bitangent = cross(direction, tangent);

	// Step 5. The light's own radius, and never less than a texel: a light with no
	// radius still has a map with a finite resolution, and filtering it at a point
	// would alias.
	const float radius = max(sourceRadius, 1.5 * texel);
	const float phi = 6.28318530718 * InterleavedGradientNoise(pixel);

	float sum = 0.0;
	const uint sampleCount = SHADOW_QUALITY == SHADOW_QUALITY_HIGH ? 16u : 4u;
	[loop] for (uint sampleIndex = 0u; sampleIndex < sampleCount; ++sampleIndex)
	{
		const float2 offset = VogelDiskSample(sampleIndex, sampleCount, phi);
		const float3 samplePosition = v + (tangent * offset.x + bitangent * offset.y) * radius;
		sum += ShadowTapCube(PointShadowCubes, float4(samplePosition, float(cubeIndex)), receiverDepth);
	}
	return sum / float(sampleCount);
}
