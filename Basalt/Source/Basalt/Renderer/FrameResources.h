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

		// NOTE (M8.1): AmbientOcclusion, AODepthMips, AORaw, AOPing.
		// NOTE (M8.2): BloomChain.
		// NOTE (M9.1): EntityId, R32_UINT at the internal size, when enabled.

	private:
		// Creates one row of the section 6.14.2 table and keeps it alive until
		// Release.
		[[nodiscard]] nvrhi::ITexture* CreateTexture(nvrhi::IDevice* gpu, const char* textureName, nvrhi::Format format, uint32_t width,
			uint32_t height, uint32_t layers, bool isRenderTarget);

		nvrhi::TextureHandle m_Depth;
		nvrhi::TextureHandle m_Normals;
		nvrhi::TextureHandle m_SceneColor;
		nvrhi::TextureHandle m_Ldr;
		nvrhi::TextureHandle m_Output;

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
		FrameQuality m_Quality = FrameQuality::Medium;
		bool m_EnableEntityIdPass = false;
	};
} // namespace Basalt
