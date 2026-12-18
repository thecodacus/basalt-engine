// Steps 2 to 4 of ground-truth ambient occlusion, docs/design/06-Renderer.md
// section 6.9: the horizon search and the two passes that clean it up. The
// depth prefilter of section 6.9.2 is in GTAO.hlsl.
//
// Three compute entry points, all in groups of 8x8x1 and dispatched over their
// own output (section 6.9.1):
//
//   GTAOMainCS      the horizon search itself (section 6.9.3)
//   GTAODenoiseCS   the two-pass atrous bilateral filter (section 6.9.4)
//   GTAOUpsampleCS  joint bilateral upsample to the internal resolution
//
// Every dispatch works at the AO resolution, which is half the internal
// resolution or all of it on Ultra, except the upsample, which works at the
// internal resolution and writes it.
//
// The pass reads the D32 depth buffer through an R32_FLOAT view and the
// RG16_SNORM normal buffer through a float2 view. No sampler is declared: the
// depth pyramid is addressed by integer texel, and clamping that coordinate by
// hand is exactly the PointClamp of section 6.9.3 step 6.4.2.
//
// The registers are declared per file rather than shared with GTAO.hlsl because
// ShaderMake gives every entry point of a file the file's permutation axes, so
// no preprocessor condition can tell one entry point of a file from another. A
// union register map would then force these three passes to bind a typed depth
// UAV they never write, and one subresource of an image may only be in one
// layout at a time -- binding a UAV view of the pyramid's first level next to a
// sampled view of the whole pyramid is a validation error, not a shortcut.
#include "Common/ShaderInterop.hlsli"
#include "Common/Math.hlsli"
#include "Common/GTAO.hlsli"
#include "Common/Octahedral.hlsli"

Texture2D<float> AODepthMips : register(t0, space0);  // the pyramid, all levels
Texture2D<float> Depth : register(t1, space0);        // the frame's D32 depth
Texture2D<float2> Normals : register(t2, space0);     // octahedral, internal res
Texture2D<float4> AOSource : register(t3, space0);    // AORaw or AOPing
RWTexture2D<float4> GtaoColorDestination : register(u0, space0); // one AO image

