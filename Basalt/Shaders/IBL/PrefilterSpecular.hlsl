// Split-sum specular prefilter, docs/design/06-Renderer.md section 6.7.5. One
// dispatch per destination mip, each texel integrating the radiance cube over
// the GGX lobe of that mip's roughness with importance sampling and picking the
// source mip from each sample's solid angle.
//
// The destination is a `RWTexture2DArray<float4>` for the same reason the radiance
// chain's is: a face of a cube image is not bindable as a UAV, so the generator
// writes this intermediate and copies each (mip, face) pair into the cube.
//
// The importance sampler and the mip choice are Karis 2013's split-sum, and the
// solid-angle-to-mip step is Colbert & Křivánek 2007 (GPU Gems 3 ch. 20).

#include "Common/Math.hlsli"
#include "Common/ShaderInterop.hlsli"

cbuffer IblConstantsBuffer : register(b0, space0)
{
	IblConstants Ibl;
};

// The radiance cube of section 6.7.2 step 3, sampled trilinearly with LinearClamp.
TextureCube<float4> SourceRadiance : register(t0, space0);
SamplerState LinearClamp : register(s0, space0);

RWTexture2DArray<float4> PrefilteredFaces : register(u0, space0);

// The GGX importance sample of section 6.7.5 step 3.2: a half vector distributed
// by the normalized GGX NDF around `normal`.
float3 GgxSample(float3 normal, float3 tangent, float3 bitangent, float alphaRoughnessSquared, float2 xi)
{
	const float phi = 6.28318530717958647692 * xi.x;
	const float cosTheta = sqrt((1.0 - xi.y) / (1.0 + (alphaRoughnessSquared * alphaRoughnessSquared - 1.0) * xi.y));
	const float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
	return normalize(tangent * (sinTheta * cos(phi)) + bitangent * (sinTheta * sin(phi)) + normal * cosTheta);
}

[numthreads(8, 8, 1)]
void PrefilterSpecularCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	if (dispatchThreadId.x >= Ibl.FaceSize || dispatchThreadId.y >= Ibl.FaceSize)
	{
		return;
	}

	// Section 6.7.5 step 1: for an environment map the normal, the view and the
	// reflection direction are the same, so the tangent basis is built around the
	// texel's own direction.
	const float3 normal = CubeTexelToDirection(dispatchThreadId.z, (dispatchThreadId.xy + 0.5) / float(Ibl.FaceSize));
	const float3 up = abs(normal.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
	const float3 tangent = normalize(cross(up, normal));
	const float3 bitangent = cross(normal, tangent);

	const float alpha = Ibl.Roughness * Ibl.Roughness;
	const float alphaSquared = alpha * alpha;

	float3 colour = float3(0.0, 0.0, 0.0);
	float weight = 0.0;
	for (uint sampleIndex = 0u; sampleIndex < Ibl.SampleCount; ++sampleIndex)
	{
		// Common/Math.hlsli's Hammersley, whose radical inverse is the
		// bit-reversal of section 6.7.5 step 3.1.
		const float2 xi = Hammersley(sampleIndex, Ibl.SampleCount);
		const float3 halfVector = GgxSample(normal, tangent, bitangent, alphaSquared, xi);
		// The mirror direction of the view about the half vector.
		const float3 reflectDirection = 2.0 * dot(normal, halfVector) * halfVector - normal;
		const float noL = dot(normal, reflectDirection);
		if (noL <= 0.0)
		{
			continue;
		}

		// Step 3.4: the NDF at the half vector and the sample's probability. With
		// N = V the general pdf D * NoH / (4 * VoH) is D / 4, because NoH = VoH.
		const float noH = saturate(dot(normal, halfVector));
		const float distribution = (alphaSquared / (3.14159265358979323846 * pow(noH * noH * (alphaSquared - 1.0) + 1.0, 2.0)));
		const float pdf = distribution * 0.25;

		// Step 3.5: the solid angle a sample covers decides which source mip it is
		// read from, so a rough lobe reads a blurred mip and a sharp one the sharpest
		// available. The + 1e-4 keeps the angle finite when the lobe is very tight.
		const float sampleSolidAngle = 1.0 / (float(Ibl.SampleCount) * pdf + 1.0e-4);
		const float mip = clamp(0.5 * log2(sampleSolidAngle / Ibl.SourceTexelSolidAngle) + 1.0, 0.0, Ibl.SourceMaxMip);

		colour += SourceRadiance.SampleLevel(LinearClamp, reflectDirection, mip).rgb * noL;
		weight += noL;
	}

	// A texel whose lobe never faces the hemisphere has no samples; writing 0
	// there would be a black speck, and there is nothing to fall back on but the
	// unweighted average of nothing, so the texel keeps the black.
	PrefilteredFaces[dispatchThreadId] = float4(colour / max(weight, 1.0e-6), 1.0);
}