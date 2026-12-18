#include "EntityIdPass.h"

#include "Basalt/Asset/Material.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/FrameResources.h"
#include "Basalt/Renderer/PipelineCache.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/ShaderLibrary.h"

namespace Basalt::Editor
{
	void EntityIdPass::Execute(nvrhi::ICommandList* commandList, const Basalt::RenderContext& context)
	{
		m_LastDraws = 0;
		nvrhi::ITexture* entityId = context.Resources != nullptr ? context.Resources->GetEntityId() : nullptr;
		nvrhi::IFramebuffer* framebuffer = GetFramebuffer(context);
		if (entityId == nullptr || framebuffer == nullptr || context.Device == nullptr)
		{
			return;
		}

		nvrhi::ViewportState viewport;
		viewport.addViewportAndScissorRect(
			nvrhi::Viewport(static_cast<float>(context.InternalSize.x), static_cast<float>(context.InternalSize.y)));

		// Section 6.12.1: cleared to 0, which is "not pickable", so a pixel nothing drew
		// reads back as empty space. The command list declares the target Common first:
		// the previous frame left it in a render-pass layout, and a barrier outside a pass
		// may not start from a state it does not know.
		const nvrhi::TextureSubresourceSet entire{};
		commandList->beginTrackingTextureState(entityId, entire, nvrhi::ResourceStates::Common);
		// An integer target, so the clear is the integer one: NVRHI rejects
		// clearTextureFloat on it.
		commandList->clearTextureUInt(entityId, entire, 0u);

		for (const Basalt::DrawBatch& batch : context.OpaqueBatches)
		{
			const Basalt::Material* material = batch.MaterialAsset;
			if (material == nullptr)
			{
				continue;
			}
			const Basalt::AlphaMode alpha = material->GetParameters().Alpha;
			// The Blend items are drawn after these, one by one, below.
			if (alpha == Basalt::AlphaMode::Blend)
			{
				continue;
			}
			const bool doubleSided = material->GetParameters().DoubleSided;
			nvrhi::GraphicsPipelineHandle pipeline = GetPipeline(alpha == Basalt::AlphaMode::Mask ? 1u : 0u, doubleSided, batch.Mirrored);
			if (pipeline == nullptr)
			{
				continue;
			}
			if (context.RecordBatch(commandList, pipeline, framebuffer, viewport, batch, doubleSided))
			{
				++m_LastDraws;
			}
		}

		// Section 6.12.1: the Blend items last, each its own draw, so a transparent
		// surface is pickable where it is the front-most one.
		for (const Basalt::DrawBatch& batch : context.TransparentBatches)
		{
			const Basalt::Material* material = batch.MaterialAsset;
			if (material == nullptr)
			{
				continue;
			}
			const bool doubleSided = material->GetParameters().DoubleSided;
			nvrhi::GraphicsPipelineHandle pipeline =
				GetPipeline(static_cast<uint32_t>(Basalt::AlphaMode::Blend), doubleSided, batch.Mirrored);
			if (pipeline == nullptr)
			{
				continue;
			}
			if (context.RecordBatch(commandList, pipeline, framebuffer, viewport, batch, doubleSided))
			{
				++m_LastDraws;
			}
		}
	}

	void EntityIdPass::OnResize(uint32_t internalWidth, uint32_t internalHeight, uint32_t outputWidth, uint32_t outputHeight)
	{
		(void)outputWidth;
		(void)outputHeight;
		if (internalWidth == m_Width && internalHeight == m_Height)
		{
			return;
		}
		m_Width = internalWidth;
		m_Height = internalHeight;
		// Section 6.14.2: the framebuffer binds the frame textures, and they were just
		// replaced, so this one goes with them.
		m_Framebuffer = nullptr;
	}

	nvrhi::GraphicsPipelineHandle EntityIdPass::GetPipeline(uint32_t alphaMode, bool doubleSided, bool mirrored)
	{
		Basalt::PipelineCache* pipelines = Basalt::Renderer::GetPipelineCache();
		Basalt::ShaderLibrary* shaders = Basalt::Renderer::GetShaderLibrary();
		if (pipelines == nullptr || shaders == nullptr)
		{
			return nullptr;
		}

		// The file name carries no extension: ShaderLibrary::Get looks up
		// engine://Shaders/Editor/EntityId_EntityIdVS.spirv, which the EditorShaders
		// target builds from Editor/Shaders/EntityId.hlsl.
		constexpr std::string_view file = "Editor/EntityId";
		const std::vector<Basalt::ShaderDefine> defines{
			{ .Name = "ALPHA_MODE", .Value = static_cast<int32_t>(alphaMode) }
		};
		nvrhi::ShaderHandle vertexShader = shaders->Get(file, "EntityIdVS", nvrhi::ShaderType::Vertex, defines);
		nvrhi::ShaderHandle pixelShader = shaders->Get(file, "EntityIdPS", nvrhi::ShaderType::Pixel, defines);
		// Section 6.16: a missing blob skips the pass rather than failing the frame. The
		// cache logs once per key, so this stays quiet.
		if (vertexShader == nullptr || pixelShader == nullptr)
		{
			return nullptr;
		}

		nvrhi::FramebufferInfo framebufferInfo;
		framebufferInfo.colorFormats.push_back(nvrhi::Format::R32_UINT);
		framebufferInfo.depthFormat = nvrhi::Format::D32;

		nvrhi::RenderState state;
		// Section 6.12.1: depth test GreaterOrEqual against the prepass's depth and no
		// depth write. Reversed-Z (section 6.1.1), so a fragment at the depth of what is
		// already there passes, which is what makes the two passes agree.
		state.depthStencilState.setDepthTestEnable(true);
		state.depthStencilState.setDepthWriteEnable(false);
		state.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
		state.rasterState.setCullMode(doubleSided ? nvrhi::RasterCullMode::None : nvrhi::RasterCullMode::Back);
		// CCW front faces (section 6.1.3), and a mirrored item flips the winding of every
		// triangle (section 6.4.6), exactly as the prepass and the forward pass do.
		state.rasterState.setFrontCounterClockwise(!mirrored);

		Basalt::GraphicsPipelineKey key;
		key.VertexShader = vertexShader;
		key.PixelShader = pixelShader;
		key.InputLayout = Basalt::Renderer::GetFullLayout();
		key.Topology = nvrhi::PrimitiveType::TriangleList;
		key.State = state;
		key.BindingLayouts = { Basalt::Renderer::GetViewSetLayout(), Basalt::Renderer::GetMaterialSetLayout() };
		key.FramebufferInfo = framebufferInfo;
		return pipelines->GetGraphics(key);
	}

	nvrhi::IFramebuffer* EntityIdPass::GetFramebuffer(const Basalt::RenderContext& context)
	{
		if (m_Framebuffer)
		{
			return m_Framebuffer.Get();
		}
		if (context.Device == nullptr || context.Resources == nullptr || context.Resources->GetEntityId() == nullptr ||
			context.Resources->GetDepth() == nullptr)
		{
			return nullptr;
		}
		nvrhi::FramebufferDesc description;
		description.addColorAttachment(context.Resources->GetEntityId());
		description.setDepthAttachment(context.Resources->GetDepth());
		m_Framebuffer = context.Device->createFramebuffer(description);
		if (!m_Framebuffer)
		{
			BS_CORE_ERROR_TAG("Editor", "the entity-id framebuffer could not be created");
			return nullptr;
		}
		return m_Framebuffer.Get();
	}
} // namespace Basalt::Editor
