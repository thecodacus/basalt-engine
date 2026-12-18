#include "Basalt/Renderer/FrameResources.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/GraphicsDevice.h"

#include <nvrhi/nvrhi.h>

#include <format>

namespace Basalt
{
	namespace
	{
		// A render target that is also sampled, which is every texture in the
		// section 6.14.2 table. The initial state is Common, which is what a
		// freshly created image really is (undefined layout, no access); a clear
		// below then records a genuine transition rather than suppressing one.
		nvrhi::TextureDesc MakeTextureDesc(const std::string& debugName, nvrhi::Format format, uint32_t width, uint32_t height,
			uint32_t layers, bool isRenderTarget, bool isUav = false, uint32_t mipLevels = 1)
		{
			nvrhi::TextureDesc description;
			description.width = width;
			description.height = height;
			description.format = format;
			description.arraySize = layers;
			// More than one layer is a Texture2DArray, and the dimension has to say so:
			// a Texture2D whose arraySize is 4 is a validation error rather than an
			// array (nvrhi's own check).
			if (layers > 1)
			{
				description.dimension = nvrhi::TextureDimension::Texture2DArray;
			}
			description.isShaderResource = true;
			description.isRenderTarget = isRenderTarget;
			// The AO chain is written by compute shaders through typed UAVs, and the
			// format of the view has to match the type they declare (section 6.3.9).
			description.isUAV = isUav;
			description.mipLevels = mipLevels;
			// No keepInitialState: these are written and cleared by the passes
			// that own them, and the first command list to touch one declares its
			// prior state (section 6.6.2, 06-Renderer).
			description.debugName = debugName;
			return description;
		}
	} // namespace

	FrameResources::~FrameResources()
	{
		Release();
	}

	void FrameResources::Release()
	{
		// Dropping the handles is the release: NVRHI defers the actual freeing
		// until the in-flight command lists that use them have finished.
		m_Textures.clear();
		m_Depth = nullptr;
		m_Normals = nullptr;
		m_SceneColor = nullptr;
		m_Ldr = nullptr;
		m_Output = nullptr;
		m_EntityId = nullptr;
		m_CascadeShadowMap = nullptr;
		m_CascadeResolution = 0;
		m_SpotShadowAtlas = nullptr;
		m_SpotAtlasResolution = 0;
		m_PointShadowCubes = nullptr;
		m_PointResolution = 0;
		m_AoDepthMips = nullptr;
		m_AoRaw = nullptr;
		m_AoPing = nullptr;
		m_AmbientOcclusion = nullptr;
		m_BloomChain.clear();
		m_BloomLevelCount = 0;
		m_AoWidth = 0;
		m_AoHeight = 0;
		m_Device = nullptr;
		m_IsValid = false;
	}

