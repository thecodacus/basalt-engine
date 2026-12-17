// The BRDF / DFG lookup table, docs/design/06-Renderer.md section 6.7.6. One
// texel per (NoV, roughness) pair: the two integrals of the split-sum
// approximation, evaluated with importance sampling over the hemisphere.
//
// The table is written directly into the image it becomes, unlike the cube-map
// passes: a 2D image is bindable as a UAV as it is (06-Renderer.md section
// 6.3.9), so there is no intermediate to copy from. Nothing here samples an
// image, so this is the only IBL entry with no sampler and no sampled texture.
//
// The two numbers the shader needs -- the table's edge and the sample count --
// come from section 6.7.3's IblConstants rather than from constants in this
// file, so the generator owns them and the binding layout is the same one the
// other IBL entries use.
//
// `V_SmithGGXCorrelated`, the GGX importance sample and the alpha convention are
// Common/Brdf.hlsli's, which is where section 6.5.3's formulas live.

#include "Common/Brdf.hlsli"
#include "Common/Math.hlsli"
#include "Common/ShaderInterop.hlsli"

// 256 x 256 RGBA16_FLOAT, `.rg` used (06-Renderer.md section 6.7.6).
RWTexture2D<float4> BrdfLutOutput : register(u0, space0);

cbuffer IblConstantsBuffer : register(b0, space0)
{
	IblConstants Ibl;
};

[numthreads(8, 8, 1)]
void BrdfLutCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	if (dispatchThreadId.x >= Ibl.FaceSize || dispatchThreadId.y >= Ibl.FaceSize)
	{
		return;
	}

	// Section 6.7.6 step 1. The x axis is NoV and the y axis is the perceptual
	// roughness, which is what ForwardLit.hlsl samples the table with.
	const float noV = (dispatchThreadId.x + 0.5) / float(Ibl.FaceSize);
	const float roughness = (dispatchThreadId.y + 0.5) / float(Ibl.FaceSize);
	const float alpha = roughness * roughness;

	// The view sits at NoV from the normal, in the xz plane, so the integral
	// depends only on the pair and not on the azimuth.
	const float3 view = float3(sqrt(max(0.0, 1.0 - noV * noV)), 0.0, noV);
	const float3 normal = float3(0.0, 0.0, 1.0);
	const float3 tangent = float3(1.0, 0.0, 0.0);
	const float3 bitangent = float3(0.0, 1.0, 0.0);

	float2 accumulation = float2(0.0, 0.0);
	for (uint sampleIndex = 0u; sampleIndex < Ibl.SampleCount; ++sampleIndex)
	{
		// Step 2.1: Common/Math.hlsli's Hammersley, whose radical inverse is the
		// bit reversal of section 6.7.5 step 3.1.
		const float2 xi = Hammersley(sampleIndex, Ibl.SampleCount);
		const float3 halfVector = GgxImportanceSample(normal, tangent, bitangent, alpha, xi);

		// The light is the mirror of the view about the half vector, which makes
		// (L, H) a valid reflection pair rather than two arbitrary directions.
		const float3 light = 2.0 * dot(view, halfVector) * halfVector - view;
		const float noL = saturate(light.z);
		if (noL <= 0.0)
		{
			continue;
		}

		const float noH = saturate(halfVector.z);
		const float voH = saturate(dot(view, halfVector));
		const float visibility = V_SmithGGXCorrelated(noV, noL, alpha);
		// Step 2.3. NoH is positive whenever NoL and NoV are, because the half
		// vector of two directions above the horizon is above it too; the guard is
		// for the texel at NoV = 0, whose view lies on the horizon.
		const float geometry = visibility * 4.0 * noL * voH / max(noH, 1e-6);
		const float fresnel = pow(1.0 - voH, 5.0);
		accumulation += float2((1.0 - fresnel) * geometry, fresnel * geometry);
	}

	// The skipped samples still count: dividing by all of them makes the table the
	// mean of the integrand over the whole hemisphere rather than over its visible
	// part, which is what the specular integral needs.
	BrdfLutOutput[dispatchThreadId.xy] = float4(accumulation / float(Ibl.SampleCount), 0.0, 1.0);
}
