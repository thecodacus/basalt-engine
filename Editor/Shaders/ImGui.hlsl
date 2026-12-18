// ImGui's draw pass, docs/design/10-Editor.md section 10.1.5.
//
// ImGui gives the vertices in pixels of the window's coordinate space, with
// DisplayPos already subtracted, and the backend turns them into clip space
// with two push constants instead of a matrix: Scale and Translate. That keeps
// the vertex shader free of a uniform buffer, which matters because ImGui's
// own state is reset between draw lists and a bound cbuffer would have to be
// re-bound with every one.
//
// The semantic names and their order are the input layout's (section 10.1.5):
// nvrhi's Vulkan backend numbers the SPIR-V locations by the order
// createInputLayout lists them.
//
// Colours are sRGB values and the target is an UNORM swapchain (06 section
// 6.10), so the pixel shader multiplies and converts nothing.

struct ImGuiVSInput
{
	float2 Position : POSITION; // pixels, relative to DisplayPos
	float2 UV : TEXCOORD0;
	float4 Color : COLOR0; // RGBA8_UNORM, decoded by the input layout
};

struct ImGuiVSOutput
{
	float4 Position : SV_Position;
	float2 UV : TEXCOORD0;
	float4 Color : COLOR0;
};

struct ImGuiPushConstants
{
	float2 Scale;     // 0: (2 / DisplaySize.x, -2 / DisplaySize.y)
	float2 Translate; // 8: (-1 - DisplayPos.x * Scale.x, 1 + DisplayPos.y * Scale.y)
};

[[vk::push_constant]] ImGuiPushConstants g_ImGui;

// The font atlas and any engine texture shown with ImGui::Image are bound at
// set 0, register t0, with the backend's linear clamp-to-edge sampler at s0.
Texture2D g_Atlas : register(t0);
SamplerState g_LinearClamp : register(s0);

ImGuiVSOutput ImGuiVS(ImGuiVSInput input)
{
	ImGuiVSOutput output;
	const float2 clip = input.Position * g_ImGui.Scale + g_ImGui.Translate;
	output.Position = float4(clip, 0.0, 1.0);
	output.UV = input.UV;
	output.Color = input.Color;
	return output;
}

float4 ImGuiPS(ImGuiVSOutput input) : SV_Target0
{
	return input.Color * g_Atlas.Sample(g_LinearClamp, input.UV);
}
