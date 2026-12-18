// The dual-filter bloom of 06-Renderer.md section 6.10.2 (Jimenez 2014): thirteen
// taps down, a tent up, no threshold.
//
// The downsample reads SceneColor and then the chain itself, so its source is a
// parameter of the constant buffer rather than a fixed binding; the upsample reads
// two levels and writes the coarser of them in place, which is what the section asks
// for and what keeps the chain at L textures rather than 2L - 1.
//
// KARIS is the weighting permutation of the first downsample only (section 6.10.2):
// the level-0 pass averages the bright pixels of SceneColor with a luminance weight,
// so a saturated red does not drag a white neighbour into the glow.

#include "Common/Bloom.hlsli"
#include "Common/Permutations.hlsli"

// The downsample's source level. The upsample binds no sampled view of the level it
// writes: one image is in one layout per dispatch, so a level cannot be both this
// and a UAV of the same dispatch, and the upsample reads its own base from the UAV
// instead (section 6.10.2's in-place upsample).
Texture2D<float4> BloomSource : register(t0, space0);
// The level the upsample adds to its own: sampled, and never written by the same
// dispatch.
Texture2D<float4> BloomUpsampleSource : register(t0, space0);

[numthreads(8, 8, 1)]
void BloomDownsampleCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	if (dispatchThreadId.x >= uint(DestSize.x) || dispatchThreadId.y >= uint(DestSize.y))
	{
		return;
	}

	// The centre of this texel, and the four corner taps of the 4x4 source box under
	// it: the offsets of section 6.10.2 are in source texels, so +-1 texel around the
	// centre with bilinear filtering averages exactly the four texels of a quadrant.
	const float2 centre = (float2(dispatchThreadId.xy) + 0.5f) * InvDestSize;
	const float4 d = SanitizeTap(BloomSource.SampleLevel(LinearClampBloom, centre + float2(-1.0f, -1.0f) * InvSourceSize, 0));
	const float4 e = SanitizeTap(BloomSource.SampleLevel(LinearClampBloom, centre + float2(1.0f, -1.0f) * InvSourceSize, 0));
	const float4 i = SanitizeTap(BloomSource.SampleLevel(LinearClampBloom, centre + float2(-1.0f, 1.0f) * InvSourceSize, 0));
	const float4 j = SanitizeTap(BloomSource.SampleLevel(LinearClampBloom, centre + float2(1.0f, 1.0f) * InvSourceSize, 0));

	// The nine taps of the wider filter: the same four corner positions at +-2 texels
	// plus the four edge midpoints, which overlap the inner box on purpose. They are
	// what keeps a bright thin line from aliasing as the chain shrinks.
	const float4 a = SanitizeTap(BloomSource.SampleLevel(LinearClampBloom, centre + float2(-2.0f, -2.0f) * InvSourceSize, 0));
	const float4 b = SanitizeTap(BloomSource.SampleLevel(LinearClampBloom, centre + float2(0.0f, -2.0f) * InvSourceSize, 0));
	const float4 c = SanitizeTap(BloomSource.SampleLevel(LinearClampBloom, centre + float2(2.0f, -2.0f) * InvSourceSize, 0));
	const float4 f = SanitizeTap(BloomSource.SampleLevel(LinearClampBloom, centre + float2(-2.0f, 0.0f) * InvSourceSize, 0));
	const float4 g = SanitizeTap(BloomSource.SampleLevel(LinearClampBloom, centre, 0));
	const float4 h = SanitizeTap(BloomSource.SampleLevel(LinearClampBloom, centre + float2(2.0f, 0.0f) * InvSourceSize, 0));
	const float4 k = SanitizeTap(BloomSource.SampleLevel(LinearClampBloom, centre + float2(-2.0f, 2.0f) * InvSourceSize, 0));
	const float4 l = SanitizeTap(BloomSource.SampleLevel(LinearClampBloom, centre + float2(0.0f, 2.0f) * InvSourceSize, 0));
	const float4 m = SanitizeTap(BloomSource.SampleLevel(LinearClampBloom, centre + float2(2.0f, 2.0f) * InvSourceSize, 0));

	// Section 6.10.2's five BOX AVERAGES: each is the mean of its four bilinear taps, so
	// the divisor is the tap count (four) and the box weights 0.5 and 0.125 are applied
	// afterwards, by the expressions below. Skipping the divisor here would make every
	// level four times brighter than the one under it, and the upsample adds the levels
	// together, so the chain would come out 4^L times the frame instead of the frame.
	const float4 inner = 0.25f * (d + e + i + j);
	const float4 tl = 0.25f * (a + b + f + g);
	const float4 tr = 0.25f * (b + c + g + h);
	const float4 bl = 0.25f * (f + g + k + l);
	const float4 br = 0.25f * (g + h + l + m);

