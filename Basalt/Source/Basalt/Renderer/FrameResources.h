// FrameResources, docs/design/06-Renderer.md section 6.14.2.
//
// The screen-size textures one SceneRenderer renders into, created for a given
// (internal size, output size, quality, EntityId flag) and dropped wholesale
// when any of those changes. There is no transient aliasing in 1.0: every
// target is allocated for real, because NVRHI already inserts the barriers a
// frame graph would otherwise be needed for.
//
// M5.3 owns Depth and Normals, the two the prepass writes, M5.5 adds
// SceneColor and M5.7 adds Ldr and Output, the two the post chain writes. The
// rest are listed in section 6.14.2 and land with the milestone that first
// reads them; each has a NOTE where it belongs.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <string>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;

	// Section 6.11's RenderSettings::Quality, whose type is the project settings
	// Rendering section. Until M9.8 lands that section, the quality is a value on
	// the specification rather than something a renderer reads from settings.
	// NOTE (M9.8): RenderSettings replaces this enum as the source.
	enum class FrameQuality : uint8_t
	{
		Low,
		Medium,
		High,
		Ultra
	};

	// The rows of section 6.10.6's preset table the shadow passes read. M7.6 brings
	// the golden that shows the differences between them.
	// NOTE (M7.6): the remaining rows.
	struct ShadowPreset
	{
		uint32_t CascadeResolution = 2048;
		// Section 6.8.3's C is min(CascadeCount, this).
		uint32_t CascadeCap = 4;
		// Section 6.10.6's PCSS sample counts, and the SHADOW_QUALITY axis that
		// selects them: 0 is the 3x3 PCF of 6.8.4, 1 is PCSS.
		uint32_t ShadowQuality = 1;
		uint32_t BlockerSampleCount = 16;
		uint32_t FilterSampleCount = 16;
		// Section 6.8.1's spot shadow atlas: the edge length, and how many of the
		// frame's shadow-casting spots section 6.8.6 shadows. The atlas is shared and
		// the quadtree of 6.8.6 divides it, so the cap is what stops a scene with
		// forty spot lights from asking for forty tiles.
		uint32_t SpotAtlasResolution = 2048;
		uint32_t SpotShadowCap = 8;
		// Section 6.8.7's point cubes: the edge of one face, and how many point
		// lights the frame shadows. A cube costs six faces of this resolution, so
		// the cap is what keeps a room full of lamps from costing more depth than
		// the cascades do.
		uint32_t PointResolution = 512;
		uint32_t PointShadowCap = 2;
	};

	// Section 6.10.6's table, as a function of the quality the frame resources were
	// built at.
	[[nodiscard]] constexpr ShadowPreset GetShadowPreset(FrameQuality quality)
	{
		switch (quality)
		{
			case FrameQuality::Low:
				// Section 6.10.6 gives the low preset no PCSS counts: it runs the
				// 3x3 PCF instead, and the two counts below are never read.
				return { .CascadeResolution = 1024,
					.CascadeCap = 2,
					.ShadowQuality = 0,
					.SpotAtlasResolution = 1024,
					.SpotShadowCap = 4,
					.PointResolution = 256,
					.PointShadowCap = 1 };
			case FrameQuality::Medium:
				return { .CascadeResolution = 2048,
					.CascadeCap = 4,
					.ShadowQuality = 1,
					.BlockerSampleCount = 16,
					.FilterSampleCount = 16,
					.SpotAtlasResolution = 2048,
					.SpotShadowCap = 8,
					.PointResolution = 512,
					.PointShadowCap = 2 };
			case FrameQuality::High:
				return { .CascadeResolution = 2048,
					.CascadeCap = 4,
					.ShadowQuality = 1,
					.BlockerSampleCount = 16,
					.FilterSampleCount = 32,
					.SpotAtlasResolution = 4096,
					.SpotShadowCap = 16,
					.PointResolution = 512,
					.PointShadowCap = 4 };
			case FrameQuality::Ultra:
				return { .CascadeResolution = 4096,
					.CascadeCap = 4,
					.ShadowQuality = 1,
					.BlockerSampleCount = 32,
					.FilterSampleCount = 48,
					.SpotAtlasResolution = 4096,
					.SpotShadowCap = 16,
					.PointResolution = 1024,
					.PointShadowCap = 4 };
		}
		return { .CascadeResolution = 2048, .CascadeCap = 4, .ShadowQuality = 1 };
	}

	// Section 6.8.1: four layers whatever the cascade count, because the count is a
	// per-frame property of the light and the resource is a per-renderer one.
	constexpr uint32_t CascadeShadowLayerCount = 4;

	// Section 6.8.1: six faces per cube and four cubes, 24 layers, whatever the frame
	// shadows. Section 6.8.7 numbers them cube * 6 + face.
	constexpr uint32_t PointShadowCubeCount = 4;
	constexpr uint32_t PointShadowFaceCount = 6;
	constexpr uint32_t PointShadowLayerCount = PointShadowCubeCount * PointShadowFaceCount;

	struct FrameResourcesSpecification
	{
		// The prefix of every debug name: "<SceneRenderer name>/<texture name>".
		std::string DebugName = "SceneRenderer";
		uint32_t InternalWidth = 64;
		uint32_t InternalHeight = 64;
		uint32_t OutputWidth = 1280;
		uint32_t OutputHeight = 720;
		FrameQuality Quality = FrameQuality::Medium;
		bool EnableEntityIdPass = false;
	};

	class FrameResources
	{
	public:
		FrameResources() = default;
		FrameResources(const FrameResources&) = delete;
		FrameResources& operator=(const FrameResources&) = delete;
		~FrameResources();

		// Builds every texture in the table. Returns an error when a creation
		// fails, which is the "frame resource creation fails" row of section
		// 6.16: the caller halves RenderScale and retries.
		[[nodiscard]] Result<void> Create(GraphicsDevice& device, const FrameResourcesSpecification& specification);

		// Drops every texture. NVRHI keeps them alive until the in-flight command
		// lists that use them finish (section 6.14.2), so a resize needs no
		// WaitIdle.
		void Release();

		// True once Create has succeeded. A FrameResources that was never
		// created, or whose creation failed, has null handles and is safe to
		// read.
		[[nodiscard]] bool IsValid() const { return m_IsValid; }

		// The four values Create was called with, and the test SceneRenderer::Render
		// compares against to decide whether to recreate.
		[[nodiscard]] uint32_t GetInternalWidth() const { return m_InternalWidth; }
		[[nodiscard]] uint32_t GetInternalHeight() const { return m_InternalHeight; }
		[[nodiscard]] uint32_t GetOutputWidth() const { return m_OutputWidth; }
		[[nodiscard]] uint32_t GetOutputHeight() const { return m_OutputHeight; }
		[[nodiscard]] FrameQuality GetQuality() const { return m_Quality; }
		[[nodiscard]] bool IsEntityIdPassEnabled() const { return m_EnableEntityIdPass; }

		// D32_FLOAT, internal size, render target and shader resource. Every
		// texture in the table of section 6.14.2 is both; NVRHI binds an
		// nvrhi::ITexture directly and keeps the views its backends need.
		[[nodiscard]] nvrhi::ITexture* GetDepth() const { return m_Depth; }

		// RG16_SNORM, internal size: the octahedral-encoded view-space normal
		// (section 6.6.3).
		[[nodiscard]] nvrhi::ITexture* GetNormals() const { return m_Normals; }

		// RGBA16_FLOAT, internal size: the linear HDR colour the opaque and the
		// transparent passes draw into and every later pass reads (6.6.1).
		[[nodiscard]] nvrhi::ITexture* GetSceneColor() const { return m_SceneColor; }

		// RGBA8_UNORM, internal size: the tonemap pass output, sRGB-encoded with
		// the luma in alpha (section 6.6.1 pass 11).
		[[nodiscard]] nvrhi::ITexture* GetLdr() const { return m_Ldr; }

		// RGBA8_UNORM, output size: the final image, what the runtime blits to the
		// swapchain and what a screenshot copies (sections 6.6.1 pass 12, 6.10.7).
		[[nodiscard]] nvrhi::ITexture* GetOutput() const { return m_Output; }

		// D32_FLOAT, CascadeResolution square, four layers (section 6.8.1): the
		// directional light's cascades, one per layer. Layer i holds cascade i's
		// depth from the light, written by the shadow pass of 6.6.1 pass 1 and read
		// by section 6.8.5's lookup. The edge length is the preset's, not the internal
		// resolution's: a shadow map is sized by how much detail the light needs, and
		// it does not resize when the window does.
		[[nodiscard]] nvrhi::ITexture* GetCascadeShadowMap() const { return m_CascadeShadowMap; }

		// The edge length GetCascadeShadowMap was created with, which is section
		// 6.10.6's CascadeResolution for this frame's quality.
		[[nodiscard]] uint32_t GetCascadeResolution() const { return m_CascadeResolution; }

		// D32_FLOAT, SpotAtlasResolution square (section 6.8.1): the spot lights'
		// shadow maps, cut into tiles by the quadtree of section 6.8.6. One texture
		// rather than one per light because a scene's spot lights are individually
		// small and numerous, and a texture per light would cost a descriptor and a
		// barrier each.
		[[nodiscard]] nvrhi::ITexture* GetSpotShadowAtlas() const { return m_SpotShadowAtlas; }

		// The edge length GetSpotShadowAtlas was created with, which is section
		// 6.10.6's SpotAtlasResolution for this frame's quality.
		[[nodiscard]] uint32_t GetSpotAtlasResolution() const { return m_SpotAtlasResolution; }

		// D32_FLOAT, PointResolution square, six faces per cube and four cubes (section
		// 6.8.1): the point lights' shadow maps. Layer cube * 6 + face, which is the
		// order section 6.8.7 writes them in and the order the sampler addresses a
		// TextureCubeArray in.
		[[nodiscard]] nvrhi::ITexture* GetPointShadowCubes() const { return m_PointShadowCubes; }

		// The edge of one face of GetPointShadowCubes, section 6.10.6's Point cube
		// face resolution for this frame's quality.
		[[nodiscard]] uint32_t GetPointResolution() const { return m_PointResolution; }

		// NOTE (M8.1): AmbientOcclusion, AODepthMips, AORaw, AOPing.
		// NOTE (M8.2): BloomChain.
		// NOTE (M9.1): EntityId, R32_UINT at the internal size, when enabled.

	private:
		// Creates one row of the section 6.14.2 table and keeps it alive until
		// Release.
		[[nodiscard]] nvrhi::ITexture* CreateTexture(nvrhi::IDevice* gpu, const char* textureName, nvrhi::Format format, uint32_t width,
			uint32_t height, uint32_t layers, bool isRenderTarget);

		// The same for section 6.8.1's cube array: `cubes` cubes of six faces each.
		[[nodiscard]] nvrhi::ITexture* CreateCubeArrayTexture(
			nvrhi::IDevice* gpu, const char* textureName, nvrhi::Format format, uint32_t edge, uint32_t cubes, bool isRenderTarget);

		nvrhi::TextureHandle m_Depth;
		nvrhi::TextureHandle m_Normals;
		nvrhi::TextureHandle m_SceneColor;
		nvrhi::TextureHandle m_Ldr;
		nvrhi::TextureHandle m_Output;
		nvrhi::TextureHandle m_CascadeShadowMap;
		nvrhi::TextureHandle m_SpotShadowAtlas;
		nvrhi::TextureHandle m_PointShadowCubes;

		// The refcounted handles, so a resize cannot drop a texture that an
		// in-flight command list still reads.
		std::vector<nvrhi::TextureHandle> m_Textures;
		std::string m_DebugName = "SceneRenderer";

		nvrhi::IDevice* m_Device = nullptr;
		bool m_IsValid = false;
		uint32_t m_InternalWidth = 0;
		uint32_t m_InternalHeight = 0;
		uint32_t m_OutputWidth = 0;
		uint32_t m_OutputHeight = 0;
		uint32_t m_CascadeResolution = 0;
		uint32_t m_SpotAtlasResolution = 0;
		uint32_t m_PointResolution = 0;
		FrameQuality m_Quality = FrameQuality::Medium;
		bool m_EnableEntityIdPass = false;
	};
} // namespace Basalt
