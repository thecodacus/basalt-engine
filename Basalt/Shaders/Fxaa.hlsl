// Basalt -- FXAA, §6.10.7.
//
// The pass runs at output resolution over the tonemapped image and replaces each
// aliased pixel with a blend of its neighbourhood. FXAA cannot find a geometric
// edge -- it has no depth and no velocity -- so it finds a luminance *gradient*
// with the four diagonal neighbours and moves along the edge the gradient points
// perpendicular to.
//
// FXAA = 1 selects the filter. FXAA = 0 is the bilinear copy the pass falls back
// to, which is what a 1:1 internal resolution needs anyway.

#include "Common/Permutations.hlsli"
#include "Common/PostBindings.hlsli"

// cbuffer b0, space1, 32 bytes: section 6.10.4's four tonemap fields and then
// section 6.10.7's two, all written together by RenderTonemap (ShaderInterop.h).
// A cbuffer's members start at their own offset zero, so a pass that reads the
// tail of that buffer has to name the head explicitly.
cbuffer PostPassConstants : register(b0, space1)
{
	float4 TonemapFields;
	float2 InputTexelSize;
	float2 Unused;
};

struct FxaaPSInput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
};

// §6.10.7's three named constants.
static const float FxaaQualitySubpix = 0.75f;
static const float FxaaQualityEdgeThreshold = 0.166f;
static const float FxaaQualityEdgeThresholdMin = 0.0833f;

// How far along the found edge the filter looks, in texels. Two is the most a
// full-quality pass samples for a single direction and keeps the pass local.
static const int FxaaQualitySpan = 2;

float4 SampleLdr(float2 uv)
{
	return PostInput.SampleLevel(LinearClamp, uv, 0.0f);
}

// Adds one tap to the running average unless it sits on the other side of the
// edge, which is what stops the blur from mixing across a boundary it was only
// asked to soften.
void AddTap(inout float4 sum, inout float weight, float4 sample, float lumaMin, float lumaMax)
{
	const bool sameSide = (sample.a >= lumaMin) && (sample.a <= lumaMax);
	sum += sample * (sameSide ? 1.0f : 0.0f);
	weight += sameSide ? 1.0f : 0.0f;
}

float4 FxaaPS(FxaaPSInput input) : SV_Target0
{
	const float4 centre = SampleLdr(input.UV);

#if FXAA == 0
	return centre;
#else
	// The four diagonal neighbours, read as luminance from the alpha channel the
	// tonemapper wrote.
	const float2 texelOffset = InputTexelSize;
	const float lumaNW = SampleLdr(input.UV + float2(-texelOffset.x, -texelOffset.y)).a;
	const float lumaNE = SampleLdr(input.UV + float2(texelOffset.x, -texelOffset.y)).a;
	const float lumaSW = SampleLdr(input.UV + float2(-texelOffset.x, texelOffset.y)).a;
	const float lumaSE = SampleLdr(input.UV + float2(texelOffset.x, texelOffset.y)).a;
	const float lumaM = centre.a;

	const float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));
	const float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));
	const float lumaRange = lumaMax - lumaMin;

	// The early-out: a neighbourhood whose range is small compared with its own
	// brightest pixel is not an edge, and the two named thresholds are what decide
	// that. Dark detail gets a floor so it is not skipped just for being dark.
	const float threshold = max(FxaaQualityEdgeThresholdMin, lumaMax * FxaaQualityEdgeThreshold);
	if (lumaRange < threshold)
	{
		return float4(centre.rgb, centre.a);
	}

	// The gradient, and the direction along the edge it is perpendicular to.
	float2 direction;
	direction.x = -((lumaNW + lumaNE) - (lumaSW + lumaSE));
	direction.y = (lumaNW + lumaSW) - (lumaNE + lumaSE);

	const float dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * (0.25f * FxaaQualityEdgeThreshold), 1.0f / 128.0f);
	const float rcpDirMin = 1.0f / (min(abs(direction.x), abs(direction.y)) + dirReduce);
	const float2 step = clamp(direction * rcpDirMin, -float(FxaaQualitySpan), float(FxaaQualitySpan)) * texelOffset;

	// The blur: the centre and every neighbour that stays inside the neighbourhood's
	// own luminance range.
	float4 sum = centre;
	float weight = 1.0f;
	AddTap(sum, weight, SampleLdr(input.UV + step), lumaMin, lumaMax);
	AddTap(sum, weight, SampleLdr(input.UV - step), lumaMin, lumaMax);
	AddTap(sum, weight, SampleLdr(input.UV + step * 2.0f), lumaMin, lumaMax);
	AddTap(sum, weight, SampleLdr(input.UV - step * 2.0f), lumaMin, lumaMax);
	const float4 blurred = sum / weight;

	// How far the blurred luminance sits from the pixel's own, as a fraction of the
	// neighbourhood's range. The subpixel blend amount is the *least* the pixel moves
	// toward the blurred value; a blurred value far from the original is the case
	// that most needs softening, and the amount keeps the pixel from ever being
	// replaced outright.
	const float deviation = abs(blurred.a - lumaM) / max(lumaRange, 1e-5f);
	const float blend = saturate(lerp(FxaaQualitySubpix, 1.0f, 1.0f - deviation));

	return float4(lerp(centre.rgb, blurred.rgb, blend), centre.a);
#endif
}
