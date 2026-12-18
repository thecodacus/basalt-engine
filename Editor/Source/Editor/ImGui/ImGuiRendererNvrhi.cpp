#include "ImGuiRendererNvrhi.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/ShaderLibrary.h"

#include <cmath>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// ImDrawVert is pos, uv and col: 8 + 8 + 4 bytes, and the colour is the
		// packed RGBA8 the input layout decodes (10 section 10.1.5).
		constexpr uint32_t VertexStride = 20;
		// The two push constants of ImGui.hlsl: Scale at 0, Translate at 8.
		constexpr uint32_t PushConstantBytes = 16;
		// An entry survives three frames without a use; two frames are in flight,
		// so a texture the GPU may still be reading is never released here.
		constexpr uint32_t CacheAgeLimit = 3;

		// ImTextureID_Invalid is a macro that casts C-style, which -Wold-style-cast
		// rejects in our own code (14-CodeStyle.md), so the value is named here.
		constexpr ImTextureID InvalidTextureID = 0;

		// The next power of two at or above `value`, at least `minimum`. Buffers
		// only ever grow (10 section 10.1.5).
		uint32_t NextPowerOfTwo(uint32_t value, uint32_t minimum)
		{
			uint32_t capacity = minimum;
			while (capacity < value)
			{
				capacity *= 2;
			}
			return capacity;
		}
	} // namespace

	void ImGuiRendererNvrhi::ResetRenderStateMarker(const ImDrawList*, const ImDrawCmd*)
	{
	}

	ImGuiRendererNvrhi::ImGuiRendererNvrhi(nvrhi::IDevice* device, Basalt::ShaderLibrary& shaders) : m_Device(device), m_Shaders(&shaders)
	{
	}

	ImGuiRendererNvrhi::~ImGuiRendererNvrhi()
	{
		Shutdown();
	}

	Result<void> ImGuiRendererNvrhi::Initialize(nvrhi::IFramebuffer* target)
	{
		if (m_Device == nullptr)
		{
			return MakeError(ErrorCode::InvalidState, "the ImGui renderer has no device");
		}

		// The editor's own shader library, not Renderer::GetShaderLibrary(): the
		// editor does not run Renderer::Initialize (01 section 1.6.1 steps 11 and
		// 12 are engine-wide, and the editor's GPU work is its own until the
		// Viewport panel arrives), so the blobs are loaded here.
		m_VertexShader = m_Shaders->Get("Editor/ImGui", "ImGuiVS", nvrhi::ShaderType::Vertex);
		m_PixelShader = m_Shaders->Get("Editor/ImGui", "ImGuiPS", nvrhi::ShaderType::Pixel);
		if (m_VertexShader == nullptr || m_PixelShader == nullptr)
		{
			return MakeError(ErrorCode::DeviceError, "the ImGui shaders are not in the shader library");
		}

		// The three attributes of ImDrawVert, in the order the vertex shader
		// declares them: nvrhi's Vulkan backend numbers SPIR-V locations by this
		// order (06 section 6.4.1).
		nvrhi::VertexAttributeDesc attributes[3];
		attributes[0].name = "POSITION";
		attributes[0].format = nvrhi::Format::RG32_FLOAT;
		attributes[0].offset = 0;
		attributes[0].elementStride = VertexStride;
		attributes[1].name = "TEXCOORD0";
		attributes[1].format = nvrhi::Format::RG32_FLOAT;
		attributes[1].offset = 8;
		attributes[1].elementStride = VertexStride;
		attributes[2].name = "COLOR0";
		attributes[2].format = nvrhi::Format::RGBA8_UNORM;
		attributes[2].offset = 16;
		attributes[2].elementStride = VertexStride;
		m_InputLayout = m_Device->createInputLayout(attributes, 3);
		if (m_InputLayout == nullptr)
		{
			return MakeError(ErrorCode::DeviceError, "createInputLayout failed for the ImGui vertex format");
		}

		std::vector<nvrhi::BindingLayoutItem> bindings;
		bindings.push_back(nvrhi::BindingLayoutItem::Texture_SRV(0));
		bindings.push_back(nvrhi::BindingLayoutItem::Sampler(0));
		bindings.push_back(nvrhi::BindingLayoutItem::PushConstants(0, PushConstantBytes));
		nvrhi::BindingLayoutDesc layoutDescription;
		layoutDescription.visibility = nvrhi::ShaderType::All;
		layoutDescription.registerSpace = 0;
		layoutDescription.registerSpaceIsDescriptorSet = true;
		layoutDescription.bindings = std::move(bindings);
		m_BindingLayout = m_Device->createBindingLayout(layoutDescription);
		if (m_BindingLayout == nullptr)
		{
			return MakeError(ErrorCode::DeviceError, "createBindingLayout failed for the ImGui set");
		}

		nvrhi::SamplerDesc samplerDescription;
		samplerDescription.setAllFilters(true);
		samplerDescription.setAllAddressModes(nvrhi::SamplerAddressMode::ClampToEdge);
		m_Sampler = m_Device->createSampler(samplerDescription);
		if (m_Sampler == nullptr)
		{
			return MakeError(ErrorCode::DeviceError, "createSampler failed for the ImGui atlas");
		}

		for (FrameBuffers& buffers : m_Buffers)
		{
			nvrhi::BufferDesc vertexDescription;
			vertexDescription.debugName = "ImGuiVertices";
			vertexDescription.byteSize = static_cast<size_t>(InitialVertexCapacity) * VertexStride;
			vertexDescription.isVertexBuffer = true;
			vertexDescription.initialState = nvrhi::ResourceStates::VertexBuffer;
			vertexDescription.keepInitialState = true;

			nvrhi::BufferDesc indexDescription;
			indexDescription.debugName = "ImGuiIndices";
			indexDescription.byteSize = static_cast<size_t>(InitialIndexCapacity) * sizeof(ImDrawIdx);
			indexDescription.isIndexBuffer = true;
			indexDescription.initialState = nvrhi::ResourceStates::IndexBuffer;
			indexDescription.keepInitialState = true;

			buffers.Vertices = m_Device->createBuffer(vertexDescription);
			buffers.Indices = m_Device->createBuffer(indexDescription);
			if (buffers.Vertices == nullptr || buffers.Indices == nullptr)
			{
				return MakeError(ErrorCode::DeviceError, "the ImGui vertex or index buffer could not be created");
			}
			buffers.VertexCapacity = InitialVertexCapacity;
			buffers.IndexCapacity = InitialIndexCapacity;
		}

		// The state table of 10 section 10.1.5: no depth, no culling, the
		// scissor on, and alpha blending with a one-minus-alpha source.
		nvrhi::RenderState state;
		state.rasterState.setCullMode(nvrhi::RasterCullMode::None);
		state.rasterState.setScissorEnable(true);
		state.rasterState.setFillMode(nvrhi::RasterFillMode::Solid);
		state.depthStencilState.setDepthTestEnable(false);
		state.depthStencilState.setStencilEnable(false);
		nvrhi::BlendState::RenderTarget blend;
		blend.setBlendEnable(true);
		blend.setSrcBlend(nvrhi::BlendFactor::SrcAlpha);
		blend.setDestBlend(nvrhi::BlendFactor::InvSrcAlpha);
		blend.setBlendOp(nvrhi::BlendOp::Add);
		blend.setSrcBlendAlpha(nvrhi::BlendFactor::One);
		blend.setDestBlendAlpha(nvrhi::BlendFactor::InvSrcAlpha);
		blend.setBlendOpAlpha(nvrhi::BlendOp::Add);
		state.blendState.setRenderTarget(0, blend);

		nvrhi::GraphicsPipelineDesc pipelineDescription;
		pipelineDescription.primType = nvrhi::PrimitiveType::TriangleList;
		pipelineDescription.inputLayout = m_InputLayout;
		pipelineDescription.VS = m_VertexShader;
		pipelineDescription.PS = m_PixelShader;
		pipelineDescription.renderState = state;
		pipelineDescription.addBindingLayout(m_BindingLayout);
		m_PipelineDescription = pipelineDescription;

		if (target != nullptr)
		{
			EnsurePipeline(target);
			if (!m_Pipeline)
			{
				return MakeError(ErrorCode::DeviceError, "the ImGui pipeline could not be created");
			}
		}

		ImGui::GetIO().BackendRendererName = "EngineNvrhi";
		ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
		ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
		ImGui::GetPlatformIO().DrawCallback_ResetRenderState = &ResetRenderStateMarker;
		return {};
	}

	void ImGuiRendererNvrhi::Shutdown()
	{
		if (m_Device == nullptr)
		{
			return;
		}

		// An ImGui-owned texture ImGui no longer references is ours to release;
		// one it still references (RefCount > 1, the atlas) is dropped by ImGui and
		// only the reference this cache holds goes here. An engine texture belongs
		// to its owner (Owned is false), so only the cached handle is released.
		ImVector<ImTextureData*>* textures = &ImGui::GetPlatformIO().Textures;
		for (ImTextureData* texture : *textures)
		{
			if (texture == nullptr || texture->RefCount > 1)
			{
				continue;
			}
			const auto entry = m_Cache.find(texture->TexID);
			if (entry != m_Cache.end())
			{
				entry->second.Texture = nullptr;
				m_Cache.erase(entry);
			}
		}

		for (auto& [id, entry] : m_Cache)
		{
			if (entry.Owned)
			{
				entry.Texture = nullptr;
			}
		}
		m_Cache.clear();
		ImGui::GetPlatformIO().ClearRendererHandlers();
		ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_RendererHasVtxOffset;
		ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_RendererHasTextures;
		ImGui::GetIO().BackendRendererName = nullptr;

		for (FrameBuffers& buffers : m_Buffers)
		{
			buffers.Vertices = nullptr;
			buffers.Indices = nullptr;
			buffers.VertexCapacity = 0;
			buffers.IndexCapacity = 0;
		}
		m_Pipeline = nullptr;
		m_HavePipelineFramebufferInfo = false;
		m_Sampler = nullptr;
		m_BindingLayout = nullptr;
		m_InputLayout = nullptr;
		m_VertexShader = nullptr;
		m_PixelShader = nullptr;
		m_Device = nullptr;
	}

	void ImGuiRendererNvrhi::EnsurePipeline(nvrhi::IFramebuffer* target)
	{
		if (target == nullptr || m_Device == nullptr || !m_InputLayout)
		{
			return;
		}
		const nvrhi::FramebufferInfoEx info = target->getFramebufferInfo();
		if (m_Pipeline && m_HavePipelineFramebufferInfo && info == m_PipelineFramebufferInfo)
		{
			return;
		}
		m_Pipeline = nullptr;
		m_Pipeline = m_Device->createGraphicsPipeline(m_PipelineDescription, info);
		if (m_Pipeline)
		{
			m_PipelineFramebufferInfo = info;
			m_HavePipelineFramebufferInfo = true;
		}
		else
		{
			m_HavePipelineFramebufferInfo = false;
			BS_CORE_ERROR_TAG("Editor", "the ImGui pipeline could not be created for the draw target");
		}
	}

	ImGuiRendererNvrhi::CacheEntry* ImGuiRendererNvrhi::GetOrCreateEntry(ImTextureID id, bool pinned)
	{
		const auto existing = m_Cache.find(id);
		if (existing != m_Cache.end())
		{
			existing->second.LastUsedFrame = m_FrameIndex;
			return &existing->second;
		}
		if (!pinned)
		{
			return nullptr;
		}
		m_Cache.emplace(id, CacheEntry{});
		CacheEntry& entry = m_Cache.find(id)->second;
		entry.Pinned = true;
		entry.LastUsedFrame = m_FrameIndex;
		return &entry;
	}

	void ImGuiRendererNvrhi::ProcessTextureRequests(nvrhi::ICommandList* commandList, const ImDrawData* drawData)
	{
		if (drawData->Textures == nullptr)
		{
			return;
		}

		for (ImTextureData* texture : *drawData->Textures)
		{
			if (texture == nullptr || texture->Status == ImTextureStatus_OK || texture->Status == ImTextureStatus_Destroyed)
			{
				continue;
			}
			if (texture->Width <= 0 || texture->Height <= 0)
			{
				continue;
			}

			// ImGui hands out its own identifiers, so the entry a texture had before
			// this frame is found through the identifier the backend gave it.
			CacheEntry* existing = nullptr;
			if (texture->TexID != InvalidTextureID)
			{
				const auto found = m_Cache.find(texture->TexID);
				if (found != m_Cache.end() && found->second.Texture)
				{
					existing = &found->second;
				}
			}

			// An atlas that is finished with uploads the new glyphs it queued this
			// frame. Anything else -- including a WantUpdates whose texture aged out
			// of the cache -- is (re)created, because a draw command may only ever
			// see a texture this backend has already given an identifier to.
			if (texture->Status == ImTextureStatus_WantUpdates && existing != nullptr)
			{
				// NVRHI writes whole subresources, so the texture is uploaded again
				// rather than through UpdateRect (10 section 10.1.5).
				commandList->writeTexture(existing->Texture, 0, 0, texture->GetPixels(), static_cast<size_t>(texture->GetPitch()));
				existing->LastUsedFrame = m_FrameIndex;
				texture->SetStatus(ImTextureStatus_OK);
				continue;
			}

			if (texture->Status == ImTextureStatus_WantDestroy)
			{
				// Keep it until two frames have passed without a use, so the GPU is
				// never reading a texture ImGui released.
				if (texture->UnusedFrames < static_cast<int>(FramesInFlight))
				{
					continue;
				}
				if (existing != nullptr)
				{
					existing->Texture = nullptr;
				}
				texture->SetTexID(InvalidTextureID);
				texture->SetStatus(ImTextureStatus_Destroyed);
				continue;
			}

			if (texture->Format != ImTextureFormat_RGBA32)
			{
				// The backend uploads RGBA8 only; an Alpha8 atlas is not part of the
				// contract of 10 section 10.1.5.
				BS_CORE_ERROR_TAG("Editor", "an ImGui texture of an unsupported format was skipped");
				continue;
			}

			nvrhi::TextureDesc description;
			description.debugName = "ImGuiTexture";
			description.width = static_cast<uint32_t>(texture->Width);
			description.height = static_cast<uint32_t>(texture->Height);
			description.format = nvrhi::Format::RGBA8_UNORM;
			description.isShaderResource = true;
			description.initialState = nvrhi::ResourceStates::ShaderResource;
			description.keepInitialState = true;

			nvrhi::TextureHandle handle = existing != nullptr ? existing->Texture : m_Device->createTexture(description);
			if (handle == nullptr)
			{
				BS_CORE_ERROR_TAG("Editor", "the ImGui texture could not be created");
				continue;
			}
			commandList->writeTexture(handle, 0, 0, texture->GetPixels(), static_cast<size_t>(texture->GetPitch()));

			const ImTextureID id = static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(handle.Get()));
			CacheEntry& entry = m_Cache[id];
			entry.Texture = handle;
			entry.Pinned = true;
			entry.Owned = true;
			entry.LastUsedFrame = m_FrameIndex;

			nvrhi::BindingSetDesc setDescription;
			setDescription.addItem(nvrhi::BindingSetItem::Texture_SRV(0, handle));
			setDescription.addItem(nvrhi::BindingSetItem::Sampler(0, m_Sampler.Get()));
			// nvrhi declares push constants as a binding of their own, so the set
			// carries the item the layout declares too (06 section 6.4.1).
			setDescription.addItem(nvrhi::BindingSetItem::PushConstants(0, PushConstantBytes));
			nvrhi::BindingSetHandle bindings = m_Device->createBindingSet(setDescription, m_BindingLayout);
			if (!bindings)
			{
				BS_CORE_ERROR_TAG("Editor", "the ImGui texture's binding set could not be created");
				m_Cache.erase(id);
				continue;
			}
			entry.Bindings = bindings;

			texture->SetTexID(id);
			texture->SetStatus(ImTextureStatus_OK);
		}
	}

	void ImGuiRendererNvrhi::EnsureBuffers(size_t vertexCount, size_t indexCount)
	{
		FrameBuffers& buffers = m_Buffers[m_FrameIndex % FramesInFlight];
		const size_t neededVertices = vertexCount * VertexStride;
		const size_t neededIndices = indexCount * sizeof(ImDrawIdx);
		if (neededVertices <= static_cast<size_t>(buffers.VertexCapacity) * VertexStride &&
			neededIndices <= static_cast<size_t>(buffers.IndexCapacity) * sizeof(ImDrawIdx))
		{
			return;
		}

		const uint32_t vertices =
			NextPowerOfTwo(static_cast<uint32_t>(vertexCount), std::max(buffers.VertexCapacity, InitialVertexCapacity));
		const uint32_t indices = NextPowerOfTwo(static_cast<uint32_t>(indexCount), std::max(buffers.IndexCapacity, InitialIndexCapacity));

		nvrhi::BufferDesc vertexDescription;
		vertexDescription.debugName = "ImGuiVertices";
		vertexDescription.byteSize = static_cast<size_t>(vertices) * VertexStride;
		vertexDescription.isVertexBuffer = true;
		vertexDescription.initialState = nvrhi::ResourceStates::VertexBuffer;
		vertexDescription.keepInitialState = true;

		nvrhi::BufferDesc indexDescription;
		indexDescription.debugName = "ImGuiIndices";
		indexDescription.byteSize = static_cast<size_t>(indices) * sizeof(ImDrawIdx);
		indexDescription.isIndexBuffer = true;
		indexDescription.initialState = nvrhi::ResourceStates::IndexBuffer;
		indexDescription.keepInitialState = true;

		nvrhi::BufferHandle newVertices = m_Device->createBuffer(vertexDescription);
		nvrhi::BufferHandle newIndices = m_Device->createBuffer(indexDescription);
		if (newVertices == nullptr || newIndices == nullptr)
		{
			BS_CORE_ERROR_TAG("Editor", "the ImGui buffers could not be grown to {} vertices and {} indices", vertices, indices);
			newVertices = nullptr;
			newIndices = nullptr;
			return;
		}

		buffers.Vertices = nullptr;
		buffers.Indices = nullptr;
		buffers.Vertices = newVertices;
		buffers.Indices = newIndices;
		buffers.VertexCapacity = vertices;
		buffers.IndexCapacity = indices;
	}

	ImTextureID ImGuiRendererNvrhi::GetTextureID(nvrhi::ITexture* texture)
	{
		if (texture == nullptr || m_Device == nullptr)
		{
			return InvalidTextureID;
		}
		const ImTextureID id = static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(texture));
		CacheEntry& entry = m_Cache[id];
		entry.LastUsedFrame = m_FrameIndex;
		if (entry.Bindings)
		{
			return id;
		}
		// An engine texture is already on the GPU; only its binding set is the
		// backend's to make. The cache holds one reference (Owned stays false:
		// the texture's owner releases it), so the entry survives three unused
		// frames and then ages out.
		nvrhi::ITexture* raw = texture;
		nvrhi::BindingSetDesc setDescription;
		setDescription.addItem(nvrhi::BindingSetItem::Texture_SRV(0, raw));
		setDescription.addItem(nvrhi::BindingSetItem::Sampler(0, m_Sampler.Get()));
		setDescription.addItem(nvrhi::BindingSetItem::PushConstants(0, PushConstantBytes));
		entry.Bindings = m_Device->createBindingSet(setDescription, m_BindingLayout);
		if (!entry.Bindings)
		{
			BS_CORE_ERROR_TAG("Editor", "a binding set could not be created for an engine texture shown through ImGui");
			m_Cache.erase(id);
			return InvalidTextureID;
		}
		entry.Texture = raw;
		return id;
	}

	void ImGuiRendererNvrhi::DeclareTextureState(nvrhi::ITexture* texture, nvrhi::ResourceStates priorState)
	{
		if (texture != nullptr)
		{
			m_DeclaredStates[texture] = priorState;
		}
	}

	void ImGuiRendererNvrhi::EndFrame()
	{
		m_DeclaredStates.clear();
		for (auto it = m_Cache.begin(); it != m_Cache.end();)
		{
			CacheEntry& entry = it->second;
			// Section 10.1.5: an entry survives three frames without a use and is
			// released after the fourth, so the age count reaches the limit exactly
			// when the frame that releases it ends.
			const bool aged = !entry.Pinned && m_FrameIndex >= entry.LastUsedFrame + CacheAgeLimit;
			if (aged)
			{
				it = m_Cache.erase(it);
			}
			else
			{
				++it;
			}
		}
		++m_FrameIndex;
	}

	void ImGuiRendererNvrhi::Render(
		nvrhi::ICommandList* commandList, nvrhi::IFramebuffer* target, ImDrawData* drawData, uint32_t width, uint32_t height)
	{
		if (commandList == nullptr || target == nullptr || drawData == nullptr || m_Device == nullptr || !drawData->Valid)
		{
			return;
		}
		const float displayWidth = drawData->DisplaySize.x;
		const float displayHeight = drawData->DisplaySize.y;
		if (displayWidth <= 0.0f || displayHeight <= 0.0f)
		{
			// A minimized window: nothing to draw into (10 section 10.1.5).
			return;
		}
		EnsurePipeline(target);
		if (!m_Pipeline)
		{
			return;
		}

		// The declarations of this frame, before anything samples a texture: a list
		// that has not been told a texture's prior state refuses to bind it at all.
		for (const auto& declared : m_DeclaredStates)
		{
			commandList->beginTrackingTextureState(declared.first, nvrhi::TextureSubresourceSet(), declared.second);
		}

		ProcessTextureRequests(commandList, drawData);

		// Step 2: every list's vertices and indices, concatenated in list order.
		const size_t vertexCount = static_cast<size_t>(drawData->TotalVtxCount);
		const size_t indexCount = static_cast<size_t>(drawData->TotalIdxCount);
		std::vector<ImDrawVert> vertices;
		std::vector<ImDrawIdx> indices;
		vertices.reserve(vertexCount);
		indices.reserve(indexCount);
		for (ImDrawList* list : drawData->CmdLists)
		{
			vertices.insert(vertices.end(), list->VtxBuffer.begin(), list->VtxBuffer.end());
			indices.insert(indices.end(), list->IdxBuffer.begin(), list->IdxBuffer.end());
		}

		const uint32_t frame = m_FrameIndex % FramesInFlight;
		EnsureBuffers(vertexCount, indexCount);
		FrameBuffers& buffers = m_Buffers[frame];
		if (!vertices.empty())
		{
			commandList->writeBuffer(buffers.Vertices, vertices.data(), vertices.size() * sizeof(ImDrawVert));
		}
		if (!indices.empty())
		{
			commandList->writeBuffer(buffers.Indices, indices.data(), indices.size() * sizeof(ImDrawIdx));
		}

		const float framebufferScaleX = drawData->FramebufferScale.x;
		const float framebufferScaleY = drawData->FramebufferScale.y;
		const float targetWidth = static_cast<float>(width);
		const float targetHeight = static_cast<float>(height);

		nvrhi::ViewportState viewport;
		viewport.addViewport(nvrhi::Viewport(targetWidth, targetHeight));

		// The Y flip. NVRHI's Vulkan backend negates every viewport height, so the
		// engine's NDC is Y-up and y = +1 is the top row (06 section 6.1.3), while
		// ImGui's own Y grows downwards from the top of the window. Scale.y is
		// therefore negative and Translate.y starts at +1 (10 section 10.1.5 leaves
		// the sign of the Y axis to the renderer's projection convention; the golden
		// frame test is what pins it).
		struct PushConstants
		{
			float Scale[2];
			float Translate[2];
		} pushConstants{};
		const float scaleOverHeight = 2.0f / displayHeight;
		pushConstants.Scale[0] = 2.0f / displayWidth;
		pushConstants.Scale[1] = -scaleOverHeight;
		pushConstants.Translate[0] = -1.0f - drawData->DisplayPos.x * pushConstants.Scale[0];
		pushConstants.Translate[1] = 1.0f + drawData->DisplayPos.y * pushConstants.Scale[1];

		// A command's offsets are relative to the list it belongs to, so a draw in
		// the concatenated buffer starts after every list before it.
		uint32_t vertexOffset = 0;
		uint32_t indexOffset = 0;
		for (ImDrawList* list : drawData->CmdLists)
		{
			for (const ImDrawCmd& command : list->CmdBuffer)
			{
				if (command.UserCallback != nullptr)
				{
					if (command.UserCallback != &ResetRenderStateMarker)
					{
						command.UserCallback(list, &command);
					}
					continue;
				}

				// Step 3.2: the clip rect in framebuffer pixels, clamped to the
				// target, and nothing to draw when it is empty.
				const float minX = std::max(0.0f, (command.ClipRect.x - drawData->DisplayPos.x) * framebufferScaleX);
				const float minY = std::max(0.0f, (command.ClipRect.y - drawData->DisplayPos.y) * framebufferScaleY);
				const float maxX = std::min(targetWidth, (command.ClipRect.z - drawData->DisplayPos.x) * framebufferScaleX);
				const float maxY = std::min(targetHeight, (command.ClipRect.w - drawData->DisplayPos.y) * framebufferScaleY);
				if (maxX <= minX || maxY <= minY || command.ElemCount == 0)
				{
					continue;
				}

				CacheEntry* entry = GetOrCreateEntry(command.GetTexID(), true);
				if (entry == nullptr || !entry->Bindings)
				{
					BS_CORE_ASSERT(entry != nullptr && entry->Bindings, "an ImGui draw command names a texture the cache does not have");
					// Section 10.1.5 step 3.3: in Release the command is drawn with
					// the atlas texture rather than dropped.
					BS_CORE_ERROR_TAG("Editor", "an ImGui draw command names an unknown texture; drawing it with the atlas");
					const ImFontAtlas* fonts = ImGui::GetIO().Fonts;
					const ImTextureID atlasId = fonts != nullptr && fonts->TexData != nullptr ? fonts->TexData->TexID : InvalidTextureID;
					entry = GetOrCreateEntry(atlasId, true);
					if (entry == nullptr || !entry->Bindings)
					{
						continue;
					}
				}

				nvrhi::GraphicsState state;
				state.setPipeline(m_Pipeline.Get());
				state.setFramebuffer(target);
				state.viewport = viewport;
				state.viewport.addScissorRect(
					nvrhi::Rect(static_cast<int>(minX), static_cast<int>(maxX), static_cast<int>(minY), static_cast<int>(maxY)));
				state.addBindingSet(entry->Bindings.Get());

				nvrhi::VertexBufferBinding vertexBuffer;
				vertexBuffer.setBuffer(buffers.Vertices);
				vertexBuffer.setSlot(0);
				vertexBuffer.setOffset(0);
				state.addVertexBuffer(vertexBuffer);

				nvrhi::IndexBufferBinding indexBuffer;
				indexBuffer.setBuffer(buffers.Indices);
				indexBuffer.setFormat(nvrhi::Format::R16_UINT);
				// IndexBufferBinding::offset has no default member initialiser, so
				// leaving it unset binds a random buffer offset (nvrhi's own struct
				// leaves `Format` and `offset` uninitialised).
				indexBuffer.setOffset(0);
				state.setIndexBuffer(indexBuffer);

				commandList->setGraphicsState(state);
				commandList->setPushConstants(&pushConstants, sizeof(pushConstants));

				nvrhi::DrawArguments arguments;
				arguments.vertexCount = command.ElemCount;
				arguments.instanceCount = 1;
				arguments.startIndexLocation = command.IdxOffset + indexOffset;
				arguments.startVertexLocation = command.VtxOffset + vertexOffset;
				commandList->drawIndexed(arguments);
			}
			vertexOffset += static_cast<uint32_t>(list->VtxBuffer.size());
			indexOffset += static_cast<uint32_t>(list->IdxBuffer.size());
		}
	}
} // namespace Basalt::Editor
