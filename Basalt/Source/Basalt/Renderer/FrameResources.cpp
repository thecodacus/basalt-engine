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
		nvrhi::TextureDesc MakeTextureDesc(
			const std::string& debugName, nvrhi::Format format, uint32_t width, uint32_t height, uint32_t layers, bool isRenderTarget)
		{
			nvrhi::TextureDesc description;
			description.width = width;
			description.height = height;
			description.format = format;
			description.arraySize = layers;
			description.isShaderResource = true;
			description.isRenderTarget = isRenderTarget;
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

		// NOTE (M8.1): the AO chain. NOTE (M5.7):
		// BloomChain, Ldr and Output. NOTE (M9.1): EntityId when enabled.

		m_IsValid = true;
		return {};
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
} // namespace Basalt
