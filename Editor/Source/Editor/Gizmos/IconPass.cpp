#include "IconPass.h"

#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/FrameResources.h"
#include "Basalt/Renderer/PipelineCache.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Entity.h"
#include "Basalt/Scene/Scene.h"

#include <stb_image.h>

#include <cmath>
#include <string>
#include <string_view>

namespace Basalt::Editor
{
	namespace
	{
		// Section 6.12.4's icon size: 32 logical pixels, however far the entity is.
		constexpr float IconPixelSize = 32.0f;
		// The stride of the interleaved stream, which is also what the input layout's
		// offsets are measured against: nvrhi takes offsets in bytes.
		constexpr size_t IconVertexStride = sizeof(IconPass::IconVertex);
		constexpr std::string_view IconDirectory = "engine://Resources/Editor/Icons/";

		[[nodiscard]] std::string_view IconFileName(IconKind kind)
		{
			switch (kind)
			{
				case IconKind::DirectionalLight:
					return "DirectionalLight.png";
				case IconKind::PointLight:
					return "PointLight.png";
				case IconKind::SpotLight:
					return "SpotLight.png";
				case IconKind::Camera:
					return "Camera.png";
				case IconKind::AudioSource:
					return "AudioSource.png";
				case IconKind::Count:
					break;
			}
			return "Camera.png";
		}

		// The tint of one entity's icon: the colour of the light it stands for, or white
		// for everything else (section 6.12.4). Clamped, because an artist unit above 1
		// would tint the icon with a colour the frame cannot show.
		[[nodiscard]] glm::vec4 IconTint(const glm::vec3& colour)
		{
			const glm::vec3 clamped = glm::clamp(colour, glm::vec3(0.0f), glm::vec3(1.0f));
			return glm::vec4(clamped, 1.0f);
		}
	} // namespace

	IconPass::IconPass(Target target, Basalt::VirtualFileSystem& fileSystem) : m_Target(target), m_FileSystem(&fileSystem)
	{
		m_FirstIndex.assign(static_cast<size_t>(IconKind::Count), -1);
	}

	IconPass::~IconPass() = default;

	[[nodiscard]] const char* IconPass::GetName() const
	{
		return m_Target == Target::EntityId ? "IconsId" : "Icons";
	}

	void IconPass::Update(Basalt::Scene& scene, Basalt::RenderScene& renderScene)
	{
		m_Icons.clear();
		// The quads depend on the camera, and a second pass through the frame would
		// otherwise append a second copy of every icon to a buffer that is never read
		// from the start: the pass would grow without bound and draw icons that moved.
		m_Vertices.clear();
		m_Indices.clear();

		// The frame's table and a lookup into it. An entity extraction already gave an id
		// to -- one that draws a mesh -- keeps that id, and the rest are appended in the
		// scene's creation order, which is what makes an icon's id the same every frame.
		// A member, cleared rather than rebuilt: this runs every frame for every icon
		// pass in the viewport, and a map built here would allocate one every time.
		std::unordered_map<UUID, uint32_t>& seen = m_PickIds;
		seen.clear();
		seen.reserve(renderScene.PickIdToEntity.size() * 2);
		for (size_t index = 0; index < renderScene.PickIdToEntity.size(); ++index)
		{
			seen.try_emplace(renderScene.PickIdToEntity[index], static_cast<uint32_t>(index));
		}
		const auto pickIdOf = [&](const Entity& entity)
		{
			const auto found = seen.find(entity.GetUUID());
			if (found != seen.end())
			{
				return found->second;
			}
			if (renderScene.PickIdToEntity.empty())
			{
				// Section 6.4.3 makes index 0 of the table "not pickable", and a scene with
				// nothing draw -- only lights and cameras, the whole case for icons -- has
				// an empty table to begin with, so the placeholder is the pass's to add.
				const UUID invalid(0);
				renderScene.PickIdToEntity.push_back(invalid);
			}
			const uint32_t id = static_cast<uint32_t>(renderScene.PickIdToEntity.size());
			renderScene.PickIdToEntity.push_back(entity.GetUUID());
			seen.emplace(entity.GetUUID(), id);
			return id;
		};

		for (Entity& entity : scene.GetEntitiesInCreationOrder())
		{
			if (!entity.IsValid() || !entity.IsActive())
			{
				continue;
			}

			Icon icon;
			icon.Centre = glm::vec3(scene.GetWorldTransform(entity)[3]);
			icon.Tint = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
			if (const PointLightComponent* point = entity.TryGetComponent<PointLightComponent>(); point != nullptr)
			{
				icon.Kind = IconKind::PointLight;
				icon.Tint = IconTint(point->Color);
			}
			else if (const SpotLightComponent* spot = entity.TryGetComponent<SpotLightComponent>(); spot != nullptr)
			{
				icon.Kind = IconKind::SpotLight;
				icon.Tint = IconTint(spot->Color);
			}
			else if (const DirectionalLightComponent* sun = entity.TryGetComponent<DirectionalLightComponent>(); sun != nullptr)
			{
				icon.Kind = IconKind::DirectionalLight;
				icon.Tint = IconTint(sun->Color);
			}
			else if (entity.HasComponent<CameraComponent>())
			{
				icon.Kind = IconKind::Camera;
			}
			else if (entity.HasComponent<AudioSourceComponent>())
			{
				icon.Kind = IconKind::AudioSource;
			}
			else
			{
				continue;
			}

			icon.PickId = pickIdOf(entity);
			m_Icons.push_back(icon);
		}

		m_GeometryValid = false;
	}

