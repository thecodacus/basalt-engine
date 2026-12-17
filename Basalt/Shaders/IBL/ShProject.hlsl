// Spherical-harmonic projection of the radiance cube into L2,
// docs/design/06-Renderer.md section 6.7.4. Two entry points and two dispatches:
// ShProjectCS integrates the texels of one cube face into per-group partial
// sums, and ShReduceCS reduces those to the 9 coefficients with section 6.7.4's
// cosine lobe and Hanning window folded in.
//
// The source is the radiance cube itself, not the six-layer intermediate of
// 6.7.2 step 2: a cube image binds fine as a shader resource, and sampling it by
// direction lets one dispatch cover all six faces with the hardware's own face
// layout. Only the *write* side needs the intermediate, because no face of a cube
// image is bindable as a UAV.

#include "Common/Math.hlsli"
#include "Common/SH.hlsli"
#include "Common/ShaderInterop.hlsli"

cbuffer IblConstantsBuffer : register(b0, space0)
{
	IblConstants Ibl;
};

// The radiance cube of 6.7.2 step 3, sampled at mip Ibl.MipLevel: section
// 6.7.1's shSourceMip, whose faces are 64 x 64.
TextureCube<float4> Radiance : register(t0, space0);
// Linear, clamp: the texel centre of step 1 is an exact texel sample and the
// poles are inside a face, so nothing wraps.
SamplerState LinearClamp : register(s0, space0);

// Section 6.7.4's PartialSums: 384 thread groups of 10 float4, the nine
// coefficients and the accumulated solid angle.
RWStructuredBuffer<float4> PartialSums : register(u0, space0);

// ShReduceCS reads those partial sums and writes ShResult, which is
// ViewConstants::SkySH (section 6.3.7): 9 float4, rgb = C_lm, w unused.
StructuredBuffer<float4> ShPartialSums : register(t0, space0);
RWStructuredBuffer<float4> ShResult : register(u0, space0);

// 64 threads per group in both dispatches, and 10 accumulators per thread: the
// 9 coefficients plus the solid angle.
static const uint kShGroupThreads = 64u;
static const uint kShAccumulators = 10u;
// 8 x 8 thread groups per face, so 64 groups per face and 384 in all.
static const uint kShGroupsPerFace = 64u;
static const uint kShGroupCount = 6u * kShGroupsPerFace;

groupshared float4 s_Sums[kShGroupThreads * kShAccumulators];

// A tree reduction of s_Sums down to its first kShAccumulators entries: 64
// threads halve the range six times, and each level adds the upper half into the
// lower one. Both entry points reduce through this one array, because a group
// belongs to one dispatch only.
void ShGroupReduce(uint threadIndex)
{
	[unroll]
	for (uint stride = kShGroupThreads / 2u; stride > 0u; stride >>= 1u)
	{
		if (threadIndex < stride)
		{
			[unroll]
			for (uint accumulator = 0u; accumulator < kShAccumulators; ++accumulator)
			{
				s_Sums[threadIndex * kShAccumulators + accumulator] +=
					s_Sums[(threadIndex + stride) * kShAccumulators + accumulator];
			}
		}
		GroupMemoryBarrierWithGroupSync();
	}
}

