// The fullscreen triangle vertex shader, docs/design/06-Renderer.md section
// 6.3.8. Emits one triangle covering the viewport; UV runs 0..1 with the
// origin at the top-left (Vulkan NDC +Y is down).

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