	void IconPass::Execute(nvrhi::ICommandList* commandList, const Basalt::RenderContext& context)
	{
		if (!m_Visible || m_Icons.empty() || commandList == nullptr || context.Device == nullptr || context.Resources == nullptr)
		{
			return;
		}

		const bool entityIdTarget = m_Target == Target::EntityId;
		const uint32_t height = entityIdTarget ? context.InternalSize.y : context.OutputSize.y;
		const glm::uvec2 size = entityIdTarget ? context.InternalSize : context.OutputSize;
		if (height == 0 || size.x == 0 || context.Scene == nullptr || !BuildQuads(*context.Scene, height))
		{
			return;
		}

		nvrhi::BindingLayoutHandle layout = GetLayout(*context.Device);
		nvrhi::ISampler* sampler = GetSampler(*context.Device);
		nvrhi::GraphicsPipelineHandle pipeline = GetPipeline(*context.Device, entityIdTarget);
		nvrhi::IFramebuffer* framebuffer = GetFramebuffer(*context.Device, *context.Resources);
		if (!layout || sampler == nullptr || !pipeline || framebuffer == nullptr)
		{
			return;
		}

		if (!Upload(*context.Device, commandList))
		{
			return;
		}

		nvrhi::ViewportState viewport;
		viewport.addViewportAndScissorRect(nvrhi::Viewport(static_cast<float>(size.x), static_cast<float>(size.y)));

		for (size_t kind = 0; kind < static_cast<size_t>(IconKind::Count); ++kind)
		{
			const int32_t firstIndex = m_FirstIndex[kind];
			if (firstIndex < 0)
			{
				continue;
			}
			const IconKind iconKind = static_cast<IconKind>(kind);
			nvrhi::TextureHandle texture = GetIconTexture(*context.Device, commandList, iconKind);
			nvrhi::ITexture* depth = context.Resources->GetDepth();
			if (!texture || depth == nullptr)
			{
				continue;
			}

			nvrhi::BindingSetDesc description;
			description.addItem(nvrhi::BindingSetItem::Texture_SRV(0, texture.Get()));
			description.addItem(nvrhi::BindingSetItem::Texture_SRV(1, depth));
			description.addItem(nvrhi::BindingSetItem::Sampler(0, sampler));
			nvrhi::BindingSetHandle icons = context.Device->createBindingSet(description, layout);
			if (!icons)
			{
				continue;
			}

			nvrhi::GraphicsState state;
			state.setPipeline(pipeline);
			state.setFramebuffer(framebuffer);
			state.setViewport(viewport);
			nvrhi::VertexBufferBinding vertices;
			vertices.setBuffer(m_VertexBuffer.Get());
			vertices.setSlot(0);
			vertices.setOffset(0);
			state.addVertexBuffer(vertices);
			nvrhi::IndexBufferBinding indices;
			indices.setBuffer(m_IndexBuffer.Get());
			indices.setFormat(nvrhi::Format::R32_UINT);
			indices.setOffset(0);
			state.setIndexBuffer(indices);
			state.addBindingSet(context.ViewBindingSet);
			state.addBindingSet(icons);
			commandList->setGraphicsState(state);
			const Basalt::DrawConstants drawConstants{};
			commandList->setPushConstants(&drawConstants, sizeof(drawConstants));

			// One draw per kind: the quads of a kind are contiguous, and their indices
			// name vertices of the whole buffer, so the run needs no base vertex.
			commandList->drawIndexed(
				nvrhi::DrawArguments().setVertexCount(static_cast<uint32_t>(6)).setStartIndexLocation(static_cast<uint32_t>(firstIndex)));
		}
	}

