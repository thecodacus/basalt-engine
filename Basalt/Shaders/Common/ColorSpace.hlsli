// Linear/display conversion, docs/design/06-Renderer.md section 6.10.5.
//
// Every LDR target and the swapchain are UNORM, so the sRGB transfer function is
// applied by the tonemap pass and nowhere else: one explicit encode point is
// what keeps the overlay colours, which are authored as sRGB values, from being
// encoded twice.

// The exact sRGB OETF of section 6.10.5, not the 2.2 approximation. `select`
// rather than a ternary, because the condition is a vector.
float3 LinearToSrgb(float3 value)
{
	const float3 clamped = max(value, 0.0);
	const float3 lowPart = clamped * 12.92;
	const float3 highPart = 1.055 * pow(max(clamped, 1e-7), 1.0 / 2.4) - 0.055;
	return lerp(lowPart, highPart, step(0.0031308, clamped));
}

// Its inverse, for the overlay inputs of section 6.13 that are given as sRGB.
float3 SrgbToLinear(float3 value)
{
	const float3 clamped = max(value, 0.0);
	const float3 lowPart = clamped / 12.92;
	const float3 highPart = pow((clamped + 0.055) / 1.055, 2.4);
	return lerp(lowPart, highPart, step(0.04045, clamped));
}