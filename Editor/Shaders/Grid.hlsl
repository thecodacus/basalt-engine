// Editor viewport grid, docs/design/06-Renderer.md section 6.12.4.
// NOTE (M9): the infinite ground-plane grid arrives with the editor. This
// fullscreen stub reads screen-space UV so it pairs with the shared
// fullscreen triangle (06-Renderer.md section 6.1.3); the real grid
// unprojects ViewConstants to the ground plane and draws the 1 m / 10 m
// grids of section 6.12.4.

#include "Common/Bindings.hlsli"

struct GridPSInput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
};

float4 GridPS(GridPSInput input) : SV_Target0
{
	// NOTE (M9): placeholder screen-space grid. The ground-plane grid of
	// 06-Renderer.md section 6.12.4 (unprojection, plane intersection,
	// scene-depth test, dual-scale lines, axis colours, distance fade)
	// arrives with the editor.
	float2 coord = input.UV * 40.0;
	float2 grid = abs(frac(coord - 0.5) - 0.5);
	float gridLine = min(grid.x, grid.y);
	float mask = 1.0 - smoothstep(0.0, 0.05, gridLine);
	return float4(lerp(float3(0.15, 0.15, 0.15), float3(0.4, 0.4, 0.4), mask), 1.0);
}