	void IconPass::OnResize(uint32_t internalWidth, uint32_t internalHeight, uint32_t outputWidth, uint32_t outputHeight)
	{
		(void)internalWidth;
		(void)internalHeight;
		(void)outputWidth;
		(void)outputHeight;
		m_Framebuffer = nullptr;
	}

	bool IconPass::BuildQuads(const Basalt::RenderScene& renderScene, uint32_t outputHeight)
	{
		if (m_Icons.empty() || outputHeight == 0)
		{
			return false;
		}
		if (m_GeometryValid)
		{
			return !m_Vertices.empty();
		}

		// The camera basis: the rows of a view matrix are its axes in world space, and the
		// quad is built from them, which is what makes it face the camera.
		const glm::mat4 view = renderScene.Camera.View;
		const glm::vec3 right(view[0][0], view[1][0], view[2][0]);
		const glm::vec3 up(view[0][1], view[1][1], view[2][1]);
		const float halfFieldOfView = glm::clamp(renderScene.Camera.VerticalFov, 0.001f, 3.140f) * 0.5f;
		const float tangent = std::tan(halfFieldOfView);

		for (int32_t kind = 0; kind < static_cast<int32_t>(IconKind::Count); ++kind)
		{
			m_FirstIndex[static_cast<size_t>(kind)] = -1;
		}

		for (const Icon& icon : m_Icons)
		{
			const float distance = std::max(0.001f, glm::length(icon.Centre - renderScene.Camera.Position));
			// 32 pixels of a frame `outputHeight` pixels tall are this much of the field of
			// view, and at this distance that is this many world metres. The same on both
			// axes: a square in pixels is a square in world metres however the frame is
			// shaped, because the projection's aspect divides the two the same way.
			const float half = (IconPixelSize / static_cast<float>(outputHeight)) * distance * tangent;
			const int32_t firstVertex = static_cast<int32_t>(m_Vertices.size());
			const int32_t firstIndex = static_cast<int32_t>(m_Indices.size());
			m_FirstIndex[static_cast<size_t>(icon.Kind)] = firstIndex;

			const glm::vec3 corners[4] = { icon.Centre - right * half - up * half, //
				icon.Centre + right * half - up * half,                            //
				icon.Centre + right * half + up * half,                            //
				icon.Centre - right * half + up * half };
			// v = 0 is the icon's first row, which is its top: the corner the camera's up
			// points at.
			const float uvs[4][2] = {
				{ 0.0f, 1.0f },
                { 1.0f, 1.0f },
                { 1.0f, 0.0f },
                { 0.0f, 0.0f }
			};
			for (uint32_t corner = 0; corner < 4; ++corner)
			{
				m_Vertices.push_back(IconVertex{ .Position = corners[corner],
					.U = uvs[corner][0],
					.V = uvs[corner][1],
					.Colour = icon.Tint,
					.PickId = static_cast<float>(icon.PickId) });
			}
			m_Indices.push_back(static_cast<uint32_t>(firstVertex));
			m_Indices.push_back(static_cast<uint32_t>(firstVertex + 1));
			m_Indices.push_back(static_cast<uint32_t>(firstVertex + 2));
			m_Indices.push_back(static_cast<uint32_t>(firstVertex));
			m_Indices.push_back(static_cast<uint32_t>(firstVertex + 2));
			m_Indices.push_back(static_cast<uint32_t>(firstVertex + 3));
		}

		m_GeometryValid = true;
		return !m_Vertices.empty();
	}

