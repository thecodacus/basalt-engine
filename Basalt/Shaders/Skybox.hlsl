// Skybox, docs/design/06-Renderer.md section 6.6.6.
//
// Drawn with the shared fullscreen triangle of Common/Fullscreen.hlsli -- there
// is no skybox-specific vertex stage. The triangle sits at NDC z = 0, which is
// the far plane in this engine's reversed-Z (section 6.1.3), and the depth test
// is GreaterOrEqual with no depth write, so the sky covers exactly the pixels the
// prepass left at the clear value 0 and nothing in front of them.

#include "Common/Bindings.hlsli"
#include "Common/Fullscreen.hlsli"
#include "Common/Math.hlsli"

float4 SkyboxPS(FullscreenVSOutput input) : SV_Target0
{
	float3 direction;
	if ((View.Flags & ViewFlagOrthographic) != 0u)
	{
		// Section 6.6.6: an orthographic camera has no view-ray cone, so every
		// pixel looks the same way and the sky is one uniform colour. That is the
		// documented behaviour, not a fallback. The camera's axes are the columns of
		// the inverse view matrix, and HLSL row r of a cbuffer float4x4 is glm
		// column r, so the camera's Z axis is _m20.._m22; the engine is right-handed
		// (Projection.h::LookAt is glm::lookAtRH) and looks down -Z.
		direction = -float3(View.InverseView._m20, View.InverseView._m21, View.InverseView._m22);
	}
	else
	{
		// UV runs 0..1 with the origin at the top-left and NDC y grows upward
		// (section 6.3.8), so the V axis flips on the way in.
		const float2 ndc = float2(input.UV.x * 2.0f - 1.0f, 1.0f - input.UV.y * 2.0f);
		const float4 worldFar = mul(float4(ndc, 0.0f, 1.0f), View.InverseViewProjection);
		direction = worldFar.xyz / worldFar.w - View.CameraPosition;
	}

	// Section 6.5.5 step 1: the same rotation every other sky lookup goes
	// through, so the sky and the lighting agree on which way the sun is.
	const float3 rotated = RotateY(normalize(direction), View.SkyRotationCos, View.SkyRotationSin);

	float3 radiance;
	if (View.SkyboxBlur > 0.0f)
	{
		radiance = SkyPrefiltered.SampleLevel(LinearClamp, rotated, View.SkyboxBlur * View.PrefilteredMaxMip).rgb;
	}
	else
	{
		radiance = SkyRadiance.SampleLevel(LinearClamp, rotated, 0.0f).rgb;
	}

	return float4(radiance * View.SkyIntensity, 1.0);
}
