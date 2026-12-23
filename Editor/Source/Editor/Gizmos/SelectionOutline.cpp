#include "SelectionOutline.h"

#include "../Selection.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/FrameResources.h"
#include "Basalt/Renderer/PipelineCache.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "Basalt/Scene/Entity.h"
#include "Basalt/Scene/Scene.h"

#include <algorithm>
#include <optional>
#include <vector>

namespace Basalt::Editor
{
	void SelectionOutlinePass::Update(Basalt::Scene& scene, const Basalt::RenderScene& frame, const Selection& selection)
	{
		// One entry per PickId, so the shader can index it with the ID in front of it.
		m_Mask.assign(frame.PickIdToEntity.size(), 0u);

		// The frame's table holds the entities that are drawn, so a selected empty parent
		// is not in it -- and it is exactly the parents whose children need the ring. The
		// walk therefore starts from the selection and the scene, and the table is only
		// asked which PickId an entity has.
		const auto pickIdOf = [&frame](const UUID& uuid) -> std::optional<size_t>
		{
			const auto found = std::find(frame.PickIdToEntity.begin(), frame.PickIdToEntity.end(), uuid);
			if (found == frame.PickIdToEntity.end())
			{
				return std::nullopt;
			}
			return static_cast<size_t>(std::distance(frame.PickIdToEntity.begin(), found));
		};

		for (const UUID& id : selection.GetAll())
		{
			// Section 6.12.3: a selected entity is 1 -- unless the frame does not draw
			// it, in which case there is no silhouette and nothing to mark.
			if (const std::optional<size_t> pickId = pickIdOf(id))
			{
				m_Mask[*pickId] = 1u;
			}

			// Everything under it: 2, which the shader draws in yellow and only where no
			// selected entity's own silhouette is.
			Entity root = scene.FindEntityByUUID(id);
			if (!root.IsValid())
			{
				continue;
			}
			std::vector<Entity> frontier = root.GetChildren();
			while (!frontier.empty())
			{
				Entity child = frontier.back();
				frontier.pop_back();
				const std::optional<size_t> pickId = pickIdOf(child.GetUUID());
				// One call, held in a variable: `GetChildren` hands back a vector by value,
				// so writing `insert(end, child.GetChildren().begin(), child.GetChildren().end())`
				// would take the two ends from two different temporaries and hand the insert
				// a range that spans nothing in particular.
				std::vector<Entity> grandchildren = child.GetChildren();
				// A selected entity under a selected one keeps its own 1, and its children
				// still get the ring from it.
				if (!pickId.has_value() || m_Mask[*pickId] != 0u)
				{
					for (Entity& grandchild : grandchildren)
						frontier.push_back(std::move(grandchild));
					continue;
				}
				m_Mask[*pickId] = 2u;
				for (Entity& grandchild : grandchildren)
					frontier.push_back(std::move(grandchild));
			}
		}
	}