	bool IconPass::Upload(nvrhi::IDevice& device, nvrhi::ICommandList* commandList)
	{
		const size_t vertexBytes = m_Vertices.size() * IconVertexStride;
		const size_t indexBytes = m_Indices.size() * sizeof(uint32_t);

		if (!m_VertexBuffer || m_VertexBuffer->getDesc().byteSize < vertexBytes)
		{
			nvrhi::BufferDesc description;
			description.byteSize = vertexBytes;
			description.isVertexBuffer = true;
			description.initialState = nvrhi::ResourceStates::Common;
			description.debugName = "IconVertices";
			m_VertexBuffer = device.createBuffer(description);
		}
		if (!m_IndexBuffer || m_IndexBuffer->getDesc().byteSize < indexBytes)
		{
			nvrhi::BufferDesc description;
			description.byteSize = indexBytes;
			description.isIndexBuffer = true;
			description.initialState = nvrhi::ResourceStates::Common;
			description.debugName = "IconIndices";
			m_IndexBuffer = device.createBuffer(description);
		}
		if (!m_VertexBuffer || !m_IndexBuffer)
		{
			BS_CORE_ERROR_TAG("Editor", "the icon vertex buffers could not be created");
			return false;
		}

		// Every frame, because the frame's command list has never seen these buffers and
		// refuses a write it cannot place in the order of their states.
		commandList->beginTrackingBufferState(m_VertexBuffer.Get(), nvrhi::ResourceStates::Common);
		commandList->beginTrackingBufferState(m_IndexBuffer.Get(), nvrhi::ResourceStates::Common);
		commandList->writeBuffer(m_VertexBuffer.Get(), m_Vertices.data(), vertexBytes);
		commandList->writeBuffer(m_IndexBuffer.Get(), m_Indices.data(), indexBytes);
		return true;
	}

