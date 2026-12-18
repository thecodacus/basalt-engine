// Viewport icon billboards, docs/design/06-Renderer.md section 6.12.4.
//
// An entity whose light, camera or audio source has no visible geometry still has to
// be selectable and has to be *seen*: this draws a 32x32 logical-pixel camera-facing
// quad at its position, twice over. Once into the entity ID target with ID_PASS = 1,
// which is what makes the icon pickable, and once visibly over the frame with
// ID_PASS = 0, where it is tinted with the colour of what it stands for.
//
// The quads are built on the CPU: their size scales with the distance so that they
// cover the same number of screen pixels however far away the entity is, and their
// axes are the camera's, which is what makes them face it. Doing that here instead
// would need the camera basis per instance and a vertex shader that reads it.

#include "Common/ShaderInterop.hlsli"

// Set 0 of section 6.3.6, bound as the view set: the frame's view constants, and the
// point-filtered clamp sampler at s2, which is what the depth read needs.
cbuffer ViewConstantsBuffer : register(b0, space0)
{
	ViewConstants View;
};

SamplerState PointClamp : register(s2, space0);

// The icon of this draw call, and the frame's depth buffer behind it.
Texture2D BaseColorMap : register(t0, space1);
Texture2D<float> Depth : register(t1, space1);
SamplerState BaseColorSampler : register(s0, space1);

struct IconVSInput
{
	float3 Position : POSITION;
	float2 TexCoord : TEXCOORD0;
	float4 Colour : COLOR0;
	float PickId : PICKID0;
};

struct IconVSOutput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
	nointerpolation float4 Colour : COLOR0;
	nointerpolation uint PickId : COLOR1;
	// The fragment's own depth in window space, for step 2's occlusion test.
	float Depth : COLOR2;
};

IconVSOutput IconsVS(IconVSInput input)
{
	IconVSOutput output;
	output.Position = mul(float4(input.Position, 1.0), View.ViewProjection);
	output.UV = input.TexCoord;
	output.Colour = input.Colour;
	output.PickId = uint(input.PickId);
	// Reversed Z: the projection maps near to 1 and far to 0, and Vulkan's window
	// depth is NDC mapped from [-1, 1] to [0, 1], which is what Depth holds.
	output.Depth = (output.Position.z / output.Position.w) * 0.5 + 0.5;
	return output;
}

#if ID_PASS == 1
// Section 6.12.1: the target is R32_UINT and the value written is the entity's pick id,
// so the ID permutation returns the integer the format holds and not a float4 of it --
// an integer target reads a float output as an unconverted bit pattern.
uint IconsPS(IconVSOutput input) : SV_Target0
{
	float4 icon = BaseColorMap.Sample(BaseColorSampler, input.UV);
	// Section 6.12.1: an icon is pickable only where it is drawn, and the test is the
	// 0.5 of section 6.12.4 rather than a material's cutoff -- an icon has no material.
	clip(icon.a - 0.5);
	return input.PickId;
}
#else
float4 IconsPS(IconVSOutput input) : SV_Target0
{
	float4 icon = BaseColorMap.Sample(BaseColorSampler, input.UV);
	// The same 0.5 as the ID permutation: the icon's shape is decided here and not by
	// the blend, so its transparent corners leave the frame untouched.
	clip(icon.a - 0.5);

	// The visible draw has no depth attachment of its own: the frame's depth is at the
	// internal resolution and Output is not, so the test is the shader's, and the
	// fragment goes where the scene is in front of it (reversed Z: bigger is closer).
	// The sample is the fragment's own screen position and not the icon's UV: NVRHI
	// flips every viewport, so NDC y = +1 is the first row of the depth texture too.
	float2 ndc = input.Position.xy / input.Position.w;
	float2 screenUV = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
	if (Depth.Sample(PointClamp, screenUV) > input.Depth + 1e-5)
	{
		discard;
	}
	return float4(icon.rgb * input.Colour.rgb, icon.a);
}
#endif