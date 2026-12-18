// The microfacet BRDF, docs/design/06-Renderer.md section 6.5.3.
//
// GGX with the height-correlated Smith visibility (Heitz 2014), Schlick
// Fresnel and the split-sum approximation (Karis 2013), plus the
// multiscatter energy compensation of Fdez-Agüera 2019 in the form Filament
// uses. The diffuse lobe is not multiplied by (1 - F) for direct light, also
// following Filament, because the multiscatter term already accounts for the
// energy the specular lobe takes away.
//
// Every function takes alphaR, the *squared* perceptual roughness. Only the
// BrdfLut lookup takes the perceptual roughness, which is why both are passed
// to EvaluateDirect.

// The distribution term. alphaR is squared.
float D_GGX(float NoH, float alphaR)
{
	float alphaSq = alphaR * alphaR;
	float denominator = NoH * NoH * (alphaSq - 1.0f) + 1.0f;
	return alphaSq / (3.14159265f * denominator * denominator);
}

// Height-correlated Smith visibility (Heitz 2014). alphaR is squared.
float V_SmithGGXCorrelated(float NoV, float NoL, float alphaR)
{
	float alphaSq = alphaR * alphaR;
	float geometryTerm = NoL * sqrt(NoV * NoV * (1.0f - alphaSq) + alphaSq) +
						 NoV * sqrt(NoL * NoL * (1.0f - alphaSq) + alphaSq);
	return 0.5f / max(geometryTerm, 1e-6f);
}

// A half vector distributed by D_GGX around `normal`, at the Hammersley point
// `xi` (06-Renderer.md section 6.7.5 step 3.2). alphaR is the squared perceptual
// roughness, like every function in this file: the sample's cos(theta) is
// sqrt((1 - xi.y) / (1 + (alphaR^2 - 1) * xi.y)), which is Karis 2013's with
// alpha2 = alphaR^2. The tangent frame is the one the caller builds; it does not
// have to be orthonormal with a particular handedness, only perpendicular to
// `normal`.
float3 GgxImportanceSample(float3 normal, float3 tangent, float3 bitangent, float alphaR, float2 xi)
{
	const float alphaSq = alphaR * alphaR;
	const float phi = 6.28318530717958647692f * xi.x;
	const float cosTheta = sqrt((1.0f - xi.y) / (1.0f + (alphaSq - 1.0f) * xi.y));
	const float sinTheta = sqrt(max(0.0f, 1.0f - cosTheta * cosTheta));
	return normalize(tangent * (sinTheta * cos(phi)) + bitangent * (sinTheta * sin(phi)) + normal * cosTheta);
}

float3 F_Schlick(float VoH, float3 f0)
{
	float power = pow(1.0f - VoH, 5.0f);
	return f0 + (1.0f - f0) * power;
}

// Fdez-Agüera 2019 as Filament writes it: dfg.x is the scale and dfg.y the bias
// of the specular term, both read from the BrdfLut (06 section 6.7.6). The
// reciprocal is unbounded at roughness 0, so it is guarded instead of relying on
// the LUT never returning exactly 0.
float3 EnergyCompensation(float3 f0, float2 dfg)
{
	return 1.0f + f0 * (1.0f / max(dfg.x, 1e-4f) - 1.0f);
}

// Jimenez 2016's multi-bounce approximation, per channel (06-Renderer.md
// section 6.9.5 step 7): the ambient term of an occluded pixel picks up the
// colour of the surface it is boxed in, so a crevice in red geometry goes red
// rather than black. `v` is the visibility and `albedo` the diffuse colour.
float3 MultiBounce(float v, float3 albedo)
{
	const float3 a = 2.0404 * albedo - 0.3324;
	const float3 b = -4.7951 * albedo + 0.6417;
	const float3 c = 2.7552 * albedo + 0.6903;
	return max(v, ((v * a + b) * v + c) * v);
}

// The two lobes of one light, radiance and NoL not yet applied. They are
// separate functions because a light with a source radius uses two different
// directions for them (06 section 6.5.4 steps 5 to 7): the diffuse lobe faces
// the light's centre and the specular lobe a representative point on its sphere.

// The diffuse lobe: diffuseColor / pi. It is not multiplied by (1 - F), which is
// what Filament does, because the multiscatter term below already accounts for
// the energy the specular lobe takes away.
float3 DiffuseLobe(float3 diffuseColor)
{
	return diffuseColor * (1.0f / 3.14159265f);
}

// The specular lobe of one direction: D * V * F * energy compensation. A
// normalization of 1 is a point source; a spherical source scales D by the ratio
// of its own roughness to the surface's (06 section 6.5.4 step 6).
float3 SpecularLobe(float3 normal, float3 view, float3 light, float3 f0, float perceptualRoughness, float2 dfg, float normalization)
{
	const float alphaR = perceptualRoughness * perceptualRoughness;
	const float3 half = normalize(view + light);

	const float NoV = max(dot(normal, view), 1e-4f);
	const float NoL = saturate(dot(normal, light));
	const float NoH = saturate(dot(normal, half));
	const float VoH = saturate(dot(view, half));

	const float visibility = V_SmithGGXCorrelated(NoV, NoL, alphaR);
	const float distribution = D_GGX(NoH, alphaR) * visibility * normalization;
	return F_Schlick(VoH, f0) * distribution * EnergyCompensation(f0, dfg) * NoL;
}

// Both lobes of one light, for the lights that have a single direction: a
// directional light, and a point or spot without a source radius. The result
// still has to be multiplied by the light's radiance.
float3 EvaluateDirect(float3 normal, float3 view, float3 light, float3 f0, float3 diffuseColor, float perceptualRoughness, float2 dfg)
{
	const float NoL = saturate(dot(normal, light));
	if (NoL <= 0.0f)
	{
		return 0.0f;
	}
	return (DiffuseLobe(diffuseColor) + SpecularLobe(normal, view, light, f0, perceptualRoughness, dfg, 1.0f)) * NoL;
}