	nvrhi::ISampler* IconPass::GetSampler(nvrhi::IDevice& device)
	{
		if (m_Sampler)
		{
			return m_Sampler.Get();
		}
		// Linear and clamped, and the pass's own: an icon is drawn at the size it was made
		// for but not exactly -- a camera at a fractional position samples it between
		// texels -- and none of the view set's four samplers is one for this.
		nvrhi::SamplerDesc description;
		description.setMinFilter(true);
		description.setMagFilter(true);
		description.setMipFilter(false);
		description.setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);
		m_Sampler = device.createSampler(description);
		if (!m_Sampler)
		{
			BS_CORE_ERROR_TAG("Editor", "the icon sampler could not be created");
			return nullptr;
		}
		return m_Sampler.Get();
	}

	nvrhi::TextureHandle IconPass::GetIconTexture(nvrhi::IDevice& device, nvrhi::ICommandList* commandList, IconKind kind)
	{
		const size_t index = static_cast<size_t>(kind);
		if (index >= m_Textures.size())
		{
			return nullptr;
		}
		if (m_Textures[index])
		{
			return m_Textures[index];
		}

		// The icon is engine content, so it is read through the engine scheme and not
		// through the asset pipeline: an icon that has to be imported before the viewport
		// can show it is an icon that is missing the first time a scene opens.
		const std::string path = std::string(IconDirectory) + std::string(IconFileName(kind));
		const Result<std::vector<uint8_t>> bytes = m_FileSystem->ReadBytes(path);
		if (bytes.IsError())
		{
			BS_CORE_WARN_TAG("Editor", "the icon {} could not be read: {}", path, bytes.GetError().Message);
			return nullptr;
		}
		const std::vector<uint8_t>& file = bytes.GetValue();

		int width = 0;
		int height = 0;
		int channels = 0;
		stbi_uc* decoded = stbi_load_from_memory(file.data(), static_cast<int>(file.size()), &width, &height, &channels, 4);
		if (decoded == nullptr)
		{
			BS_CORE_WARN_TAG("Editor", "the icon {} could not be decoded", path);
			return nullptr;
		}

		nvrhi::TextureDesc description;
		description.width = static_cast<uint32_t>(width);
		description.height = static_cast<uint32_t>(height);
		// Section 6.12.4's RGBA8 sRGB: the sampler decodes it, the tint is linear, and the
		// shader encodes the product before it writes the frame.
		description.format = nvrhi::Format::SRGBA8_UNORM;
		description.isShaderResource = true;
		description.debugName = std::string("Icon_") + std::string(IconFileName(kind));
		// Where the image ends up, so that the frame's command list -- a fresh tracker
		// every frame -- knows the state of an image it has never seen: NVRHI seeds a new
		// command list from this descriptor's initial state, and without it the frame's
		// first bind reports an unknown prior state. The upload list below writes the
		// pixels before any frame samples them, and both go to one queue in order.
		description.keepInitialState = true;
		description.initialState = nvrhi::ResourceStates::ShaderResource;
		m_Textures[index] = device.createTexture(description);
		if (!m_Textures[index])
		{
			stbi_image_free(decoded);
			BS_CORE_ERROR_TAG("Editor", "the GPU refused the icon texture {}", path);
			return nullptr;
		}

		// The pixels go in through a command list of their own, submitted here and ahead of
		// the frame's: the frame's list is already open, and a write into it would be
		// placed in the middle of the order of states it has recorded. The two lists go to
		// one queue, so the queue runs the upload first, and the frame's list is then told
		// the image is already where the upload left it rather than transitioning an image
		// it has never seen.
		const nvrhi::TextureSubresourceSet entire(0, 1, 0, 1);
		nvrhi::CommandListHandle upload = device.createCommandList();
		upload->open();
		upload->beginTrackingTextureState(m_Textures[index].Get(), entire, nvrhi::ResourceStates::Common);
		upload->writeTexture(m_Textures[index].Get(), 0, 0, decoded, static_cast<size_t>(width) * 4u);
		upload->setTextureState(m_Textures[index].Get(), entire, nvrhi::ResourceStates::ShaderResource);
		upload->close();
		device.executeCommandList(upload);
		(void)commandList;
		stbi_image_free(decoded);
		return m_Textures[index];
	}

	nvrhi::GraphicsPipelineHandle IconPass::GetPipeline(nvrhi::IDevice& device, bool entityIdTarget)
	{
		Basalt::PipelineCache* pipelines = Basalt::Renderer::GetPipelineCache();
		Basalt::ShaderLibrary* shaders = Basalt::Renderer::GetShaderLibrary();
		if (pipelines == nullptr || shaders == nullptr)
		{
			return nullptr;
		}

		// The file name carries no extension: ShaderLibrary::Get looks up
		// engine://Shaders/Editor/Icons_IconsVS.spirv, which the EditorShaders target
		// builds from Editor/Shaders/Icons.hlsl.
		constexpr std::string_view file = "Editor/Icons";
		const std::vector<Basalt::ShaderDefine> defines{
			{ .Name = "ID_PASS", .Value = entityIdTarget ? 1 : 0 }
		};
		nvrhi::ShaderHandle vertexShader = shaders->Get(file, "IconsVS", nvrhi::ShaderType::Vertex);
		nvrhi::ShaderHandle pixelShader = shaders->Get(file, "IconsPS", nvrhi::ShaderType::Pixel, defines);
		// Section 6.16: a missing blob skips the pass rather than failing the frame. The
		// cache logs once per key, so this stays quiet.
		if (vertexShader == nullptr || pixelShader == nullptr)
		{
			return nullptr;
		}

		nvrhi::FramebufferInfo framebufferInfo;
		framebufferInfo.colorFormats.push_back(entityIdTarget ? nvrhi::Format::R32_UINT : nvrhi::Format::RGBA8_UNORM);
		if (entityIdTarget)
		{
			framebufferInfo.depthFormat = nvrhi::Format::D32;
		}

		nvrhi::RenderState state;
		if (entityIdTarget)
		{
			// Section 6.12.1: the depth test the entity ID pass runs, so an icon behind
			// geometry is not pickable through it. Reversed-Z, so GreaterOrEqual is "in
			// front of what is already there".
			state.depthStencilState.setDepthTestEnable(true);
			state.depthStencilState.setDepthWriteEnable(false);
			state.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
		}
		else
		{
			// The visible draw has no depth attachment -- the frame's depth is at the
			// internal resolution and Output is not -- so its shader tests the depth.
			state.depthStencilState.setDepthTestEnable(false);
			state.depthStencilState.setDepthWriteEnable(false);
			// Section 6.12.4's icon is art with transparent corners over the frame it is
			// drawn on, so it blends the way the grid does: writing the quad would put a
			// square of the frame's own background where the icon's corners are.
			state.blendState.setRenderTarget(0,
				nvrhi::BlendState::RenderTarget()
					.enableBlend()
					.setSrcBlend(nvrhi::BlendFactor::SrcAlpha)
					.setDestBlend(nvrhi::BlendFactor::OneMinusSrcAlpha)
					.setSrcBlendAlpha(nvrhi::BlendFactor::One)
					.setDestBlendAlpha(nvrhi::BlendFactor::OneMinusSrcAlpha));
		}
		// A camera-facing quad has a front and a back only by construction, and a wrong
		// winding would show nothing at all rather than a mirrored icon.
		state.rasterState.setCullMode(nvrhi::RasterCullMode::None);

		Basalt::GraphicsPipelineKey key;
		key.VertexShader = vertexShader;
		key.PixelShader = pixelShader;
		key.InputLayout = GetInputLayout(device);
		key.Topology = nvrhi::PrimitiveType::TriangleList;
		key.State = state;
		key.BindingLayouts = { Basalt::Renderer::GetViewSetLayout(), GetLayout(device) };
		key.FramebufferInfo = framebufferInfo;
		return pipelines->GetGraphics(key);
	}

	nvrhi::InputLayoutHandle IconPass::GetInputLayout(nvrhi::IDevice& device)
	{
		if (m_InputLayout)
		{
			return m_InputLayout;
		}
		// The order the attributes are listed here is the order the shader declares its
		// inputs in, and nvrhi's Vulkan backend numbers the SPIR-V locations by this order
		// (the comment on section 6.4.1's input layouts in Renderer.cpp).
		nvrhi::VertexAttributeDesc attributes[4];
		attributes[0].name = "POSITION";
		attributes[0].format = nvrhi::Format::RGB32_FLOAT;
		attributes[0].offset = 0;
		attributes[0].elementStride = IconVertexStride;
		attributes[1].name = "TEXCOORD0";
		attributes[1].format = nvrhi::Format::RG32_FLOAT;
		attributes[1].offset = offsetof(IconVertex, U);
		attributes[1].elementStride = IconVertexStride;
		attributes[2].name = "COLOR0";
		attributes[2].format = nvrhi::Format::RGBA32_FLOAT;
		attributes[2].offset = offsetof(IconVertex, Colour);
		attributes[2].elementStride = IconVertexStride;
		attributes[3].name = "PICKID0";
		attributes[3].format = nvrhi::Format::R32_FLOAT;
		attributes[3].offset = offsetof(IconVertex, PickId);
		attributes[3].elementStride = IconVertexStride;
		m_InputLayout = device.createInputLayout(attributes, 4);
		if (!m_InputLayout)
		{
			BS_CORE_ERROR_TAG("Editor", "the icon input layout could not be created");
		}
		return m_InputLayout;
	}

	nvrhi::BindingLayoutHandle IconPass::GetLayout(nvrhi::IDevice& device)
	{
		if (m_Layout)
		{
			return m_Layout;
		}
		nvrhi::BindingLayoutDesc description;
		description.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0));
		description.addItem(nvrhi::BindingLayoutItem::Texture_SRV(1));
		description.addItem(nvrhi::BindingLayoutItem::Sampler(0));
		// Set 1 of section 6.3.6's space, and the pixel stage is the only reader: the icon's
		// vertex stage reads the view set alone.
		description.visibility = nvrhi::ShaderType::Pixel;
		description.registerSpace = 1;
		description.registerSpaceIsDescriptorSet = true;
		m_Layout = device.createBindingLayout(description);
		if (!m_Layout)
		{
			BS_CORE_ERROR_TAG("Editor", "the icon layout could not be created");
		}
		return m_Layout;
	}

	nvrhi::IFramebuffer* IconPass::GetFramebuffer(nvrhi::IDevice& device, const Basalt::FrameResources& resources)
	{
		if (m_Framebuffer)
		{
			return m_Framebuffer.Get();
		}
		const bool entityIdTarget = m_Target == Target::EntityId;
		nvrhi::ITexture* colour = entityIdTarget ? resources.GetEntityId() : resources.GetOutput();
		if (colour == nullptr || (entityIdTarget && resources.GetDepth() == nullptr))
		{
			return nullptr;
		}
		nvrhi::FramebufferDesc description;
		description.addColorAttachment(colour);
		if (entityIdTarget)
		{
			description.setDepthAttachment(resources.GetDepth());
		}
		m_Framebuffer = device.createFramebuffer(description);
		if (!m_Framebuffer)
		{
			BS_CORE_ERROR_TAG("Editor", "the icon framebuffer could not be created");
			return nullptr;
		}
		return m_Framebuffer.Get();
	}
} // namespace Basalt::Editor