// Step 2 of section 6.9: the horizon search. One thread per AO texel, so the
// whole cost of the pass is SliceCount * StepsPerSlice * 2 depth reads.
[numthreads(8, 8, 1)]
void GTAOMainCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	const uint2 pixel = uint2(dispatchThreadId.xy);
	if (any(pixel >= uint2(Params.AOResSize)))
	{
		return;
	}

	const float zCentre = AODepthMips.Load(int3(int2(pixel), 0));
	if (zCentre >= Params.FarClip * 0.999f)
	{
		// The cleared depth, or a sky: nothing occludes it (6.9.3 step 1).
		GtaoColorDestination[pixel] = float4(0.5f, 0.5f, 1.0f, 1.0f);
		return;
	}

	const float2 centre = float2(pixel) + 0.5f;
	const float3 position = GtaoViewPos(centre, zCentre);
	const float3 viewDirection =
		(Params.IsOrthographic != 0u) ? float3(0.0f, 0.0f, 1.0f) : normalize(-position);

	const float3 normal = OctDecode(Normals.Load(int3(GtaoToInternalPixel(pixel), 0)));

	// The search radius in AO texels, clamped to a quarter of the image so a huge
	// radius cannot reach across the whole frame (6.9.3 step 4).
	const float radiusPixels = (Params.IsOrthographic != 0u)
			? Params.Radius * Params.RadiusToPixels
			: Params.Radius * Params.RadiusToPixels / zCentre;
	const float radius = min(radiusPixels, Params.MaxRadiusPixels);
	if (radius < 1.0f)
	{
		// A radius below a texel has nothing to resolve.
		GtaoColorDestination[pixel] = float4(normal * 0.5f + 0.5f, 1.0f);
		return;
	}

	const float noiseSlice = InterleavedGradientNoise(float2(pixel));
	const float noiseStep = InterleavedGradientNoise(float2(pixel.y, pixel.x) + 17.0f);

	float visibility = 0.0f;
	float3 bent = float3(0.0f, 0.0f, 0.0f);

	for (uint slice = 0u; slice < Params.SliceCount; ++slice)
	{
		const float phi = (PI / float(Params.SliceCount)) * (float(slice) + noiseSlice);
		// The screen direction is +y down, the view-space one +y up, so the sign of
		// the y component differs between the two (6.9.3 step 6.1).
		const float2 screenDirection = float2(cos(phi), sin(phi));
		const float3 direction = float3(cos(phi), -sin(phi), 0.0f);

		// The slice's plane contains the view direction and the screen direction, so
		// axis is that plane's normal and the normal is projected onto the plane
		// itself (6.9.3 step 6.2 to 6.3).
		const float3 orthogonal = direction - dot(direction, viewDirection) * viewDirection;
		const float orthogonalLength = length(orthogonal);
		if (orthogonalLength < 1e-5f)
		{
			// The screen direction points at the eye: no plane, no contribution.
			continue;
		}
		const float3 axis = normalize(cross(orthogonal, viewDirection));

		const float3 projectedNormal = normal - axis * dot(normal, axis);
		const float projectedLength = length(projectedNormal);
		if (projectedLength < 1e-5f)
		{
			// The normal is along the slice's axis, so the slice sees the surface
			// edge-on and every term below carries projectedLength as a weight.
			continue;
		}

		const float signNormal = sign(dot(orthogonal, projectedNormal));
		const float cosineNormal = saturate(dot(projectedNormal, viewDirection) / projectedLength);
		const float sliceAngle = signNormal * acos(cosineNormal);

		float horizons[2];
		[unroll]
		for (uint sideIndex = 0u; sideIndex < 2u; ++sideIndex)
		{
			const float side = (sideIndex == 0u) ? 1.0f : -1.0f;
			const float lowCos = cos(sliceAngle + side * (PI * 0.5f));
			float horizonCos = lowCos;

			for (uint step = 0u; step < Params.StepsPerSlice; ++step)
			{
				// Quadratic spacing with a linear floor, so the near steps resolve the
				// contact and the far ones still reach the radius.
				const float t = (float(step) + noiseStep) / float(Params.StepsPerSlice);
				const float stepPixels = max(t * t * radius, float(step) + 1.0f);
				const float2 samplePixel = centre + side * screenDirection * stepPixels;

				// Outside the image there is no depth to read, so the step is skipped
				// rather than clamped (6.9.3 step 6.4.2).
				if (any(samplePixel < 0.0f) || any(samplePixel >= Params.AOResSize))
				{
					continue;
				}

				// Level k of the pyramid covers the image k halvings at a time, so the
				// texel a sample lands on is the sample's own texel shifted down by the
				// level. The view position comes from the sample's own coordinate
				// rather than from the texel's centre, which is what keeps a level-1
				// sample from being pulled a whole texel towards the origin
				// (6.9.3 step 6.4.2).
				const float mip = clamp(floor(log2(stepPixels)) - 3.0f, 0.0f, 4.0f);
				const uint2 texel = min(uint2(samplePixel) >> uint(mip), GtaoPyramidSize(uint(mip)) - uint2(1u, 1u));
				const float3 sampled = GtaoViewPos(samplePixel, AODepthMips.Load(int3(int2(texel), int(mip))));

				const float3 delta = sampled - position;
				const float distance = length(delta);
				const float cosine = dot(delta / distance, viewDirection);
				// The falloff turns a sample that is very far into a no-op, which is
				// also what makes a sky texel behind the horizon harmless.
				const float weight = saturate(distance * Params.FalloffMul + Params.FalloffAdd);
				horizonCos = max(horizonCos, lerp(lowCos, cosine, weight));
			}

			horizons[sideIndex] = side * acos(clamp(horizonCos, -1.0f, 1.0f));
		}

		// Clamp both horizons to the hemisphere around the slice angle.
		const float hLower = sliceAngle + max(horizons[1] - sliceAngle, -PI * 0.5f);
		const float hUpper = sliceAngle + min(horizons[0] - sliceAngle, PI * 0.5f);

		// The analytic integral of the arc the search left unoccluded
		// (6.9.3 step 6.6).
		const float arc = 0.25f * (-cos(2.0f * hLower - sliceAngle) + cos(sliceAngle) + 2.0f * hLower * sin(sliceAngle))
			+ 0.25f * (-cos(2.0f * hUpper - sliceAngle) + cos(sliceAngle) + 2.0f * hUpper * sin(sliceAngle));

		visibility += projectedLength * arc;

		// The bent normal uses the centre of that arc rather than the paper's
		// analytic bent normal, which section 6.9.3 records as the chosen
		// simplification.
		const float arcCentre = 0.5f * (hLower + hUpper);
		bent += (cos(arcCentre) * viewDirection + sin(arcCentre) * orthogonal / orthogonalLength) * projectedLength * arc;
	}

	visibility /= float(Params.SliceCount);
	const float bentLength = length(bent);
	const float3 bentNormal = (bentLength > 1e-4f) ? bent / bentLength : normal;
	GtaoColorDestination[pixel] = float4(bentNormal * 0.5f + 0.5f, saturate(visibility));
}

