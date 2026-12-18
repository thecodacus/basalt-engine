// The bindings a fullscreen post pass uses (06-Renderer.md sections 6.3.6 and 6.10).
//
// A post pass is not a material pass: it reads one texture and no material, and it
// samples with the view's own samplers rather than a texture's. Set 1 therefore
// carries the pass's constants at b0 and its input at t0, which is what
// Renderer::GetPostSetLayout describes. The samplers stay in set 0, where
// Common/Bindings.hlsli already declares them, so a post pass includes this file and
// not that one -- two constant buffers cannot share register b0 of set 1.

SamplerState LinearClamp : register(s0, space0);
SamplerState PointClamp : register(s2, space0);

Texture2D<float4> PostInput : register(t0, space1);

// The tonemap's other set-0 input (section 6.10.4 step 3): the four floats of
// section 6.10.3, whose [0] is the exposure multiplier. Every post pass includes
// this file, so the declaration is here and the binding set binds it every frame.
StructuredBuffer<float> ExposureBuffer : register(t11, space0); // 4 entries