	Result<void> FrameResources::Create(GraphicsDevice& device, const FrameResourcesSpecification& specification)
	{
		// Every creation failure takes the whole set down: a half-built set has
		// no meaningful "retry with a smaller scale", and section 6.16 asks for
		// the error rather than a degraded frame.
		nvrhi::IDevice* gpu = device.GetDevice();
		if (gpu == nullptr)
		{
			return MakeError(ErrorCode::InvalidState, "no graphics device for the frame resources");
		}

		Release();
		m_Device = gpu;

		m_InternalWidth = specification.InternalWidth;
		m_InternalHeight = specification.InternalHeight;
		m_OutputWidth = specification.OutputWidth;
		m_OutputHeight = specification.OutputHeight;
		m_Quality = specification.Quality;
		m_EnableEntityIdPass = specification.EnableEntityIdPass;
		m_DebugName = specification.DebugName;

		// Depth is cleared to 0.0, the far plane under reversed-Z (section 6.1.1).
		// The clear happens in the render pass, not here, so the depth target is
		// created without an initial clear value.
		m_Depth = CreateTexture(gpu, "Depth", nvrhi::Format::D32, m_InternalWidth, m_InternalHeight, 1, true);
		if (m_Depth == nullptr)
		{
			return MakeError(ErrorCode::DeviceError, "the frame depth target could not be created");
		}

		m_Normals = CreateTexture(gpu, "Normals", nvrhi::Format::RG16_SNORM, m_InternalWidth, m_InternalHeight, 1, true);
		if (m_Normals == nullptr)
		{
			return MakeError(ErrorCode::DeviceError, "the frame normal target could not be created");
		}

		// SceneColor is the linear HDR target of the opaque and transparent
		// passes (6.6.1 pass 5 and 7). It is never cleared: every pixel is covered
		// by the skybox or by geometry, and 6.6.2 lists no clear for it.
		m_SceneColor = CreateTexture(gpu, "SceneColor", nvrhi::Format::RGBA16_FLOAT, m_InternalWidth, m_InternalHeight, 1, true);
		if (m_SceneColor == nullptr)
		{
			return MakeError(ErrorCode::DeviceError, "the frame scene-colour target could not be created");
		}

		// Ldr is the sRGB-encoded target of the tonemap pass (6.6.1 pass 11) at the
		// internal resolution, and Output the final image at the output
		// resolution (pass 12). Both are fully overwritten every frame, so neither
		// is cleared (6.6.2).
		// Ldr is written by the tonemap pass and sampled by the anti-aliasing pass;
		// Output is written by the anti-aliasing pass and sampled by nobody in the
		// engine, the runtime blit reading it from its own command list.
		m_Ldr = CreateTexture(gpu, "Ldr", nvrhi::Format::RGBA8_UNORM, m_InternalWidth, m_InternalHeight, 1, true);
		if (m_Ldr == nullptr)
		{
			return MakeError(ErrorCode::DeviceError, "the frame LDR target could not be created");
		}

		// Output is the last thing written in the frame and is read by the runtime
		// blit, which is a copy out of the command list that owns it.
		m_Output = CreateTexture(gpu, "Output", nvrhi::Format::RGBA8_UNORM, m_OutputWidth, m_OutputHeight, 1, true);
		if (m_Output == nullptr)
		{
			return MakeError(ErrorCode::DeviceError, "the frame output target could not be created");
		}

		// Section 6.12.1's entity ID target. Cleared to 0 at the start of the pass
		// rather than here, and created only when the renderer asked for the pass: a
		// runtime frame never reads it, and 6.14.2 lists it as conditional.
		if (m_EnableEntityIdPass)
		{
			m_EntityId = CreateTexture(gpu, "EntityId", nvrhi::Format::R32_UINT, m_InternalWidth, m_InternalHeight, 1, true);
			if (m_EntityId == nullptr)
			{
				return MakeError(ErrorCode::DeviceError, "the frame entity-id target could not be created");
			}
		}

		// Section 6.8.1's cascade map. Sized by the preset rather than by the window,
		// so it survives a resize untouched: EnsureFrameResources only rebuilds when
		// the internal resolution changed, and a shadow map's edge length has nothing
		// to do with either of those. Four layers whether or not the light asks for
		// four cascades, because the count is the light's and the resource is the
		// renderer's.
		const ShadowPreset shadow = GetShadowPreset(m_Quality);
		m_CascadeResolution = shadow.CascadeResolution;
		m_CascadeShadowMap = CreateTexture(
			gpu, "CascadeShadowMap", nvrhi::Format::D32, m_CascadeResolution, m_CascadeResolution, CascadeShadowLayerCount, true);
		if (m_CascadeShadowMap == nullptr)
		{
			return MakeError(ErrorCode::DeviceError, "the cascade shadow map could not be created");
		}

		// Section 6.8.1's spot atlas. Like the cascade map it is sized by the preset
		// and not by the window. One 2D texture rather than an array: section 6.8.6
		// cuts it into tiles of three sizes and a light takes one tile, so the tiles
		// live side by side in one image and the shader offsets into it.
		m_SpotAtlasResolution = shadow.SpotAtlasResolution;
		m_SpotShadowAtlas =
			CreateTexture(gpu, "SpotShadowAtlas", nvrhi::Format::D32, m_SpotAtlasResolution, m_SpotAtlasResolution, 1, true);
		if (m_SpotShadowAtlas == nullptr)
		{
			return MakeError(ErrorCode::DeviceError, "the spot shadow atlas could not be created");
		}

		// Section 6.8.1's point cubes: four cubes of six faces. A cube array rather
		// than an array of 2D layers because section 6.8.7 step 6 samples it with a
		// direction and a cube index, which is what a TextureCubeArray takes; the
		// write side addresses the same 24 layers one at a time.
		m_PointResolution = shadow.PointResolution;
		m_PointShadowCubes =
			CreateCubeArrayTexture(gpu, "PointShadowCubes", nvrhi::Format::D32, m_PointResolution, PointShadowCubeCount, true);
		if (m_PointShadowCubes == nullptr)
		{
			return MakeError(ErrorCode::DeviceError, "the point shadow cubes could not be created");
		}

		// Section 6.9.1's ambient-occlusion chain. It is built only when the preset
		// has GTAO, which Low does not: the four textures are then left null and
		// SceneRenderer skips pass 4, so a Low frame costs nothing.
		const GtaoPreset gtao = GetGtaoPreset(m_Quality);
		if (gtao.Enabled)
		{
			// Half the internal resolution, or all of it on Ultra. The AO passes work
			// at this resolution and the upsample takes them back to the internal one.
			// GetGtaoResolution is the single derivation; it also answers a caller that
			// asks before the first frame has created the set.
			const glm::uvec2 aoResolution = GetGtaoResolution(m_Quality, m_InternalWidth, m_InternalHeight);
			m_AoWidth = aoResolution.x;
			m_AoHeight = aoResolution.y;

			// AODepthMips is one image with five levels rather than five images:
			// nvrhi hands a binding a per-subresource view, so a level is addressed
			// by a TextureSubresourceSet and the chain is a single allocation.
			m_AoDepthMips = CreateComputeTexture(gpu, "AODepthMips", nvrhi::Format::R32_FLOAT, m_AoWidth, m_AoHeight, GtaoMipCount);
			if (m_AoDepthMips == nullptr)
			{
				return MakeError(ErrorCode::DeviceError, "the AO depth mip chain could not be created");
			}

			// AORaw and AOPing are the two ends of the two-pass atrous denoise of
			// 6.9.4: the first reads one and writes the other, the second reads that
			// and writes back, so a texture is never read and written by the same
			// dispatch.
			//
			// All three AO colour images are 32-bit float rather than the RGBA8 the
			// section 6.9.1 table gives: every one of them is written by a
			// RWTexture2D<float4>, and a typed storage image's view format has to be
			// the format the SPIR-V declares (Rgba32f). A view of an R8G8B8A8_UNORM
			// image is not that format, and the validation layers say a store through
			// it produces undefined values -- on this driver the store is dropped
			// outright, which is a pass that runs and changes nothing.
			m_AoRaw = CreateComputeTexture(gpu, "AORaw", nvrhi::Format::RGBA32_FLOAT, m_AoWidth, m_AoHeight, 1);
			if (m_AoRaw == nullptr)
			{
				return MakeError(ErrorCode::DeviceError, "the AO raw target could not be created");
			}
			m_AoPing = CreateComputeTexture(gpu, "AOPing", nvrhi::Format::RGBA32_FLOAT, m_AoWidth, m_AoHeight, 1);
			if (m_AoPing == nullptr)
			{
				return MakeError(ErrorCode::DeviceError, "the AO ping-pong target could not be created");
			}

			// The pass-4 output, at the internal resolution and read by ForwardPS at
			// t9 (section 6.6.5). No framebuffer binds it: every texel is written by
			// the upsample, or by the denoise on Ultra.
			m_AmbientOcclusion =
				CreateComputeTexture(gpu, "AmbientOcclusion", nvrhi::Format::RGBA32_FLOAT, m_InternalWidth, m_InternalHeight, 1);
			if (m_AmbientOcclusion == nullptr)
			{
				return MakeError(ErrorCode::DeviceError, "the ambient occlusion target could not be created");
			}
		}

		// Section 6.10.2: the bloom chain. Level 0 is half the internal resolution and
		// every level below it half the one above, down to one texel. The level count
		// depends only on the resolution, not on the quality preset: 6.10.6 gives Bloom
		// "on" at all four, and a chain nobody composites costs a few megabytes.
		m_BloomLevelCount = GetBloomLevelCountFor(m_InternalWidth, m_InternalHeight);
		for (uint32_t level = 0; level < m_BloomLevelCount; ++level)
		{
			const uint32_t levelWidth = GetBloomLevelExtent(m_InternalWidth, level);
			const uint32_t levelHeight = GetBloomLevelExtent(m_InternalHeight, level);
			// RGBA32_FLOAT, not the half of section 6.10.2: the chain is written through
			// typed UAVs, and a typed one's SPIR-V carries Rgba32f as the image's format
			// operand whatever the shader calls the element. Section 6.9.1 records the
			// same rule for the AO targets, and on a driver that checks it a half-float
			// view of a Rgba32f store reads and writes garbage.
			nvrhi::ITexture* bloomLevel = CreateComputeTexture(
				gpu, std::format("BloomChain{}", level).c_str(), nvrhi::Format::RGBA32_FLOAT, levelWidth, levelHeight, 1);
			if (bloomLevel == nullptr)
			{
				return MakeError(ErrorCode::DeviceError, "a bloom chain level could not be created");
			}
			m_BloomChain.emplace_back(bloomLevel);
		}

		// NOTE (M9.1): EntityId when enabled.

		// Section 6.2.4: this set has no history, and the passes may not use a
		// texture whose prior state nvrhi does not know. The declaration belongs on
		// the command list that will use these textures, so Create only asks for it
		// and SceneRenderer hands it the list of the coming frame.
		m_PendingStateDeclaration = true;

		m_IsValid = true;
		return {};
	}

