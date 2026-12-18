#include "ViewportGridPass.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/FrameResources.h"
#include "Basalt/Renderer/PipelineCache.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/ShaderLibrary.h"

#include <vector>

namespace Basalt::Editor
{
	void ViewportGridPass::Execute(nvrhi::ICommandList* commandList, const Basalt::RenderContext& context)
	{
		if (!m_Visible || context.Device == nullptr || context.Resources == nullptr)
		{
			return;
		}

		// Section 6.12.4 step 3: the grid is depth-tested against the frame, so a frame
		// without one has nothing to test against and no floor to draw.
		nvrhi::ITexture* depth = context.Resources->GetDepth();
		nvrhi::ITexture* output = context.Resources->GetOutput();
		if (depth == nullptr || output == nullptr)
		{
			return;
		}

		nvrhi::BindingLayoutHandle layout = GetLayout(*context.Device);
		nvrhi::GraphicsPipelineHandle pipeline = GetPipeline(output->getDesc().format);
		nvrhi::IFramebuffer* framebuffer = GetFramebuffer(*context.Device, output);
		if (!layout || pipeline == nullptr || framebuffer == nullptr)
		{
			return;
		}

		nvrhi::BindingSetDesc description;
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(0, depth));
		nvrhi::BindingSetHandle input = context.Device->createBindingSet(description, layout);
		if (!input)
		{
			return;
		}

		nvrhi::ViewportState viewport;
		viewport.addViewportAndScissorRect(
			nvrhi::Viewport(static_cast<float>(context.OutputSize.x), static_cast<float>(context.OutputSize.y)));

		nvrhi::GraphicsState state;
		state.setPipeline(pipeline);
		state.setFramebuffer(framebuffer);
		state.setViewport(viewport);
		state.addBindingSet(context.ViewBindingSet);
		state.addBindingSet(input);
		commandList->setGraphicsState(state);
		// Section 6.6.1: the view layout declares the push-constant range of section
		// 6.3.6, so the validation layer wants it set even though the grid reads none
		// of it.
		const Basalt::DrawConstants drawConstants{};
		commandList->setPushConstants(&drawConstants, sizeof(drawConstants));

		// The shared fullscreen triangle: three vertices out of SV_VertexID alone.
		commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
	}

	void ViewportGridPass::OnResize(uint32_t internalWidth, uint32_t internalHeight, uint32_t outputWidth, uint32_t outputHeight)
	{
		(void)internalWidth;
		(void)internalHeight;
		(void)outputWidth;
		(void)outputHeight;
		m_Framebuffer = nullptr;
	}

	nvrhi::BindingLayoutHandle ViewportGridPass::GetLayout(nvrhi::IDevice& device)
	{
		if (m_Layout)
		{
			return m_Layout;
		}
		nvrhi::BindingLayoutDesc description;
		description.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0));
		// Set 1 of section 6.3.6's space, and the pixel stage is the only reader: the
		// grid's vertex stage is the shared fullscreen triangle, which reads nothing.
		description.visibility = nvrhi::ShaderType::Pixel;
		description.registerSpace = 1;
		description.registerSpaceIsDescriptorSet = true;
		m_Layout = device.createBindingLayout(description);
		if (!m_Layout)
		{
			BS_CORE_ERROR_TAG("Editor", "the viewport grid layout could not be created");
		}
		return m_Layout;
	}

	nvrhi::GraphicsPipelineHandle ViewportGridPass::GetPipeline(nvrhi::Format outputFormat)
	{
		Basalt::PipelineCache* pipelines = Basalt::Renderer::GetPipelineCache();
		Basalt::ShaderLibrary* shaders = Basalt::Renderer::GetShaderLibrary();
		if (pipelines == nullptr || shaders == nullptr)
		{
			return nullptr;
		}

		// The vertex stage is the engine's shared fullscreen triangle, so the editor
		// config declares the grid's pixel stage only.
		nvrhi::ShaderHandle vertexShader = shaders->Get("Common/Fullscreen.hlsl", "FullscreenVS", nvrhi::ShaderType::Vertex);
		nvrhi::ShaderHandle pixelShader = shaders->Get("Editor/Grid", "GridPS", nvrhi::ShaderType::Pixel);
		if (vertexShader == nullptr || pixelShader == nullptr)
		{
			return nullptr;
		}

		nvrhi::FramebufferInfo framebufferInfo;
		framebufferInfo.colorFormats.push_back(outputFormat);

		nvrhi::RenderState state;
		// Section 6.12.4: SrcAlpha / OneMinusSrcAlpha over the frame, and no depth --
		// the grid is tested against the frame's depth by the shader, not by the depth
		// stage, because the plane it draws on is a computed position rather than a
		// vertex one.
		state.blendState.setRenderTarget(0,
			nvrhi::BlendState::RenderTarget()
				.enableBlend()
				.setSrcBlend(nvrhi::BlendFactor::SrcAlpha)
				.setDestBlend(nvrhi::BlendFactor::OneMinusSrcAlpha)
				.setSrcBlendAlpha(nvrhi::BlendFactor::One)
				.setDestBlendAlpha(nvrhi::BlendFactor::OneMinusSrcAlpha));
		state.depthStencilState.setDepthTestEnable(false);
		state.depthStencilState.setDepthWriteEnable(false);
		state.rasterState.setCullMode(nvrhi::RasterCullMode::None);

		Basalt::GraphicsPipelineKey key;
		key.VertexShader = vertexShader;
		key.PixelShader = pixelShader;
		key.InputLayout = nullptr;
		key.Topology = nvrhi::PrimitiveType::TriangleList;
		key.State = state;
		key.BindingLayouts = { Basalt::Renderer::GetViewSetLayout(), m_Layout };
		key.FramebufferInfo = framebufferInfo;
		m_Pipeline = pipelines->GetGraphics(key);
		return m_Pipeline;
	}

	nvrhi::IFramebuffer* ViewportGridPass::GetFramebuffer(nvrhi::IDevice& device, nvrhi::ITexture* output)
	{
		if (m_Framebuffer)
		{
			return m_Framebuffer.Get();
		}
		nvrhi::FramebufferDesc description;
		description.addColorAttachment(output);
		m_Framebuffer = device.createFramebuffer(description);
		if (!m_Framebuffer)
		{
			BS_CORE_ERROR_TAG("Editor", "the viewport grid framebuffer could not be created");
			return nullptr;
		}
		return m_Framebuffer.Get();
	}
} // namespace Basalt::Editor
