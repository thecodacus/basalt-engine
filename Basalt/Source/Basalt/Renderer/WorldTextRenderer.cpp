#include "Basalt/Renderer/WorldTextRenderer.h"

#include "Basalt/Asset/Font.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/PipelineCache.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "Basalt/Renderer/TextLayout.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <span>

namespace Basalt
{
	namespace
	{
		// Section 6.4.7's view constants, reduced to what pass 7's text needs: the
		// combined transform and the inverse exposure of section 6.13.5.
		struct WorldTextConstants
		{
			// Column-major 4x4: View * Projection.
			float ViewProjection[16];
			float InverseExposure;
			float Padding[3];
		};

		// The quad indices of one text block, in the order that keeps the block's
		// glyphs adjacent: 0-1-2, 2-3-0.
		void AppendQuadIndices(std::vector<uint32_t>& indices, const uint32_t firstVertex)
		{
			indices.push_back(firstVertex);
			indices.push_back(firstVertex + 1u);
			indices.push_back(firstVertex + 2u);
			indices.push_back(firstVertex + 2u);
			indices.push_back(firstVertex + 3u);
			indices.push_back(firstVertex);
		}
	} // namespace

	void WorldTextRenderer::Initialize(nvrhi::IDevice* device, ShaderLibrary* shaders, PipelineCache* pipelines)
	{
		m_Device = device;
		m_Shaders = shaders;
		m_Pipelines = pipelines;
	}

	void WorldTextRenderer::SetCamera(const glm::vec3& position, const glm::vec3& right, const glm::vec3& up,
		const glm::mat4& viewProjection, const float inverseExposure)
	{
		m_CameraPosition = position;
		m_CameraRight = right;
		m_CameraUp = up;
		m_ViewProjection = viewProjection;
		m_InverseExposure = inverseExposure;
	}