// Steps 3 and 4a of section 6.9: the 5x5 bilateral filter, run twice with a
// stride of 1 and then 2 so the second pass reaches twice as far for the same
// cost. `DenoiseStride` is what tells the two runs apart.
[numthreads(8, 8, 1)]
void GTAODenoiseCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	const uint2 pixel = uint2(dispatchThreadId.xy);
	if (any(pixel >= uint2(Params.AOResSize)))
	{
		return;
	}

	const float zCentre = AODepthMips.Load(int3(int2(pixel), 0));
	const float3 normalCentre = OctDecode(Normals.Load(int3(GtaoToInternalPixel(pixel), 0)));
	const uint2 limit = uint2(Params.AOResSize) - uint2(1u, 1u);
	const int stride = int(Params.DenoiseStride);

	float4 accumulator = float4(0.0f, 0.0f, 0.0f, 0.0f);
	float weightSum = 0.0f;

	[unroll]
	for (int dy = -2; dy <= 2; ++dy)
	{
		[unroll]
		for (int dx = -2; dx <= 2; ++dx)
		{
			const int2 texel = clamp(int2(pixel) + int2(dx, dy) * stride, int2(0, 0), int2(limit));
			const float4 sample = AOSource.Load(int3(texel, 0));
			const float zSample = AODepthMips.Load(int3(texel, 0));
			const float3 normalSample = OctDecode(Normals.Load(int3(GtaoToInternalPixel(uint2(texel)), 0)));

			// A Gaussian in the tap offset, a squared distance ratio in depth and the
			// sixteenth power of the normal agreement: three weights that together
			// keep an edge in the normal or the depth buffer sharp while averaging
			// out the noise of a flat surface.
			const float spatial = exp(-float(dx * dx + dy * dy) / (2.0f * 1.5f * 1.5f));
			const float depthWeight = exp(-Square(abs(zSample - zCentre) / max(0.05f * zCentre, 1e-3f)));
			const float normalWeight = pow(saturate(dot(normalSample, normalCentre)), 16.0f);
			const float weight = spatial * depthWeight * normalWeight;

			// The encoded bent normal and the visibility are filtered together so the
			// two cannot disagree about where a crease is.
			accumulator += sample * weight;
			weightSum += weight;
		}
	}

	GtaoColorDestination[pixel] = accumulator / max(weightSum, 1e-5f);
}

// Step 4b of section 6.9: a joint bilateral upsample, which keeps the AO
// resolution's detail from bleeding across a depth edge. It does not run at all
// on Ultra, where the second denoise pass writes the internal resolution
// directly.
[numthreads(8, 8, 1)]
void GTAOUpsampleCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	const uint2 pixel = uint2(dispatchThreadId.xy);
	if (any(pixel >= uint2(Params.FullResSize)))
	{
		return;
	}

	const float scale = GtaoIsHalfResolution() ? 2.0f : 1.0f;
	const float2 source = (float2(pixel) + 0.5f) / scale - 0.5f;
	const int2 base = int2(floor(source));
	const float2 fraction = source - float2(base);

	const float zInternal = GtaoLinearize(Depth.Load(int3(int2(pixel), 0)));
	const uint2 limit = uint2(Params.AOResSize) - uint2(1u, 1u);

	float4 accumulator = float4(0.0f, 0.0f, 0.0f, 0.0f);
	float weightSum = 0.0f;
	float nearestDifference = 1e30f;
	float4 nearest = float4(0.0f, 0.0f, 0.0f, 1.0f);

	[unroll]
	for (int sy = 0; sy < 2; ++sy)
	{
		[unroll]
		for (int sx = 0; sx < 2; ++sx)
		{
			const int2 texel = clamp(base + int2(sx, sy), int2(0, 0), int2(limit));
			const float4 sample = AOSource.Load(int3(texel, 0));
			const float difference = abs(AODepthMips.Load(int3(texel, 0)) - zInternal);
			const float bilinear = (sx == 0 ? 1.0f - fraction.x : fraction.x) * (sy == 0 ? 1.0f - fraction.y : fraction.y);

			// The depth term is what stops a texel in front of an edge from smearing
			// its occlusion behind it.
			const float weight = bilinear / (0.001f * zInternal + difference);
			accumulator += sample * weight;
			weightSum += weight;
			if (difference < nearestDifference)
			{
				nearestDifference = difference;
				nearest = sample;
			}
		}
	}

	// A texel every tap disagrees with falls back to the closest one rather than to
	// zero, so a sky pixel next to a wall keeps the wall's colour (6.9.4).
	GtaoColorDestination[pixel] = (weightSum < 1e-5f) ? nearest : accumulator / weightSum;
}