#if KARIS == KARIS_ON
	// The weight of a box is its own weight over 1 + its luminance, which divides a
	// hot pixel's share of the average by how hot it is. The weight is a scalar: it
	// divides the whole box, every channel alike, and the denominator is the sum of
	// the five weights rather than one per channel.
	const float weightInner = 0.5f / (1.0f + Luminance(inner.rgb));
	const float weightTl = 0.125f / (1.0f + Luminance(tl.rgb));
	const float weightTr = 0.125f / (1.0f + Luminance(tr.rgb));
	const float weightBl = 0.125f / (1.0f + Luminance(bl.rgb));
	const float weightBr = 0.125f / (1.0f + Luminance(br.rgb));
	const float weightSum = max(weightInner + weightTl + weightTr + weightBl + weightBr, 1e-5f);
	BloomOutput[dispatchThreadId.xy] = (weightInner * inner + weightTl * tl + weightTr * tr +
										  weightBl * bl + weightBr * br) /
									   weightSum;
#else
	// 0.5 + 4 * 0.125 = 1: the five box weights are an average, which is what makes a
	// uniform frame come back out of the chain unchanged.
	BloomOutput[dispatchThreadId.xy] = 0.5f * inner + 0.125f * (tl + tr + bl + br);
#endif
}

[numthreads(8, 8, 1)]
void BloomUpsampleCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	if (dispatchThreadId.x >= uint(DestSize.x) || dispatchThreadId.y >= uint(DestSize.y))
	{
		return;
	}

	// The tent samples the finer level, and each tap sits one *destination* texel
	// from the next: two of the source's, so bilinear filtering averages a 2x2 block
	// of it. Sampling one source texel instead would give the filter a 1.5-destination-
	// texel footprint and the chain would come back up blocky.
	const float2 centre = (float2(dispatchThreadId.xy) + 0.5f) * InvDestSize;
	float4 tent = float4(0.0f, 0.0f, 0.0f, 0.0f);
	[unroll] for (int offsetY = -1; offsetY <= 1; ++offsetY)
	{
		[unroll] for (int offsetX = -1; offsetX <= 1; ++offsetX)
		{
			const float weight = (2.0f - abs(float(offsetX))) * (2.0f - abs(float(offsetY)));
			const float4 tap = BloomUpsampleSource.SampleLevel(
				LinearClampBloom, centre + float2(float(offsetX), float(offsetY)) * InvDestSize, 0);
			tent += weight * SanitizeTap(tap);
		}
	}

	// [1 2 1; 2 4 2; 1 2 1] / 16, summed as weights 1, 2, 4 rather than as a
	// 3x3 kernel: the corner taps carry 1 each and the edges 2.
	tent /= 16.0f;

	// In place: this level is the destination, and its own base is read back from the
	// UAV at the texel this thread also writes. No thread reads a neighbour of what it
	// writes, so the dispatch needs no barrier, and the image stays in the one layout
	// a UAV wants.
	// Section 6.10.2 places "bloom = U(0) / L" on the result. This dispatch is the
	// last writer of level 0 and nothing reads it afterwards, so the finest level
	// applies the division itself with ResultScale = 1 / L; every other dispatch sets
	// it to 1, because a coarser level is read by the next one up.
	BloomOutput[dispatchThreadId.xy] = (SanitizeTap(float4(BloomOutput[dispatchThreadId.xy])) + tent) * ResultScale;
}