	void WorldTextRenderer::Submit(const RenderScene& scene)
	{
		m_Vertices.clear();
		m_Indices.clear();
		m_Blocks.clear();
		m_Runs.clear();
		m_QuadCount = 0;

		if (scene.WorldTexts.empty()) return;

		m_Vertices.reserve(scene.WorldTexts.size() * 4u * 16u);

		for (const RenderWorldText& text : scene.WorldTexts)
		{
			if (text.FontAsset == nullptr || text.Text.empty()) continue;
			const TextLayoutResult layout = TextLayout::Build(text.Text, text.WorldSize, *text.FontAsset, text.Alignment);
			if (layout.Lines.empty()) continue;

			// Section 6.13.5: the block's anchor point sits on the entity origin, and
			// the layout's +Y is down while the text's local plane is +Y up.
			const glm::vec2 anchor = TextLayout::AnchorFraction(text.Anchor);
			// The layout's quads are already in the units of the size it was asked
			// for, so building at WorldSize metres and reading them back as metres is
			// the whole of section 6.13.5's "size = WorldSize metres".
			const glm::vec2 blockTopLeft{ -anchor.x * layout.BlockWidth, anchor.y * layout.BlockHeight };

			// The billboard basis of section 6.13.5, scaled by the entity's world
			// scale so a scaled entity scales its text with it.
			const glm::mat3 world{ glm::mat3(text.World) };
			const glm::vec3 scale{ glm::length(world[0]), glm::length(world[1]), glm::length(world[2]) };
			const glm::vec3 origin{ text.World[3] };
			const glm::vec3 xAxis = text.Billboard ? glm::normalize(m_CameraRight) * scale.x : glm::normalize(world[0]);
			const glm::vec3 yAxis = text.Billboard ? glm::normalize(m_CameraUp) * scale.y : glm::normalize(world[1]);

			Block block{};
			block.Distance = glm::length(origin - m_CameraPosition);
			block.FirstVertex = m_Vertices.size();
			block.IndexOffset = m_Indices.size();
			block.Texture = text.FontAsset->GetAtlas();
			const size_t firstQuad = m_QuadCount;

			for (const TextLine& line : layout.Lines)
			{
				for (const TextQuad& quad : line.Quads)
				{
					if (m_QuadCount >= MaxQuads)
					{
						BS_CORE_WARN_TAG("Renderer", "the world text quad budget of {} is exhausted; the rest are dropped", MaxQuads);
						break;
					}

					// The layout's quad corners are baseline-relative with +Y down;
					// negating Y puts them in the text's +Y-up local plane.
					const float left = blockTopLeft.x + quad.Position.x;
					const float right = left + quad.Size.x;
					const float top = blockTopLeft.y - quad.Position.y;
					const float bottom = top - quad.Size.y;

					const auto corner = [&](const float u, const float v) { return origin + xAxis * u + yAxis * v; };

					const uint32_t first = static_cast<uint32_t>(m_Vertices.size());
					m_Vertices.push_back({
						corner(left, top), { quad.Uv.x, quad.Uv.y },
                          text.Color
                    });
					m_Vertices.push_back({
						corner(right, top), { quad.Uv.z, quad.Uv.y },
                          text.Color
                    });
					m_Vertices.push_back({
						corner(right, bottom), { quad.Uv.z, quad.Uv.w },
                          text.Color
                    });
					m_Vertices.push_back({
						corner(left, bottom), { quad.Uv.x, quad.Uv.w },
                          text.Color
                    });
					AppendQuadIndices(m_Indices, first);
					++m_QuadCount;
				}
			}

			block.QuadCount = m_QuadCount - firstQuad;
			if (block.QuadCount > 0u) m_Blocks.push_back(block);
		}

		// Section 6.13.5: back to front. The glyphs inside a block keep their order,
		// so a block's own quads stay contiguous in the buffer.
		std::vector<size_t> order(m_Blocks.size());
		for (size_t index = 0; index < order.size(); ++index)
			order[index] = index;
		std::sort(order.begin(), order.end(),
			[this](const size_t left, const size_t right) { return m_Blocks[left].Distance > m_Blocks[right].Distance; });

		std::vector<Vertex> sortedVertices;
		std::vector<uint32_t> sortedIndices;
		sortedVertices.reserve(m_Vertices.size());
		sortedIndices.reserve(m_Indices.size());

		size_t vertexBias = 0;
		for (const size_t index : order)
		{
			const Block& block = m_Blocks[index];
			const size_t count = block.QuadCount * 4u;
			// The block's vertices are contiguous in the submission-order buffer, so
			// they move as a range and only their indices need the new base.
			sortedVertices.insert(sortedVertices.end(), m_Vertices.begin() + static_cast<std::ptrdiff_t>(block.FirstVertex),
				m_Vertices.begin() + static_cast<std::ptrdiff_t>(block.FirstVertex + count));
			for (size_t slot = 0; slot < block.QuadCount * IndicesPerQuad; ++slot)
			{
				sortedIndices.push_back(
					m_Indices[block.IndexOffset + slot] - static_cast<uint32_t>(block.FirstVertex) + static_cast<uint32_t>(vertexBias));
			}
			vertexBias += count;
		}

		m_Vertices = std::move(sortedVertices);
		m_Indices = std::move(sortedIndices);

		// Consecutive blocks that share an atlas share a draw: the texture is the
		// only thing that has to change between them.
		for (const Block& block : m_Blocks)
		{
			if (!m_Runs.empty() && m_Runs.back().Texture == block.Texture)
			{
				m_Runs.back().IndexCount += block.QuadCount * IndicesPerQuad;
				continue;
			}
			m_Runs.push_back(Run{ block.IndexOffset, block.QuadCount * IndicesPerQuad, block.Texture });
		}
	}

