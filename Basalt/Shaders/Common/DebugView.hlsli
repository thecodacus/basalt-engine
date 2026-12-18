// The values of ViewConstants::DebugView (06-Renderer.md section 6.17), which the
// forward pass and the tonemap pass both branch on. The C++ mirror is
// Basalt::DebugViewMode in Scene/RenderScene.h and the two agree by value; the
// tonemap reads the same number out of its own constant buffer.
//
// A separate header rather than a line of Common/ShaderInterop.hlsli because the
// post chain does not include that one: it declares the whole view constant buffer,
// which a post pass has no use for.

#define DebugViewLit              0u
#define DebugViewNormals          1u
#define DebugViewAmbientOcclusion 2u
#define DebugViewShadowCascades   3u
#define DebugViewOverdraw         4u
#define DebugViewWireframe        5u
