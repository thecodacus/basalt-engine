// Wireframe overlay tint, docs/design/06-Renderer.md section 6.17.
// NOTE (M5): drawn through the wireframe render state; constant colour.

float4 WireframePS() : SV_Target0
{
	return float4(1.0, 1.0, 0.0, 1.0);
}