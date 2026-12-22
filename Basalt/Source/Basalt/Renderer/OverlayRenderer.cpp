// The screen-space overlay, docs/design/06-Renderer.md section 6.13.3.

#include "Basalt/Renderer/OverlayRenderer.h"

#include "Basalt/Asset/Font.h"
#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/FrameResources.h"
#include "Basalt/Renderer/PipelineCache.h"
#include "Basalt/Renderer/ShaderLibrary.h"

#include <nvrhi/nvrhi.h>

#include <chrono>
#include <cstddef>
#include <vector>

namespace Basalt
{
	namespace
	{
		// Section 6.13.3's OverlayConstants: 16 bytes.
		struct OverlayConstants
		{
			float InvOutputSize[2];
			float Padding[2];
		};

		// One warning a second, not one per dropped quad (section 6.6.9's rule for
		// an exceeded capacity).
		constexpr uint64_t OverflowWarnIntervalNs = 1000000000ULL;
	} // namespace

	void OverlayRenderer::Initialize(nvrhi::IDevice* device, ShaderLibrary* shaders, PipelineCache* pipelines)
	{
		m_Device = device;
		m_Shaders = shaders;
		m_Pipelines = pipelines;
	}

	void OverlayRenderer::BeginFrame(const glm::vec2 logicalSize, const float contentScale)
	{
		m_LogicalSize = logicalSize;
		m_ContentScale = contentScale > 0.0f ? contentScale : 1.0f;
		m_Vertices.clear();
		m_Indices.clear();
		m_QuadTextures.clear();
	}

	void OverlayRenderer::AppendQuad(const glm::vec2& topLeft, const glm::vec2& bottomRight, const glm::vec4& colour, const glm::vec4& uv,
		const uint32_t mode, nvrhi::ITexture* texture)
	{
		if (m_Vertices.size() >= MaxQuads * 4u)
		{
			const uint64_t nowNs =
				std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
			if (static_cast<uint64_t>(m_DroppedQuads) > 0 && nowNs - m_LastOverflowWarnNs >= OverflowWarnIntervalNs)
			{
				m_LastOverflowWarnNs = nowNs;
				BS_CORE_WARN_TAG("Renderer", "the overlay holds at most {} quads; {} were dropped this frame", MaxQuads,
					static_cast<uint64_t>(m_DroppedQuads));
				m_DroppedQuads = 0;
			}
			++m_DroppedQuads;
			return;
		}

		// Logical pixels become output framebuffer pixels here, so everything
		// above this line speaks the section's units and nothing below it does.
		const glm::vec2 left{ topLeft.x * m_ContentScale, topLeft.y * m_ContentScale };
		const glm::vec2 right{ bottomRight.x * m_ContentScale, bottomRight.y * m_ContentScale };

		const uint32_t base = static_cast<uint32_t>(m_Vertices.size());
		m_Vertices.push_back({
			left, { uv.x, uv.y },
             colour, mode
        });
		m_Vertices.push_back({
			{ right.x, left.y },
            { uv.z,    uv.y   },
            colour, mode
        });
		m_Vertices.push_back({
			right, { uv.z, uv.w },
             colour, mode
        });
		m_Vertices.push_back({
			{ left.x, right.y },
            { uv.x,   uv.w    },
            colour, mode
        });

		m_Indices.push_back(base);
		m_Indices.push_back(base + 1u);
		m_Indices.push_back(base + 2u);
		m_Indices.push_back(base);
		m_Indices.push_back(base + 2u);
		m_Indices.push_back(base + 3u);

		// Which texture this quad samples, so Render can start a new draw exactly
		// where section 6.13.3 says to: whenever the texture changes.
		m_QuadTextures.push_back(texture);
	}

	void OverlayRenderer::DrawRect(const glm::vec2& position, const glm::vec2& size, const glm::vec4& colour)
	{
		const glm::vec2 bottomRight{ position.x + size.x, position.y + size.y };
		// A solid quad samples nothing, so its UVs are zero and its mode says so.
		AppendQuad(position, bottomRight, colour, { 0.0f, 0.0f, 0.0f, 0.0f }, 0u, nullptr);
	}

