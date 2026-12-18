// Viewport grid, docs/design/06-Renderer.md section 6.12.4.
//
// Pass 12h, drawn over Output after the frame's post chain. Every pixel unprojects
// itself to the ground plane y = 0, is depth-tested against the scene, and is then
// coloured by the 1 m / 10 m grid under it -- the fwidth grid of Golus 2022, which is
// what keeps the lines a pixel wide at every distance instead of aliasing into a
// moire as the camera pulls back.
//
// The depth test is what makes the grid a *floor* rather than a film over the frame:
// anything the camera sees in front of the plane hides the lines behind it.

#include "Common/Fullscreen.hlsli"
#include "Common/ShaderInterop.hlsli"

// Set 0 of section 6.3.6, bound as the view set: the frame's view constants, and the
// point-filtered clamp sampler at s2, which is what step 3's depth read needs. A
// filtered depth would smear the grid's occlusion edge over a pixel.
cbuffer ViewConstantsBuffer : register(b0, space0)
{
	ViewConstants View;
};

SamplerState PointClamp : register(s2, space0);

// The frame's depth buffer, at the internal resolution. D32 read as a plain texture,
// the way the AO passes read it (section 6.9.1).
Texture2D<float> Depth : register(t0, space1);

// Section 6.12.4 step 4's two grids, and step 5's colours, all in sRGB because Output
// is sRGB-encoded and the blend is SrcAlpha / OneMinusSrcAlpha.
static const float NearCell = 1.0;
static const float FarCell = 10.0;
static const float NearAlphaMax = 0.35;
static const float FarAlphaMax = 0.6;
static const float3 NeutralColour = float3(0.5, 0.5, 0.5);
static const float3 XAxisColour = float3(0.9, 0.2, 0.2);
static const float3 ZAxisColour = float3(0.2, 0.4, 0.9);

float4 GridPS(FullscreenVSOutput input) : SV_Target0
{
	// NDC is Y-up while UV runs from the top-left (section 6.1.1), so this is the one
	// flip the pass needs.
	float2 ndc = input.UV * 2.0 - 1.0;
	ndc.y = -ndc.y;

	// Step 1. With a reversed-Z projection the near plane is at clip w = 1 and the far
	// plane at w = 0, so each is divided by its own w rather than shared.
	// The vector on the left: the engine's matrices reach HLSL transposed, which is
	// what every other unprojection in the engine does (Skybox.hlsl's far corner).
	float4 nearPoint = mul(float4(ndc, 1.0, 1.0), View.InverseViewProjection);
	float4 farPoint = mul(float4(ndc, 0.0, 1.0), View.InverseViewProjection);
	nearPoint /= nearPoint.w;
	farPoint /= farPoint.w;

	// Step 2. Rays that miss the plane -- anything at or above the horizon, and
	// everything behind the camera -- draw nothing at all.
	const float denominator = farPoint.y - nearPoint.y;
	if (abs(denominator) < 1e-7)
	{
		discard;
	}
	const float t = -nearPoint.y / denominator;
	if (t < 0.0 || t > 1.0)
	{
		discard;
	}
	const float3 groundPoint = lerp(nearPoint.xyz, farPoint.xyz, t);

	// Step 3. Reversed-Z: a larger stored depth is nearer the camera, so the scene is
	// in front when it is larger than the grid's own depth.
	const float4 clip = mul(float4(groundPoint, 1.0), View.ViewProjection);
	const float gridDepth = clip.z / clip.w;
	if (Depth.Sample(PointClamp, input.UV) > gridDepth + 1e-6)
	{
		discard;
	}

	// Step 4. `fwidth` of the cell coordinate is the cell's width in pixels, which is
	// what turns "how far from a line" into a coverage in pixels. A zero width would
	// mean the coordinate is constant across the quad -- the plane seen edge-on -- and
	// the epsilon keeps that from dividing by zero.
	const float2 nearWidth = fwidth(groundPoint.xz / NearCell);
	const float2 nearCoord = abs(frac(groundPoint.xz / NearCell - 0.5) - 0.5) / max(nearWidth, 1e-7);
	float alpha = (1.0 - min(min(nearCoord.x, nearCoord.y), 1.0)) * NearAlphaMax;

	const float2 farWidth = fwidth(groundPoint.xz / FarCell);
	const float2 farCoord = abs(frac(groundPoint.xz / FarCell - 0.5) - 0.5) / max(farWidth, 1e-7);
	alpha = max(alpha, (1.0 - min(min(farCoord.x, farCoord.y), 1.0)) * FarAlphaMax);

	if (alpha <= 0.0)
	{
		discard;
	}

	// Step 5. The two axes are coloured where the 1 m grid's own width covers them,
	// which is the band of that grid's line at the axis: no wider, so an axis is a
	// coloured line and nothing else.
	float3 colour = NeutralColour;
	if (abs(groundPoint.z) < nearWidth.y)
	{
		colour = XAxisColour;
	}
	if (abs(groundPoint.x) < nearWidth.x)
	{
		colour = ZAxisColour;
	}

	// Step 6. The fade is measured from the camera's own XZ position and its range
	// follows the camera's height, so a camera on the ground keeps a short horizon and
	// one high above sees the whole plane.
	const float fadeDistance = clamp(View.CameraPosition.y * 50.0, 50.0, 2000.0);
	const float distanceToCamera = length(groundPoint.xz - View.CameraPosition.xz);
	alpha *= 1.0 - smoothstep(0.6 * fadeDistance, fadeDistance, distanceToCamera);

	return float4(colour, saturate(alpha));
}