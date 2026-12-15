// The fullscreen triangle vertex shader, docs/design/06-Renderer.md section
// 6.3.8. Emits one triangle covering the viewport. UV runs 0..1 with the
// origin at the top-left. NVRHI's Vulkan backend uses a negative viewport
// height, which normalizes Vulkan's Y-down NDC to the Y-up convention: NDC
// y = +1 is the top row (sections 6.1.1, 6.1.3). The classic form below maps
// UV (0, 0) to NDC (-1, +1) = the top-left pixel, so the texture's first row
// lands on the first window row with no Y flip anywhere.

struct FullscreenVSOutput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
};

FullscreenVSOutput FullscreenVS(uint vertexId : SV_VertexID)
{
	FullscreenVSOutput output;
	float2 uv = float2(float((vertexId << 1u) & 2u), float(vertexId & 2u));
	output.UV = uv;
	output.Position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
	return output;
}