	void OverlayRenderer::DrawImage(const Texture2D& texture, const glm::vec2& position, const glm::vec2& size, const glm::vec4& tint,
		const glm::vec2& uvMin, const glm::vec2& uvMax)
	{
		nvrhi::ITexture* gpuTexture = texture.GetTexture();
		if (gpuTexture == nullptr)
		{
			// Section 4.8: a texture that has not been uploaded yet draws nothing,
			// and says why once rather than every frame it is asked for. Which one it
			// was, because a game can hold many and the author has to find the one.
			if (m_DroppedImages == 0)
			{
				BS_CORE_WARN_TAG("Renderer", "an overlay image ({}) was drawn before its texture was uploaded; the quad was skipped",
					texture.GetHandle().ToString());
			}
			++m_DroppedImages;
			return;
		}
		const glm::vec2 bottomRight{ position.x + size.x, position.y + size.y };
		AppendQuad(position, bottomRight, tint, { uvMin.x, uvMin.y, uvMax.x, uvMax.y }, 1u, gpuTexture);
	}

	void OverlayRenderer::DrawText(const std::string_view text, const glm::vec2& position, const float size, const glm::vec4& colour,
		const Font& font, const OverlayAlign align)
	{
		if (text.empty()) return;
		nvrhi::ITexture* atlas = font.GetAtlas();
		if (atlas == nullptr)
		{
			// The atlas is uploaded by TextureGpu on the font's first use; a frame
			// that gets here first draws nothing and says so once, naming the font so
			// a game with two fonts can be traced to the one that is not ready.
			if (m_DroppedText == 0)
			{
				BS_CORE_WARN_TAG("Renderer", "text was drawn from a font ({}) whose atlas is not uploaded yet; it was skipped",
					font.GetHandle().ToString());
			}
			++m_DroppedText;
			return;
		}

		const TextLayoutResult layout = TextLayout::Build(text, size, font, align);
		for (const TextLine& line : layout.Lines)
		{
			for (const TextQuad& quad : line.Quads)
			{
				const glm::vec2 topLeft{ position.x + quad.Position.x, position.y + quad.Position.y };
				const glm::vec2 bottomRight{ topLeft.x + quad.Size.x, topLeft.y + quad.Size.y };
				AppendQuad(topLeft, bottomRight, colour, quad.Uv, 2u, atlas);
			}
		}
	}

	glm::vec2 OverlayRenderer::MeasureText(const std::string_view text, const float size, const Font& font) const
	{
		return TextLayout::Measure(text, size, font);
	}