	void FrameResources::DeclareInitialState(nvrhi::ICommandList* commandList)
	{
		m_PendingStateDeclaration = false;
		if (commandList == nullptr)
		{
			return;
		}

		// Section 6.2.4: a command list may not use a texture whose prior state it
		// does not know. Every pass declares the state it wants as part of a clear, a
		// render-target bind or a barrier, which is enough for a texture that command
		// list has already used -- but a set created after the list was opened has no
		// history in it, so the first pass to touch one reports an unknown prior
		// state. Declaring Common on the coming frame's list is what lets a resize or
		// a quality change of 6.10.6 recreate the set mid-run.
		for (const nvrhi::TextureHandle& texture : m_Textures)
		{
			// Every layer, not just the first: a default-constructed
			// TextureSubresourceSet means "the first layer of the first mip", which
			// would leave the cascade map's three spare layers and twenty of the point
			// cubes' twenty-four layers untracked all the same.
			commandList->beginTrackingTextureState(texture.Get(),
				nvrhi::TextureSubresourceSet(
					0, nvrhi::TextureSubresourceSet::AllMipLevels, 0, nvrhi::TextureSubresourceSet::AllArraySlices),
				nvrhi::ResourceStates::Common);
		}
	}

	nvrhi::ITexture* FrameResources::CreateTexture(nvrhi::IDevice* gpu, const char* textureName, nvrhi::Format format, uint32_t width,
		uint32_t height, uint32_t layers, bool isRenderTarget)
	{
		const std::string debugName = std::format("{}/{}", m_DebugName, textureName);
		nvrhi::TextureDesc description = MakeTextureDesc(debugName, format, width, height, layers, isRenderTarget);
		nvrhi::TextureHandle texture = gpu->createTexture(description);
		if (texture == nullptr)
		{
			BS_CORE_ERROR_TAG("Renderer", "Failed to create frame texture '{}'", debugName);
			return nullptr;
		}
		m_Textures.push_back(texture);
		return texture;
	}

