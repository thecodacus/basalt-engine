// Equirectangular HDRI to cubemap, docs/design/06-Renderer.md section 6.7.2.
// NOTE (M6.2): the conversion arrives here; the entry point is fixed above the
// stub. Section 6.7.2 step 2 has the dispatch write the radiance cube's faces
// directly, with `SV_DispatchThreadID.z` as the face, and nvrhi's Vulkan backend
// cannot express that: a cube texture only ever gets `VK_IMAGE_VIEW_TYPE_CUBE`
// views (vulkan-texture.cpp `textureDimensionToImageViewType`), created without
// `VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT`, so there is no single-face
// `RWTexture2D` to bind as a UAV. The ways out, all of which change what §6.2 and
// §6.7.2 say and so update 06-Renderer.md in the same commit:
//   - compute into a `RWTexture2DArray<float4>` whose six layers are the faces,
//     then copy each layer into the cube; `vkCmdCopyImage` from a 2D array to a
//     cube has to be checked against the copy rules of the Vulkan spec first;
//   - keep the radiance cube a `Texture2DArray` end to end and have the IBL and
//     skybox shaders derive the face from the direction, which the blob order of
//     04-AssetSystem.md §4.6.2 (+X, -X, +Y, -Y, +Z, -Z) already implies.

cbuffer EquirectToCubeConstants : register(b0, space0)
{
	float4 EquirectToCubeParams;
};

RWStructuredBuffer<float> EquirectToCubeOutput : register(u0, space0);

[numthreads(8, 8, 1)]
void EquirectToCubeCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	EquirectToCubeOutput[dispatchThreadId.x + dispatchThreadId.y * 64u] = EquirectToCubeParams.x;
}