	void OverlayRenderer::EnsureResources(nvrhi::ICommandList* commandList)
	{
		if (m_Device == nullptr) return;

		if (!m_VertexLayout)
		{
			// Section 6.13.3's vertex: 36 bytes, the four attributes in the order
			// the shader declares them.
			nvrhi::VertexAttributeDesc attributes[4];
			attributes[0].name = "POSITION";
			attributes[0].format = nvrhi::Format::RG32_FLOAT;
			attributes[0].offset = 0;
			attributes[0].elementStride = sizeof(Vertex);
			attributes[1].name = "TEXCOORD0";
			attributes[1].format = nvrhi::Format::RG32_FLOAT;
			attributes[1].offset = offsetof(Vertex, Uv);
			attributes[1].elementStride = sizeof(Vertex);
			attributes[2].name = "COLOR0";
			attributes[2].format = nvrhi::Format::RGBA32_FLOAT;
			attributes[2].offset = offsetof(Vertex, Colour);
			attributes[2].elementStride = sizeof(Vertex);
			attributes[3].name = "MODE0";
			attributes[3].format = nvrhi::Format::R32_UINT;
			attributes[3].offset = offsetof(Vertex, Mode);
			attributes[3].elementStride = sizeof(Vertex);
			m_VertexLayout = m_Device->createInputLayout(attributes, 4);
			if (!m_VertexLayout)
			{
				BS_CORE_ERROR_TAG("Renderer", "the overlay input layout could not be created");
				return;
			}
		}

		if (!m_ConstantLayout)
		{
			// Set 0 carries only the constants; the scene's ViewConstants live in
			// the same register of a *different* layout, and this shader never
			// binds that one.
			nvrhi::BindingLayoutDesc constants;
			constants.visibility = nvrhi::ShaderType::All;
			constants.registerSpace = 0;
			constants.registerSpaceIsDescriptorSet = true;
			constants.bindings.push_back(nvrhi::BindingLayoutItem::ConstantBuffer(0));
			m_ConstantLayout = m_Device->createBindingLayout(constants);

			nvrhi::BindingLayoutDesc atlas;
			atlas.visibility = nvrhi::ShaderType::All;
			atlas.registerSpace = 1;
			atlas.registerSpaceIsDescriptorSet = true;
			atlas.bindings.push_back(nvrhi::BindingLayoutItem::Texture_SRV(0));
			atlas.bindings.push_back(nvrhi::BindingLayoutItem::Sampler(0));
			m_AtlasLayout = m_Device->createBindingLayout(atlas);
			if (!m_ConstantLayout || !m_AtlasLayout)
			{
				BS_CORE_ERROR_TAG("Renderer", "the overlay binding layouts could not be created");
				return;
			}
		}

		if (!m_Sampler)
		{
			// The defaults of nvrhi::SamplerDesc are already linear with clamped
			// edges, which is what a signed-distance atlas wants: the ramp is
			// sampled, never wrapped.
			nvrhi::SamplerDesc sampler;
			m_Sampler = m_Device->createSampler(sampler);

			// A 1x1 white pixel for the runs that sample nothing. The overlay's own
			// texture is one channel, like the font atlas.
			nvrhi::TextureDesc placeholderDesc;
			placeholderDesc.width = 1;
			placeholderDesc.height = 1;
			placeholderDesc.format = nvrhi::Format::R8_UNORM;
			placeholderDesc.initialState = nvrhi::ResourceStates::ShaderResource;
			placeholderDesc.setKeepInitialState(true);
			placeholderDesc.debugName = "OverlayPlaceholder";
			m_Placeholder = m_Device->createTexture(placeholderDesc);
			if (!m_Placeholder || commandList == nullptr)
			{
				BS_CORE_ERROR_TAG("Renderer", "the overlay's placeholder texture could not be created");
				return;
			}
			// A brand new image has no recorded state, so the first write would
			// report an unknown prior state; Common is what it really is.
			commandList->beginTrackingTextureState(
				m_Placeholder.Get(), nvrhi::TextureSubresourceSet(0, 1, 0, 1), nvrhi::ResourceStates::Common);
			const uint8_t white = 255;
			commandList->writeTexture(m_Placeholder.Get(), 0, 0, &white, 1);
			// writeTexture leaves the image in the copy-destination layout, so it is
			// moved into the state the descriptor promises before it is ever bound.
			commandList->setTextureState(
				m_Placeholder.Get(), nvrhi::TextureSubresourceSet(0, 1, 0, 1), nvrhi::ResourceStates::ShaderResource);
		}

		if (m_Pipeline) return;

		if (m_Shaders == nullptr) return;
		// The file name carries no extension: ShaderLibrary::Get looks up
		// engine://Shaders/Overlay_OverlayVS.spirv, which the BasaltShaders target
		// builds from Basalt/Shaders/Overlay.hlsl.
		constexpr std::string_view file = "Overlay";
		nvrhi::ShaderHandle vertexShader = m_Shaders->Get(file, "OverlayVS", nvrhi::ShaderType::Vertex);
		nvrhi::ShaderHandle pixelShader = m_Shaders->Get(file, "OverlayPS", nvrhi::ShaderType::Pixel);
		if (vertexShader == nullptr || pixelShader == nullptr)
		{
			// Section 6.16: a missing blob skips the pass rather than failing the
			// frame.
			return;
		}

		// Section 6.13.3: alpha blending in sRGB space on Output, no depth.
		nvrhi::RenderState state;
		state.depthStencilState.setDepthTestEnable(false);
		state.depthStencilState.setDepthWriteEnable(false);
		state.rasterState.setCullMode(nvrhi::RasterCullMode::None);
		state.blendState.setRenderTarget(0,
			nvrhi::BlendState::RenderTarget()
				.enableBlend()
				.setSrcBlend(nvrhi::BlendFactor::SrcAlpha)
				.setDestBlend(nvrhi::BlendFactor::OneMinusSrcAlpha)
				.setSrcBlendAlpha(nvrhi::BlendFactor::One)
				.setDestBlendAlpha(nvrhi::BlendFactor::OneMinusSrcAlpha));

		nvrhi::FramebufferInfo framebufferInfo;
		framebufferInfo.colorFormats.push_back(nvrhi::Format::RGBA8_UNORM);

		GraphicsPipelineKey key;
		key.VertexShader = vertexShader;
		key.PixelShader = pixelShader;
		key.InputLayout = m_VertexLayout;
		key.Topology = nvrhi::PrimitiveType::TriangleList;
		key.State = state;
		key.BindingLayouts = { m_ConstantLayout, m_AtlasLayout };
		key.FramebufferInfo = framebufferInfo;
		m_Pipeline = m_Pipelines->GetGraphics(key);

		nvrhi::BufferDesc constantBuffer;
		constantBuffer.byteSize = sizeof(OverlayConstants);
		constantBuffer.isConstantBuffer = true;
		constantBuffer.initialState = nvrhi::ResourceStates::Common;
		constantBuffer.debugName = "OverlayConstants";
		m_Constants = m_Device->createBuffer(constantBuffer);

		// The set 1 binding of a run that samples nothing.
		nvrhi::BindingSetDesc placeholderBindings;
		placeholderBindings.addItem(nvrhi::BindingSetItem::Texture_SRV(0, m_Placeholder.Get()));
		placeholderBindings.addItem(nvrhi::BindingSetItem::Sampler(0, m_Sampler.Get()));
		m_PlaceholderSet = m_Device->createBindingSet(placeholderBindings, m_AtlasLayout.Get());

		nvrhi::BindingSetDesc constantBindings;
		constantBindings.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, m_Constants.Get()));
		m_ConstantSet = m_Device->createBindingSet(constantBindings, m_ConstantLayout.Get());
		if (!m_ConstantSet)
		{
			BS_CORE_ERROR_TAG("Renderer", "the overlay constant binding set could not be created");
			return;
		}
	}

	nvrhi::FramebufferHandle OverlayRenderer::GetFramebuffer(const FrameResources& resources)
	{
		const uint32_t width = resources.GetOutputWidth();
		const uint32_t height = resources.GetOutputHeight();
		if (m_OutputFramebuffer && m_FramebufferWidth == width && m_FramebufferHeight == height &&
			m_FramebufferOutput == resources.GetOutput())
		{
			return m_OutputFramebuffer;
		}
		nvrhi::FramebufferDesc description;
		description.addColorAttachment(resources.GetOutput());
		m_OutputFramebuffer = m_Device->createFramebuffer(description);
		m_FramebufferWidth = width;
		m_FramebufferHeight = height;
		m_FramebufferOutput = resources.GetOutput();
		return m_OutputFramebuffer;
	}

	void OverlayRenderer::Render(nvrhi::ICommandList* commandList, const FrameResources& resources)
	{
		if (m_Device == nullptr || commandList == nullptr || m_Vertices.empty()) return;
		EnsureResources(commandList);
		if (m_Pipeline == nullptr || !m_Constants || m_Indices.empty()) return;
		const nvrhi::FramebufferHandle framebuffer = GetFramebuffer(resources);
		if (!framebuffer) return;

		const std::span<const Vertex> vertices{ m_Vertices };
		const std::span<const uint32_t> indices{ m_Indices };

		const size_t vertexBytes = vertices.size() * sizeof(Vertex);
		const size_t indexBytes = indices.size() * sizeof(uint32_t);
		if (!m_VertexBuffer || m_VertexBuffer->getDesc().byteSize < vertexBytes)
		{
			nvrhi::BufferDesc description;
			description.byteSize = vertexBytes;
			description.isVertexBuffer = true;
			description.initialState = nvrhi::ResourceStates::Common;
			description.debugName = "OverlayVertices";
			m_VertexBuffer = m_Device->createBuffer(description);
		}
		if (!m_IndexBuffer || m_IndexBuffer->getDesc().byteSize < indexBytes)
		{
			nvrhi::BufferDesc description;
			description.byteSize = indexBytes;
			description.isIndexBuffer = true;
			description.initialState = nvrhi::ResourceStates::Common;
			description.debugName = "OverlayIndices";
			m_IndexBuffer = m_Device->createBuffer(description);
		}
		if (!m_VertexBuffer || !m_IndexBuffer) return;

		commandList->beginTrackingBufferState(m_VertexBuffer.Get(), nvrhi::ResourceStates::Common);
		commandList->writeBuffer(m_VertexBuffer.Get(), vertices.data(), vertexBytes);
		commandList->beginTrackingBufferState(m_IndexBuffer.Get(), nvrhi::ResourceStates::Common);
		commandList->writeBuffer(m_IndexBuffer.Get(), indices.data(), indexBytes);

		OverlayConstants constants;
		const float width = static_cast<float>(resources.GetOutputWidth());
		const float height = static_cast<float>(resources.GetOutputHeight());
		constants.InvOutputSize[0] = width > 0.0f ? 1.0f / width : 0.0f;
		constants.InvOutputSize[1] = height > 0.0f ? 1.0f / height : 0.0f;
		constants.Padding[0] = 0.0f;
		constants.Padding[1] = 0.0f;
		commandList->beginTrackingBufferState(m_Constants.Get(), nvrhi::ResourceStates::Common);
		commandList->writeBuffer(m_Constants.Get(), &constants, sizeof(constants));

		nvrhi::ViewportState viewport;
		viewport.addViewportAndScissorRect(nvrhi::Viewport(width, height));

		commandList->beginMarker("Overlay");

		nvrhi::VertexBufferBinding vertexBinding;
		vertexBinding.setBuffer(m_VertexBuffer.Get());
		vertexBinding.setSlot(0);
		vertexBinding.setOffset(0);
		nvrhi::IndexBufferBinding indexBinding;
		indexBinding.setBuffer(m_IndexBuffer.Get());
		indexBinding.format = nvrhi::Format::R32_UINT;
		indexBinding.offset = 0;

		// Section 6.13.3: a new draw starts whenever the texture changes, so the
		// frame's quads go up in runs of one texture, in submission order. A state
		// is built per run because its binding list has no clear, and a run is one
		// draw, so the cost is a handful of structs.
		size_t runStart = 0;
		while (runStart < m_QuadTextures.size())
		{
			size_t runEnd = runStart + 1;
			while (runEnd < m_QuadTextures.size() && m_QuadTextures[runEnd] == m_QuadTextures[runStart])
				++runEnd;

			nvrhi::GraphicsState state;
			state.setPipeline(m_Pipeline);
			state.setFramebuffer(framebuffer.Get());
			state.setViewport(viewport);
			state.addBindingSet(m_ConstantSet.Get());
			// The pipeline declares two layouts, so set 1 is always bound. A solid
			// run binds the placeholder, which its shader never samples.
			nvrhi::ITexture* runTexture = m_QuadTextures[runStart] != nullptr ? m_QuadTextures[runStart] : m_Placeholder.Get();
			nvrhi::BindingSetHandle runSet;
			if (runTexture == m_Placeholder.Get())
			{
				runSet = m_PlaceholderSet;
			}
			else
			{
				nvrhi::BindingSetDesc atlasBindings;
				atlasBindings.addItem(nvrhi::BindingSetItem::Texture_SRV(0, runTexture));
				atlasBindings.addItem(nvrhi::BindingSetItem::Sampler(0, m_Sampler.Get()));
				runSet = m_Device->createBindingSet(atlasBindings, m_AtlasLayout.Get());
			}
			if (!runSet)
			{
				BS_CORE_ERROR_TAG("Renderer", "the overlay atlas binding set could not be created");
				break;
			}
			state.addBindingSet(runSet.Get());
			state.addVertexBuffer(vertexBinding);
			state.setIndexBuffer(indexBinding);

			commandList->setGraphicsState(state);
			nvrhi::DrawArguments arguments;
			arguments.vertexCount = static_cast<uint32_t>((runEnd - runStart) * IndicesPerQuad);
			arguments.startIndexLocation = static_cast<uint32_t>(runStart * IndicesPerQuad);
			commandList->drawIndexed(arguments);
			runStart = runEnd;
		}

		commandList->endMarker();
		m_DroppedQuads = 0;
		m_DroppedImages = 0;
		m_DroppedText = 0;
		m_LastOverflowWarnNs = 0;
	}
} // namespace Basalt