	void SelectionOutlinePass::Execute(nvrhi::ICommandList* commandList, const Basalt::RenderContext& context)
	{
		m_Drew = false;
		if (!m_Visible) return;
		if (m_Mask.empty() || context.Device == nullptr || context.Resources == nullptr)
		{
			// No mask at all: either the panel has not selected anything yet or the frame
			// has no pick table. Drawing would sample an empty buffer.
			return;
		}

		nvrhi::ITexture* entityId = context.Resources->GetEntityId();
		nvrhi::ITexture* output = context.Resources->GetOutput();
		if (entityId == nullptr || output == nullptr)
		{
			// Section 6.16: the renderer was built without the entity ID pass, or the
			// frame never ran one. The outline is skipped, and the frame goes on.
			return;
		}

		nvrhi::IBuffer* maskBuffer = GetMaskBuffer(*context.Device, m_Mask.size());
		nvrhi::BindingLayoutHandle layout = GetLayout(*context.Device);
		nvrhi::GraphicsPipelineHandle pipeline = GetPipeline(output->getDesc().format);
		nvrhi::IFramebuffer* framebuffer = GetFramebuffer(*context.Device, output);
		if (maskBuffer == nullptr || !layout || pipeline == nullptr || framebuffer == nullptr)
		{
			return;
		}

		// This command list has not touched the buffer, so it does not know its state:
		// declared here every frame, which is also what the binding set below transitions
		// it from. The write itself happens only when the mask moved.
		commandList->beginTrackingBufferState(maskBuffer, nvrhi::ResourceStates::Common);
		if (m_Mask != m_UploadedMask)
		{
			commandList->writeBuffer(maskBuffer, m_Mask.data(), m_Mask.size() * sizeof(uint32_t));
			m_UploadedMask = m_Mask;
		}

		nvrhi::BindingSetDesc description;
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(0, entityId));
		description.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, maskBuffer));
		nvrhi::BindingSetHandle input = context.Device->createBindingSet(description, layout);
		if (!input)
		{
			return;
		}

		// The pass runs at the output resolution: it covers the frame the user sees, and
		// the shader maps each output pixel across to the ID buffer's texel itself.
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
		// 6.3.6, so the validation layer wants it set even though no outline shader
		// reads it.
		const Basalt::DrawConstants drawConstants{};
		commandList->setPushConstants(&drawConstants, sizeof(drawConstants));

		// The shared fullscreen triangle: three vertices out of SV_VertexID alone.
		commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
		m_Drew = true;
	}

	void SelectionOutlinePass::OnResize(uint32_t internalWidth, uint32_t internalHeight, uint32_t outputWidth, uint32_t outputHeight)
	{
		(void)internalWidth;
		(void)internalHeight;
		(void)outputWidth;
		(void)outputHeight;
		m_Framebuffer = nullptr;
	}

	nvrhi::IBuffer* SelectionOutlinePass::GetMaskBuffer(nvrhi::IDevice& device, size_t count)
	{
		if (m_MaskBuffer && m_MaskBufferCount == count)
		{
			return m_MaskBuffer.Get();
		}
		m_MaskBuffer = nullptr;
		m_MaskBufferCount = count;
		m_UploadedMask.clear();
		nvrhi::BufferDesc description;
		description.byteSize = static_cast<uint64_t>(count) * sizeof(uint32_t);
		description.structStride = sizeof(uint32_t);
		// The shader reads it as a StructuredBuffer<uint>, which is a typed view: the
		// same choice the cluster-light buffers make (section 6.6.4).
		description.canHaveTypedViews = true;
		description.initialState = nvrhi::ResourceStates::Common;
		description.debugName = "SelectionMask";
		m_MaskBuffer = device.createBuffer(description);
		if (!m_MaskBuffer)
		{
			BS_CORE_ERROR_TAG("Editor", "the selection mask buffer could not be created");
		}
		return m_MaskBuffer ? m_MaskBuffer.Get() : nullptr;
	}

	nvrhi::BindingLayoutHandle SelectionOutlinePass::GetLayout(nvrhi::IDevice& device)
	{
		if (m_Layout)
		{
			return m_Layout;
		}
		std::vector<nvrhi::BindingLayoutItem> bindings;
		bindings.push_back(nvrhi::BindingLayoutItem::Texture_SRV(0));
		bindings.push_back(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1));
		nvrhi::BindingLayoutDesc description;
		// Set 1 of section 6.3.6's space, and the pixel stage is the only reader: the
		// outline's vertex stage is the shared fullscreen triangle, which reads nothing.
		description.visibility = nvrhi::ShaderType::Pixel;
		description.registerSpace = 1;
		description.registerSpaceIsDescriptorSet = true;
		description.bindings = std::move(bindings);
		m_Layout = device.createBindingLayout(description);
		if (!m_Layout)
		{
			BS_CORE_ERROR_TAG("Editor", "the selection outline layout could not be created");
		}
		return m_Layout;
	}

	nvrhi::GraphicsPipelineHandle SelectionOutlinePass::GetPipeline(nvrhi::Format outputFormat)
	{
		Basalt::PipelineCache* pipelines = Basalt::Renderer::GetPipelineCache();
		Basalt::ShaderLibrary* shaders = Basalt::Renderer::GetShaderLibrary();
		if (pipelines == nullptr || shaders == nullptr)
		{
			return nullptr;
		}

		// The vertex stage is the engine's shared fullscreen triangle, so the editor
		// config declares the outline's pixel stage only.
		nvrhi::ShaderHandle vertexShader = shaders->Get("Common/Fullscreen.hlsl", "FullscreenVS", nvrhi::ShaderType::Vertex);
		nvrhi::ShaderHandle pixelShader = shaders->Get("Editor/Outline", "OutlinePS", nvrhi::ShaderType::Pixel);
		if (vertexShader == nullptr || pixelShader == nullptr)
		{
			return nullptr;
		}

		nvrhi::FramebufferInfo framebufferInfo;
		framebufferInfo.colorFormats.push_back(outputFormat);

		nvrhi::RenderState state;
		// Section 6.12.3: SrcAlpha / OneMinusSrcAlpha over the frame, no depth -- the
		// ring is drawn on top of everything, at the silhouette the ID buffer describes.
		state.blendState.setRenderTarget(0,
			nvrhi::BlendState::RenderTarget()
				.enableBlend()
				.setSrcBlend(nvrhi::BlendFactor::SrcAlpha)
				.setDestBlend(nvrhi::BlendFactor::OneMinusSrcAlpha)
				.setSrcBlendAlpha(nvrhi::BlendFactor::One)
				.setDestBlendAlpha(nvrhi::BlendFactor::OneMinusSrcAlpha));
		state.depthStencilState.setDepthTestEnable(false);
		state.depthStencilState.setDepthWriteEnable(false);
		// The fullscreen triangle's winding depends on the viewport's handedness, and a
		// cull mode would drop it on one of them.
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

	nvrhi::IFramebuffer* SelectionOutlinePass::GetFramebuffer(nvrhi::IDevice& device, nvrhi::ITexture* output)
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
			BS_CORE_ERROR_TAG("Editor", "the selection outline framebuffer could not be created");
			return nullptr;
		}
		return m_Framebuffer.Get();
	}
} // namespace Basalt::Editor
