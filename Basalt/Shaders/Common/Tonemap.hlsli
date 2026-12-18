// The four tonemappers of docs/design/06-Renderer.md section 6.10.4, selected by
// the TONEMAPPER permutation (Common/Permutations.hlsli).
//
// All of them take linear, exposed Rec.709 in and return display-linear [0, 1]:
// the sRGB encode of section 6.10.5 happens after the choice, not inside it. The
// coefficients are the published ones, written out rather than derived, so a
// change to them is visible as a change of golden.

// Stephen Hill's fit of the ACES RRT+ODT. The matrices multiply column vectors,
// v' = M * v, and section 6.10.4 gives them with their rows in order -- which is
// also the order an HLSL constructor fills a float3x3 in, so the arguments below
// are the section's rows read left to right. Each row sums to one, which is what
// makes white stay white through both of them.
static const float3x3 AcesInputMatrix = float3x3(
	0.59719, 0.35458, 0.04823,
	0.07600, 0.90834, 0.01566,
	0.02840, 0.13383, 0.83777);
static const float3x3 AcesOutputMatrix = float3x3(
	1.60475, -0.53108, -0.07367,
	-0.10208, 1.10813, -0.00605,
	-0.00327, -0.07276, 1.07602);

float3 AcesRrtAndOdtFit(float3 value)
{
	const float3 numerator = value * (value + 0.0245786) - 0.000090537;
	const float3 denominator = value * (0.983729 * value + 0.4329510) + 0.238081;
	return numerator / denominator;
}

float3 TonemapAces(float3 value)
{
	const float3 fitted = AcesRrtAndOdtFit(mul(AcesInputMatrix, value));
	return saturate(mul(AcesOutputMatrix, fitted));
}

// The minimal AgX of Wrensch 2023. These matrices are given as columns in section
// 6.10.4, so they are written as columns and applied by hand: HLSL's float3x3 is
// row-major and its constructor fills a row at a time.
static const float3 AgxInsetColumn0 = float3(0.842479062253094, 0.0423282422610123, 0.0423756549057051);
static const float3 AgxInsetColumn1 = float3(0.0784335999999992, 0.878468636469772, 0.0784336);
static const float3 AgxInsetColumn2 = float3(0.0792237451477643, 0.0791661274605434, 0.879142973793104);
static const float3 AgxOutsetColumn0 = float3(1.19687900512017, -0.0528968517574562, -0.0529716355144438);
static const float3 AgxOutsetColumn1 = float3(-0.0980208811401368, 1.15190312990417, -0.0980434501171241);
static const float3 AgxOutsetColumn2 = float3(-0.0990297440797205, -0.0989611768448433, 1.15107367264116);

float3 TonemapAgx(float3 value)
{
	float3 v = AgxInsetColumn0 * value.r + AgxInsetColumn1 * value.g + AgxInsetColumn2 * value.b;

	// Step 2: the log encode, over the range the fit was made for.
	const float minEv = -12.47393;
	const float maxEv = 4.026069;
	v = clamp(log2(max(v, 1e-10)), minEv, maxEv);
	v = (v - minEv) / (maxEv - minEv);

	// Step 3: the sigmoid. x2 and x4 are written out because the polynomial is
	// quadratic in each of them and a compiler that folds the powers differently is
	// a compiler that produces a different golden.
	const float3 x2 = v * v;
	const float3 x4 = x2 * x2;
	v = 15.5 * x4 * x2 - 40.14 * x4 * v + 31.96 * x4 - 6.868 * x2 * v + 0.4298 * x2 + 0.1191 * v - 0.00232;

	// Step 4: out of the fit's space and into display-linear.
	v = AgxOutsetColumn0 * v.x + AgxOutsetColumn1 * v.y + AgxOutsetColumn2 * v.z;
	return saturate(pow(max(v, 0.0), 2.2));
}

// Khronos PBR Neutral (Khronos 2024). It compresses only the part of the colour
// above a threshold, and desaturates by however much the peak moved.
float3 TonemapKhronosNeutral(float3 value)
{
	const float startCompression = 0.8 - 0.04;
	const float desaturation = 0.15;

	// Step 1: the offset of the darkest channel keeps the hue below the knee, where
	// the compression and the desaturation would otherwise shift it.
	const float x = min(min(value.r, value.g), value.b);
	const float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
	float3 colour = value - offset;

	// Step 2: nothing above the knee, nothing to do.
	const float peak = max(max(colour.r, colour.g), colour.b);
	if (peak < startCompression)
	{
		return colour;
	}

	// Steps 3 and 4.
	const float d = 1.0 - startCompression;
	const float newPeak = 1.0 - d * d / (peak + d - startCompression);
	colour *= newPeak / peak;
	const float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
	return lerp(colour, float3(newPeak, newPeak, newPeak), g);
}

// Section 6.10.4's selection. Linear is the debugging case: it clips, which is why
// the table calls it "debugging only".
float3 TonemapColor(float3 value)
{
#if TONEMAPPER == TONEMAPPER_AGX
	return TonemapAgx(value);
#elif TONEMAPPER == TONEMAPPER_PBR_NEUTRAL
	return TonemapKhronosNeutral(value);
#elif TONEMAPPER == TONEMAPPER_ACES
	return TonemapAces(value);
#else
	return saturate(value);
#endif
}

// Section 6.17's overdraw ramp. The forward pass adds one tenth of a fragment per
// fragment while that view is on, so the value that arrives here is a count: black
// under one tenth of the way to two fragments, blue up to five, green to ten, and
// red from there on. The ramp is defined on display-linear values, so the encode
// that follows it applies as it does to every other view.
float3 OverdrawRamp(float count)
{
	const float3 blue = float3(0.0, 0.0, 1.0);
	const float3 green = float3(0.0, 1.0, 0.0);
	const float3 red = float3(1.0, 0.0, 0.0);
	if (count < 0.2)
	{
		return blue * (count / 0.2);
	}
	if (count < 0.5)
	{
		return lerp(blue, green, (count - 0.2) / 0.3);
	}
	return lerp(green, red, saturate((count - 0.5) / 0.5));
}