	void WorldTextRenderer::EnsureResources()
	{
		if (m_Device == nullptr || m_Pipeline) return;

		if (!m_VertexLayout)
		{
			nvrhi::VertexAttributeDesc attributes[3];
			attributes[0].name = "POSITION";
			attributes[0].format = nvrhi::Format::RGB32_FLOAT;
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
			m_VertexLayout = m_Device->createInputLayout(attributes, 3);
			if (!m_VertexLayout)
			{
				BS_CORE_ERROR_TAG("Renderer", "the world text input layout could not be created");
				return;
			}
		}

		if (!m_ViewLayout)
		{
			nvrhi::BindingLayoutDesc view;
			view.visibility = nvrhi::ShaderType::All;
			view.registerSpace = 0;
			view.registerSpaceIsDescriptorSet = true;
			view.bindings.push_back(nvrhi::BindingLayoutItem::ConstantBuffer(0));
			m_ViewLayout = m_Device->createBindingLayout(view);

			nvrhi::BindingLayoutDesc atlas;
			atlas.visibility = nvrhi::ShaderType::All;
			atlas.registerSpace = 1;
			atlas.registerSpaceIsDescriptorSet = true;
			atlas.bindings.push_back(nvrhi::BindingLayoutItem::Texture_SRV(0));
			atlas.bindings.push_back(nvrhi::BindingLayoutItem::Sampler(0));
			m_AtlasLayout = m_Device->createBindingLayout(atlas);
			if (!m_ViewLayout || !m_AtlasLayout)
			{
				BS_CORE_ERROR_TAG("Renderer", "the world text binding layouts could not be created");
				return;
			}
		}

		if (!m_Sampler)
		{
			nvrhi::SamplerDesc sampler;
			m_Sampler = m_Device->createSampler(sampler);
		}

		if (m_Shaders == nullptr) return;
		constexpr std::string_view file = "WorldText";
		nvrhi::ShaderHandle vertexShader = m_Shaders->Get(file, "WorldTextVS", nvrhi::ShaderType::Vertex);
		nvrhi::ShaderHandle pixelShader = m_Shaders->Get(file, "WorldTextPS", nvrhi::ShaderType::Pixel);
		if (vertexShader == nullptr || pixelShader == nullptr)
		{
			// Section 6.16: a missing blob skips the pass rather than failing the
			// frame.
			return;
		}

		// Section 6.13.5: depth-tested against the opaque geometry with
		// GreaterOrEqual and no write, blended, and both faces drawn.
		nvrhi::RenderState state;
		state.depthStencilState.setDepthTestEnable(true);
		state.depthStencilState.setDepthWriteEnable(false);
		state.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
		state.rasterState.setCullMode(nvrhi::RasterCullMode::None);
		state.blendState.setRenderTarget(0,
			nvrhi::BlendState::RenderTarget()
				.enableBlend()
				.setSrcBlend(nvrhi::BlendFactor::SrcAlpha)
				.setDestBlend(nvrhi::BlendFactor::OneMinusSrcAlpha)
				.setSrcBlendAlpha(nvrhi::BlendFactor::One)
				.setDestBlendAlpha(nvrhi::BlendFactor::OneMinusSrcAlpha));

		nvrhi::FramebufferInfo framebufferInfo;
		framebufferInfo.colorFormats.push_back(nvrhi::Format::RGBA16_FLOAT);
		framebufferInfo.depthFormat = nvrhi::Format::D32;

		GraphicsPipelineKey key;
		key.VertexShader = vertexShader;
		key.PixelShader = pixelShader;
		key.InputLayout = m_VertexLayout;
		key.Topology = nvrhi::PrimitiveType::TriangleList;
		key.State = state;
		key.BindingLayouts = { m_ViewLayout, m_AtlasLayout };
		key.FramebufferInfo = framebufferInfo;
		m_Pipeline = m_Pipelines->GetGraphics(key);

		nvrhi::BufferDesc constantBuffer;
		constantBuffer.byteSize = sizeof(WorldTextConstants);
		constantBuffer.isConstantBuffer = true;
		constantBuffer.initialState = nvrhi::ResourceStates::Common;
		constantBuffer.debugName = "WorldTextConstants";
		m_Constants = m_Device->createBuffer(constantBuffer);
		if (!m_Constants)
		{
			BS_CORE_ERROR_TAG("Renderer", "the world text constants could not be created");
			return;
		}

		nvrhi::BindingSetDesc constantBindings;
		constantBindings.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, m_Constants.Get()));
		m_ViewSet = m_Device->createBindingSet(constantBindings, m_ViewLayout.Get());
		if (!m_ViewSet)
		{
			BS_CORE_ERROR_TAG("Renderer", "the world text constant binding set could not be created");
		}
	}

	void WorldTextRenderer::Render(nvrhi::ICommandList* commandList, const FrameResources& resources, nvrhi::IFramebuffer* framebuffer)
	{
		if (m_Device == nullptr || commandList == nullptr || framebuffer == nullptr || m_Vertices.empty()) return;
		EnsureResources();
		if (m_Pipeline == nullptr || !m_ViewSet || m_Indices.empty()) return;

		const nvrhi::ITexture* sceneColor = resources.GetSceneColor();
		if (sceneColor == nullptr) return;

		const size_t vertexBytes = m_Vertices.size() * sizeof(Vertex);
		const size_t indexBytes = m_Indices.size() * sizeof(uint32_t);
		if (!m_VertexBuffer || m_VertexBuffer->getDesc().byteSize < vertexBytes)
		{
			nvrhi::BufferDesc description;
			description.byteSize = vertexBytes;
			description.isVertexBuffer = true;
			description.initialState = nvrhi::ResourceStates::Common;
			description.debugName = "WorldTextVertices";
			m_VertexBuffer = m_Device->createBuffer(description);
		}
		if (!m_IndexBuffer || m_IndexBuffer->getDesc().byteSize < indexBytes)
		{
			nvrhi::BufferDesc description;
			description.byteSize = indexBytes;
			description.isIndexBuffer = true;
			description.initialState = nvrhi::ResourceStates::Common;
			description.debugName = "WorldTextIndices";
			m_IndexBuffer = m_Device->createBuffer(description);
		}
		if (!m_VertexBuffer || !m_IndexBuffer) return;

		commandList->beginTrackingBufferState(m_VertexBuffer.Get(), nvrhi::ResourceStates::Common);
		commandList->writeBuffer(m_VertexBuffer.Get(), m_Vertices.data(), vertexBytes);
		commandList->beginTrackingBufferState(m_IndexBuffer.Get(), nvrhi::ResourceStates::Common);
		commandList->writeBuffer(m_IndexBuffer.Get(), m_Indices.data(), indexBytes);

		WorldTextConstants constants{};
		for (uint32_t row = 0; row < 4u; ++row)
		{
			for (uint32_t column = 0; column < 4u; ++column)
			{
				// float4x4 is laid out column-major on both sides, so element
				// (row, column) of the matrix goes at column * 4 + row.
				constants.ViewProjection[column * 4u + row] = m_ViewProjection[column][row];
			}
		}
		constants.InverseExposure = m_InverseExposure;
		commandList->beginTrackingBufferState(m_Constants.Get(), nvrhi::ResourceStates::Common);
		commandList->writeBuffer(m_Constants.Get(), &constants, sizeof(constants));

		// SceneColor lives at the internal resolution, which is what this pass is
		// recorded against; the output size is the presenter's business.
		const float width = static_cast<float>(sceneColor->getDesc().width);
		const float height = static_cast<float>(sceneColor->getDesc().height);
		nvrhi::ViewportState viewport;
		viewport.addViewportAndScissorRect(nvrhi::Viewport(width, height));

		nvrhi::VertexBufferBinding vertexBinding;
		vertexBinding.setBuffer(m_VertexBuffer.Get());
		vertexBinding.setSlot(0);
		vertexBinding.setOffset(0);
		nvrhi::IndexBufferBinding indexBinding;
		indexBinding.setBuffer(m_IndexBuffer.Get());
		indexBinding.format = nvrhi::Format::R32_UINT;
		indexBinding.offset = 0;

		commandList->beginMarker("WorldText");

		for (const Run& run : m_Runs)
		{
			nvrhi::BindingSetDesc atlasBindings;
			atlasBindings.addItem(nvrhi::BindingSetItem::Texture_SRV(0, run.Texture));
			atlasBindings.addItem(nvrhi::BindingSetItem::Sampler(0, m_Sampler.Get()));
			const nvrhi::BindingSetHandle set = m_Device->createBindingSet(atlasBindings, m_AtlasLayout.Get());
			if (!set)
			{
				BS_CORE_ERROR_TAG("Renderer", "the world text atlas binding set could not be created");
				break;
			}

			nvrhi::GraphicsState state;
			state.setPipeline(m_Pipeline);
			state.setFramebuffer(framebuffer);
			state.setViewport(viewport);
			state.addBindingSet(m_ViewSet.Get());
			state.addBindingSet(set.Get());
			state.addVertexBuffer(vertexBinding);
			state.setIndexBuffer(indexBinding);

			commandList->setGraphicsState(state);
			nvrhi::DrawArguments arguments;
			arguments.vertexCount = static_cast<uint32_t>(run.IndexCount);
			arguments.startIndexLocation = static_cast<uint32_t>(run.IndexOffset);
			commandList->drawIndexed(arguments);
		}
		commandList->endMarker();
	}
} // namespace Basalt
