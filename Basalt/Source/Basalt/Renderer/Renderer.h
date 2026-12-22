// The Renderer static facade, docs/design/06-Renderer.md section 6.1.7.
//
// The renderer's global, device-lifetime state: the sampler cache, the shader
// library, the pipeline cache and the built-in GPU textures. One per
// GraphicsDevice, created by Application after the device and released before
// it (section 6.1.7), because a pipeline or a sampler belongs to the device
// that made it and outlives every SceneRenderer.
//
// Per-frame and per-view state is not here: frame textures and the command list
// belong to a SceneRenderer (section 6.14.3), and there may be several.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Renderer/DebugRenderer.h"
#include "Basalt/Renderer/MaterialRenderData.h"
#include "Basalt/Renderer/OverlayRenderer.h"
#include "Basalt/Renderer/PipelineCache.h"

#include <nvrhi/nvrhi.h>

#include <memory>
#include <span>

namespace Basalt
{
	class AssetManagerBase;
	class GraphicsDevice;
	class Material;
	class ShaderLibrary;
	class Texture2D;
	class VirtualFileSystem;

	// The substitutes section 6.3.6 binds when a set-0 resource does not exist
	// this frame: a 1x1 texture of the right dimension and format, or a
	// zero-length buffer. Every SceneRenderer binds them into its set 0, so
	// they are device-lifetime rather than frame-lifetime, and the facade owns
	// them for the same reason it owns the built-in textures.
	struct DummyResources
	{
		// t0..t2 and t11 are structured buffers of lights, cluster counts and
		// indices, and of the four exposure entries.
		nvrhi::BufferHandle Lights;
		nvrhi::BufferHandle ClusterLightCounts;
		nvrhi::BufferHandle ClusterLightIndices;
		nvrhi::BufferHandle ExposureBuffer;
		// t4 CascadeShadowMap (a 4-layer D32 array), t5 SpotShadowAtlas, t6
		// PointShadowCubes (a 4-cube D32 array), t7 SkyPrefiltered, t8 BrdfLut,
		// t9 AmbientOcclusion, t10 SkyRadiance and t12 BloomChain[0].
		nvrhi::TextureHandle CascadeShadowMap;
		nvrhi::TextureHandle SpotShadowAtlas;
		nvrhi::TextureHandle PointShadowCubes;
		nvrhi::TextureHandle SkyPrefiltered;
		nvrhi::TextureHandle BrdfLut;
		nvrhi::TextureHandle AmbientOcclusion;
		nvrhi::TextureHandle SkyRadiance;
		nvrhi::TextureHandle BloomChain;
	};

	// The four built-in textures of 04-AssetSystem.md section 4.9. They are the
	// fallbacks of section 6.3.6 set 1 and the error maps of section 4.8.
	enum class BuiltInTexture : uint32_t
	{
		White = 0,
		Black = 1,
		FlatNormal = 2,
		Checker = 3,
		Count = 4
	};

	class Renderer
	{
	public:
		Renderer(const Renderer&) = delete;
		Renderer& operator=(const Renderer&) = delete;

		// Section 6.1.7 step 2, in order: the sampler cache, the shader library,
		// the pipeline cache and the built-in GPU textures.
		//
		// NOTE (M5.5): the ErrorMaterial pipeline of step 6 is created by the
		// first pass that draws with the error material.
		//
		// Fails when a core shader blob is missing: section 6.16 makes that
		// fatal, so there is no point rendering a frame.
		// It takes the file system because the shader blobs are read through
		// the VFS (engine://Shaders/...) and mounting is the layer's job, not
		// the facade's.
		// NOTE (spec divergence): section 6.1.7 declares this with the device
		// alone; the shader library cannot read a blob without a VFS.
		static Result<void> Initialize(GraphicsDevice& device, VirtualFileSystem& fileSystem);
		static void Shutdown();

		[[nodiscard]] static bool IsInitialized();

		// Null before Initialize and after Shutdown.
		[[nodiscard]] static ShaderLibrary* GetShaderLibrary();
		[[nodiscard]] static PipelineCache* GetPipelineCache();
		[[nodiscard]] static SamplerCache* GetSamplerCache();

		// Non-owning, and null when there is no device.
		[[nodiscard]] static const Texture2D* GetBuiltInTexture(BuiltInTexture which);

		// Non-owning, and all null when there is no device.
		[[nodiscard]] static const DummyResources& GetDummyResources();

		// The BRDF / DFG lookup table of section 6.7.6, generated once in
		// Initialize: Size x Size RGBA16_FLOAT, `.rg` used, a permanent shader
		// resource. Null before Initialize and after Shutdown; section 6.3.6's
		// substitute (GetDummyResources().BrdfLut) is what a frame binds until it
		// exists, which is never in a running engine.
		[[nodiscard]] static nvrhi::TextureHandle GetBrdfLut();