	nvrhi::ITexture* FrameResources::CreateComputeTexture(
		nvrhi::IDevice* gpu, const char* textureName, nvrhi::Format format, uint32_t width, uint32_t height, uint32_t mipLevels)
	{
		const std::string debugName = std::format("{}/{}", m_DebugName, textureName);
		// No render target: section 6.9.1 lists these as UAV and SRV only, and a
		// framebuffer that bound one would be a second way to write a texture the AO
		// passes own.
		nvrhi::TextureDesc description = MakeTextureDesc(debugName, format, width, height, 1, false, true, mipLevels);
		nvrhi::TextureHandle texture = gpu->createTexture(description);
		if (texture == nullptr)
		{
			BS_CORE_ERROR_TAG("Renderer", "Failed to create frame texture '{}'", debugName);
			return nullptr;
		}
		m_Textures.push_back(texture);
		return texture;
	}

	nvrhi::ITexture* FrameResources::CreateCubeArrayTexture(
		nvrhi::IDevice* gpu, const char* textureName, nvrhi::Format format, uint32_t edge, uint32_t cubes, bool isRenderTarget)
	{
		const std::string debugName = std::format("{}/{}", m_DebugName, textureName);
		nvrhi::TextureDesc description = MakeTextureDesc(debugName, format, edge, edge, cubes * PointShadowFaceCount, isRenderTarget);
		// MakeTextureDesc called an array of more than one layer a Texture2DArray; a
		// cube array is a different dimension and the sampler of 6.8.7 step 6 needs it
		// to be, or the direction it samples with does not resolve to a face.
		description.dimension = nvrhi::TextureDimension::TextureCubeArray;
		nvrhi::TextureHandle texture = gpu->createTexture(description);
		if (texture == nullptr)
		{
			BS_CORE_ERROR_TAG("Renderer", "Failed to create frame texture '{}'", debugName);
			return nullptr;
		}
		m_Textures.push_back(texture);
		return texture;
	}
} // namespace Basalt