[numthreads(8, 8, 1)]
void ShProjectCS(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 groupThreadId : SV_GroupThreadId,
	uint3 groupId : SV_GroupID)
{
	// The index ShReduceCS walks: its thread t sums groups t, t + 64, ..., which
	// is one texel position on each of the six faces, so the face has to be the
	// high part of the index.
	const uint groupIndex = groupId.z * kShGroupsPerFace + groupId.y * 8u + groupId.x;
	const uint threadIndex = groupThreadId.x + groupThreadId.y * 8u;

	// Each thread zeroes its own ten accumulators: 64 threads times 10 is the whole
	// array, so there is nothing to stride over.
	[unroll]
	for (uint accumulator = 0u; accumulator < kShAccumulators; ++accumulator)
	{
		s_Sums[threadIndex * kShAccumulators + accumulator] = float4(0.0f, 0.0f, 0.0f, 0.0f);
	}
	GroupMemoryBarrierWithGroupSync();

	if (dispatchThreadId.x < Ibl.FaceSize && dispatchThreadId.y < Ibl.FaceSize)
	{
		const float2 texelUv = (dispatchThreadId.xy + 0.5) / float(Ibl.FaceSize);
		const float3 direction = CubeTexelToDirection(dispatchThreadId.z, texelUv);

		// Steps 1 and 2: the texel's face coordinates and the solid angle it
		// subtends. A face texel is a rectangle in tangent space, so its solid
		// angle falls off as the direction tilts away from the face normal.
		const float a = 2.0f * texelUv.x - 1.0f;
		const float b = 2.0f * texelUv.y - 1.0f;
		const float texelAngle = 2.0f / float(Ibl.FaceSize);
		const float solidAngle = texelAngle * texelAngle / pow(1.0f + a * a + b * b, 1.5f);

		const float3 radiance = Radiance.SampleLevel(LinearClamp, direction, float(Ibl.MipLevel)).rgb;

		float basis[9];
		ShBasisL2(direction, basis);
		[unroll]
		for (uint coefficient = 0u; coefficient < 9u; ++coefficient)
		{
			s_Sums[threadIndex * kShAccumulators + coefficient] += float4(radiance * basis[coefficient] * solidAngle, 0.0f);
		}
		// Entry 9 carries the solid angle in .x: ShReduceCS renormalises with it,
		// so the projection integrates over exactly the sphere the faces cover.
		s_Sums[threadIndex * kShAccumulators + 9].x += solidAngle;
	}
	GroupMemoryBarrierWithGroupSync();

	ShGroupReduce(threadIndex);

	if (threadIndex == 0u)
	{
		[unroll]
		for (uint accumulator = 0u; accumulator < kShAccumulators; ++accumulator)
		{
			PartialSums[groupIndex * kShAccumulators + accumulator] = s_Sums[accumulator];
		}
	}
}

[numthreads(64, 1, 1)]
void ShReduceCS(uint groupThreadId : SV_GroupThreadId)
{
	float4 sums[kShAccumulators];
	[unroll]
	for (uint accumulator = 0u; accumulator < kShAccumulators; ++accumulator)
	{
		sums[accumulator] = float4(0.0f, 0.0f, 0.0f, 0.0f);
	}

	// Thread t sums the groups t, t + 64, ..., which is six groups: one per cube
	// face at the same position within the face.
	for (uint group = groupThreadId; group < kShGroupCount; group += kShGroupThreads)
	{
		[unroll]
		for (uint accumulator = 0u; accumulator < kShAccumulators; ++accumulator)
		{
			sums[accumulator] += ShPartialSums[group * kShAccumulators + accumulator];
		}
	}

	[unroll]
	for (uint accumulator = 0u; accumulator < kShAccumulators; ++accumulator)
	{
		s_Sums[groupThreadId * kShAccumulators + accumulator] = sums[accumulator];
	}
	GroupMemoryBarrierWithGroupSync();

	ShGroupReduce(groupThreadId);

	if (groupThreadId != 0u)
	{
		return;
	}

	// The projection is renormalised so the solid angle of the whole sphere is
	// exactly 4 pi: the six faces of a cube map tile the sphere, but the discretised
	// texel solid angles do not add up to it exactly, and an uncorrected sum leaves
	// a constant environment a few percent short.
	const float renormalise = 4.0f * PI / s_Sums[9].x;

	// The degree of each of the 9 coefficients in table order.
	const uint degrees[9] = { 0u, 1u, 1u, 1u, 2u, 2u, 2u, 2u, 2u };
	[unroll]
	for (uint coefficient = 0u; coefficient < 9u; ++coefficient)
	{
		const uint degree = degrees[coefficient];
		// Section 6.7.4's finalisation: C_lm = L_lm * A_l * h_l / pi. The cosine lobe
		// is the eigenvalue of the cosine convolution and the Hanning window tapers
		// the truncated higher degrees.
		const float windowed = kShCosineLobe[degree] * kShHanningWindow[degree] / PI;
		// rgb, not one value replicated: a coloured sky has a different C_lm per
		// channel, and the basis is the same for all three. w is unused, which is
		// what ViewConstants::SkySH (section 6.3.7) says about those 9 float4.
		ShResult[coefficient] = float4(s_Sums[coefficient].rgb * renormalise * windowed, 0.0f);
	}
}