		// The four set-0 samplers s0..s3 of section 6.3.6, in register order:
		// LinearClamp, LinearWrap, PointClamp and ShadowCompare. Null before
		// Initialize.
		[[nodiscard]] static std::span<const nvrhi::SamplerHandle> GetViewSamplers();

		// The layouts every pass binds, created once for the device's lifetime
		// (section 6.14.3). A pipeline key holds these handles, so two passes that
		// share a shader must share the layout or never hit the cache.
		//
		// Set 0 is the ViewSet and set 1 the MaterialSet of section 6.3.6.
		// PositionOnly and Full are the two input layouts of section 6.4.1.
		[[nodiscard]] static nvrhi::BindingLayoutHandle GetViewSetLayout();
		[[nodiscard]] static nvrhi::BindingLayoutHandle GetMaterialSetLayout();
		// Pass 3's layout, the union of the two cluster dispatches'
		// declarations (06-Renderer.md section 6.6.4).
		[[nodiscard]] static nvrhi::BindingLayoutHandle GetClusterLayout();
		// Pass 4's two layouts (06-Renderer.md section 6.9): one per shader file,
		// and neither binds anything of set 0. GTAO.hlsl holds the depth prefilter
		// and writes a pyramid level; GTAOResolve.hlsl holds the search, the denoise
		// and the upsample and writes an AO image.
		[[nodiscard]] static nvrhi::BindingLayoutHandle GetGtaoPrefilterLayout();
		[[nodiscard]] static nvrhi::BindingLayoutHandle GetGtaoLayout();
		// Pass 9's two layouts (06-Renderer.md section 6.10.2): the downsample has
		// one source, the upsample two.
		[[nodiscard]] static nvrhi::BindingLayoutHandle GetBloomDownsampleLayout();
		[[nodiscard]] static nvrhi::BindingLayoutHandle GetBloomUpsampleLayout();
		// Pass 10's two layouts (06-Renderer.md section 6.10.3): the histogram reads
		// the scene and writes the histogram, the adaptation reads and writes both.
		[[nodiscard]] static nvrhi::BindingLayoutHandle GetExposureHistogramLayout();
		[[nodiscard]] static nvrhi::BindingLayoutHandle GetExposureAdaptLayout();
		// Set 1 of a post pass: its constants at b0 and the texture it reads at t0.
		[[nodiscard]] static nvrhi::BindingLayoutHandle GetPostSetLayout();
		// Pass 14's layout (06-Renderer.md section 6.6.9): Present.hlsl declares one
		// texture and one sampler in set 0 and no constants, so the blit binds a set
		// of its own rather than the view set.
		[[nodiscard]] static nvrhi::BindingLayoutHandle GetPresentLayout();
		[[nodiscard]] static nvrhi::InputLayoutHandle GetPositionOnlyLayout();
		[[nodiscard]] static nvrhi::InputLayoutHandle GetFullLayout();

		// Section 6.5.1: the material's GPU state, built on first use and
		// rebuilt when the material or any bound texture changed version. Null
		// when the data could not be built, which section 6.16 turns into the
		// error material.
		//
		// It takes the asset manager because a material stores its maps as
		// handles, and only a registry resolves a handle to a Texture2D.
		// NOTE (spec divergence): section 6.5.1 declares this without the
		// manager, and cannot be implemented without one.
		// A const material is enough: its GPU state is renderer-owned and
		// mutable (04-AssetSystem.md, Material::GetRenderData), and the scene
		// holds const Material* (06-Renderer.md section 6.4.3).
		// NOTE (spec divergence): section 6.5.1 declares this with the device and
		// the material only. It resolves a material's texture handles, which needs
		// an asset registry, and the caller has one.
		static MaterialRenderData* PrepareMaterial(GraphicsDevice& device, const Material& material, AssetManagerBase& assets);

		// The debug renderer of the frame's scene renderer (06-Renderer.md section
		// 6.6.8 and 09-Scripting.md section 9.6.17). The Lua `Debug` module draws
		// through it, but the module lives in Scripting and the renderer it draws on
		// is owned by a view layer, so the layer that creates a SceneRenderer
		// registers its debug renderer here and the module reaches it without the
		// engine depending on the view. Non-owning; null when no scene renderer is
		// registered, and every `Debug.Draw*` is then a no-op.
		static void SetDebugRenderer(DebugRenderer* debug);
		[[nodiscard]] static DebugRenderer* GetDebugRenderer();

		// The overlay renderer of the frame's scene renderer (06-Renderer.md section
		// 6.13.3 and 09-Scripting.md section 9.6.16), for exactly the reason the debug
		// renderer above is here: the Lua `UI` module draws through it, the module
		// lives in Scripting and the overlay belongs to a view layer. Non-owning; null
		// when no scene renderer is registered, and every `UI.Draw*` is then a no-op.
		static void SetOverlayRenderer(OverlayRenderer* overlay);
		[[nodiscard]] static OverlayRenderer* GetOverlayRenderer();

	private:
		struct Impl;
		static std::unique_ptr<Impl> s_Impl;
	};
} // namespace Basalt
