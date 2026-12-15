// Selection outline, docs/design/06-Renderer.md section 6.12.
// NOTE (M9): the outline pass arrives with the editor.

#include "Common/Bindings.hlsli"

struct OutlinePSInput
{
	float4 Position : SV_Position;
};

float4 OutlinePS(OutlinePSInput input) : SV_Target0
{
	return float4(1.0, 0.6, 0.1, 1.0);
}