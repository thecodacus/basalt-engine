// The offscreen renderer behind the content browser's thumbnails, docs/design/
// 10-Editor.md section 10.3.5.

#include "ThumbnailRenderer.h"

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Asset/Prefab.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Math/Projection.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Entity.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Scene/TransformSystem.h"
#include "EditorAssetManager.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nvrhi/nvrhi.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace Basalt::Editor
{
	namespace
	{
		// Section 10.3.5's framing camera: 30 degrees of yaw about +Y and -20 of
		// pitch, which puts it above and in front of the asset and tilts it down onto
		// the asset.
		constexpr float CameraYawDegrees = 30.0f;
		constexpr float CameraPitchDegrees = -20.0f;
		// The camera's vertical field of view. The thumbnail is square, so the same
		// field fits both axes and one distance frames the asset in both.
		constexpr float CameraFieldOfViewDegrees = 60.0f;
		// The sphere around the asset covers this much of the frame: the margin is what
		// keeps a mesh whose bounds are looser than its silhouette from touching an
		// edge.
		constexpr float FrameMargin = 1.15f;
		// An asset with no bounds at all -- an empty scene, a mesh with a degenerate
		// box -- is framed as a one-metre cube.
		constexpr float DefaultRadius = 0.5f;
		// Section 6.6.1: the renderer refuses a frame below 64x64.
		constexpr uint32_t MinimumSize = 64;
		// Linear grey added to every surface, so a face the key light misses is dark
		// rather than black.
		constexpr float AmbientFloor = 0.04f;
	} // namespace

	ThumbnailRenderer::ThumbnailRenderer(GraphicsDevice* device) : m_Device(device)
	{
	}

	ThumbnailRenderer::~ThumbnailRenderer() = default;

	bool ThumbnailRenderer::CanRender(AssetType type)
	{
		switch (type)
		{
			case AssetType::Mesh:
			case AssetType::Material:
			// A model file imports into a prefab (section 4.4.4), so the model and the
			// model prefab are the prefab case; a scene asset is not one of section
			// 10.3.5's rendered types -- the browser shows a scene with a fixed icon.
			case AssetType::Prefab:
			case AssetType::EnvironmentMap:
				return true;
			default:
				return false;
		}
	}

	bool ThumbnailRenderer::BuildScene(EditorAssetManager& assets, const AssetMetadata& metadata, Scene& scene)
	{
		switch (metadata.Type)
		{
			case AssetType::Mesh:
			{
				const Ref<Mesh> mesh = assets.GetAsset<Mesh>(metadata.Handle);
				if (mesh == nullptr) return false;

				Entity entity = scene.CreateEntity("Thumbnail");
				entity.GetOrAddComponent<TransformComponent>();
				MeshComponent& component = entity.GetOrAddComponent<MeshComponent>();
				component.Mesh = metadata.Handle;
				// Left empty on purpose: section 4.4.4 says an empty list draws the mesh
				// with its own default materials, which is what a mesh's thumbnail is.
				component.Materials = mesh->GetDefaultMaterials();
				return true;
			}
			case AssetType::Material:
			{
				const Ref<Material> material = assets.GetAsset<Material>(metadata.Handle);
				if (material == nullptr) return false;

				Entity entity = scene.CreateEntity("Thumbnail");
				entity.GetOrAddComponent<TransformComponent>();
				MeshComponent& component = entity.GetOrAddComponent<MeshComponent>();
				// A material has no geometry of its own, so it is drawn on the built-in
				// sphere: the shape a roughness or a normal map is judged by, and the shape
				// every material preview in section 10.3.5 shows.
				component.Mesh = AssetHandle(BuiltinAssets::MeshSphere);
				component.Materials = { metadata.Handle };
				return true;
			}
			case AssetType::Prefab:
			{
				const Ref<Prefab> prefab = assets.GetAsset<Prefab>(metadata.Handle);
				if (prefab == nullptr) return false;

				const Json::Document& document = prefab->GetDocument();
				if (!document.contains("Entities") || !document["Entities"].is_array() || document["Entities"].empty())
				{
					// The empty prefab of section 4.9: nothing to draw, so the browser
					// falls back to the type's icon.
					return false;
				}

				// Section 5.6.3's instantiation is what a prefab placed in a scene runs,
				// and it is built on this same call (section 5.5.3 step 3): a thumbnail
				// needs the entities and nothing else, so it does not go through the
				// scene's copy rules.
				const Result<std::vector<Entity>> instantiated = SceneSerializer::DeserializeEntities(document["Entities"], scene);
				return instantiated.IsOk() && !instantiated.GetValue().empty();
			}
			case AssetType::EnvironmentMap:
				// The sky is the whole picture: no geometry, and Frame turns the skybox on.
				return true;
			default:
				return false;
		}
	}

	bool ThumbnailRenderer::GatherBounds(EditorAssetManager& assets, Scene& scene, glm::vec3& centre, float& radius)
	{
		glm::vec3 minimum(std::numeric_limits<float>::max());
		glm::vec3 maximum(std::numeric_limits<float>::lowest());
		bool found = false;

		// Non-const: Entity::IsActive is not const, and the vector is a temporary the
		// range loop keeps alive for its length.
		for (Entity& entity : scene.GetEntitiesInCreationOrder())
		{
			if (!entity.IsValid() || !entity.IsActive() || !entity.HasComponent<MeshComponent>()) continue;
			const MeshComponent& component = entity.GetComponent<MeshComponent>();
			const Ref<Mesh> mesh = assets.GetAsset<Mesh>(component.Mesh);
			if (mesh == nullptr) continue;

			// The mesh's own box in world space: its eight corners through the entity's
			// transform, unioned. Exact for an unrotated entity and conservative for a
			// rotated one, which is all a thumbnail's framing needs.
			const glm::mat4 world = scene.GetWorldTransform(entity);
			const AABB& bounds = mesh->GetBounds();
			for (int corner = 0; corner < 8; ++corner)
			{
				const glm::vec3 local((corner & 1) != 0 ? bounds.Max.x : bounds.Min.x, (corner & 2) != 0 ? bounds.Max.y : bounds.Min.y,
					(corner & 4) != 0 ? bounds.Max.z : bounds.Min.z);
				const glm::vec4 rotated = world * glm::vec4(local, 1.0f);
				minimum = glm::min(minimum, glm::vec3(rotated));
				maximum = glm::max(maximum, glm::vec3(rotated));
				found = true;
			}
		}

		if (!found) return false;

		centre = (minimum + maximum) * 0.5f;
		radius = std::max(0.01f, glm::length(maximum - centre));
		return true;
	}

	bool ThumbnailRenderer::EnsureRenderer(EditorAssetManager& assets, uint32_t size)
	{
		if (m_Device == nullptr) return false;
		if (m_Renderer != nullptr && m_RendererSize == size) return true;

		SceneRendererSpecification specification;
		specification.DebugName = "Thumbnail";
		specification.OutputWidth = size;
		specification.OutputHeight = size;
		// Section 10.3.5 renders offscreen: nothing presents this frame, the pixels
		// are read back and thrown away.
		specification.PresentToBackbuffer = false;

		m_Renderer = std::make_unique<SceneRenderer>(*m_Device, assets, specification);
		m_RendererSize = size;
		return true;
	}

	nvrhi::IStagingTexture* ThumbnailRenderer::GetStaging(uint32_t size)
	{
		if (m_Staging != nullptr && m_StagingSize == size) return m_Staging;

		nvrhi::TextureDesc description;
		description.setDebugName("ThumbnailReadback");
		description.setWidth(size);
		description.setHeight(size);
		description.setFormat(nvrhi::Format::RGBA8_UNORM);
		m_Staging = m_Device->GetDevice()->createStagingTexture(description, nvrhi::CpuAccessMode::Read);
		m_StagingSize = m_Staging != nullptr ? size : 0;
		return m_Staging;
	}

	bool ThumbnailRenderer::Begin(EditorAssetManager& assets, const AssetMetadata& metadata, uint32_t size)
	{
		if (m_Device == nullptr || size < MinimumSize || !CanRender(metadata.Type)) return false;
		if (m_Pending) return false;

		Scene scene;
		if (!BuildScene(assets, metadata, scene)) return false;

		// Section 10.3.5's camera and lighting, on the camera entity: section 6.4.3
		// reads a scene's post-process from the entity that holds its camera.
		glm::vec3 centre{ 0.0f, 0.0f, 0.0f };
		float radius = DefaultRadius;
		if (!GatherBounds(assets, scene, centre, radius))
		{
			if (metadata.Type != AssetType::EnvironmentMap)
			{
				// Nothing in the asset draws: section 4.9's empty prefab is one entity with
				// no components, and a prefab whose meshes are all missing lands here too.
				// An empty grey square would be indistinguishable from a render that failed,
				// so the asset gets no thumbnail and the browser draws its type's icon.
				return false;
			}
			// An environment map: the sky is the content, the camera sits at the origin and
			// sees it in every direction, so where it stands does not matter.
			centre = glm::vec3(0.0f);
			radius = DefaultRadius;
		}

		const float yaw = glm::radians(CameraYawDegrees);
		const float pitch = glm::radians(CameraPitchDegrees);
		const glm::vec3 direction(std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch));
		// A sphere of this radius fills the vertical field of view at radius / sin(fov/2),
		// and the thumbnail is square, so the same distance frames it in both.
		const float distance = std::max(0.25f, radius / std::sin(glm::radians(CameraFieldOfViewDegrees * 0.5f)) * FrameMargin);
		const glm::mat4 view = Math::LookAt(centre - direction * distance, centre, glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::mat4 cameraWorld = glm::inverse(view);

		Entity cameraEntity = scene.CreateEntity("ThumbnailCamera");
		TransformComponent& transform = cameraEntity.GetOrAddComponent<TransformComponent>();
		transform.Translation = glm::vec3(cameraWorld[3]);
		transform.Rotation = glm::quat_cast(glm::mat3(cameraWorld));

		CameraComponent& camera = cameraEntity.GetOrAddComponent<CameraComponent>();
		camera.Primary = true;
		camera.FieldOfView = CameraFieldOfViewDegrees;
		// Around the asset and no further: the near plane has to clear the front of the
		// bounding sphere, the far plane the back of it.
		camera.NearClip = std::max(0.01f, distance - radius * 2.0f);
		camera.FarClip = distance + radius * 8.0f + 10.0f;
		// The clear colour is left at the component's own grey: with no skybox drawn
		// (section 6.4.3) it is the background of the thumbnail, and that grey is the
		// editor's panel grey, so a hole in a mesh reads as a hole rather than as the
		// void.

		SkyLightComponent& sky = cameraEntity.GetOrAddComponent<SkyLightComponent>();
		sky.Environment = AssetHandle(BuiltinAssets::EnvironmentDefaultSky);
		// Section 10.3.5 lights the asset by the default sky. The sky itself is the
		// background of an environment map's thumbnail and of nothing else's.
		sky.ShowSkybox = metadata.Type == AssetType::EnvironmentMap;

		// Section 10.3.5 lights a thumbnail by the default sky, and that asset is the
		// error asset in this build: section 4.9 registers it until its HDRI import
		// lands, so it holds no radiance and a metal/roughness material lit by it alone
		// is black. The sky stays -- it starts contributing the moment the asset has
		// content -- and one directional key light joins it, which is what makes the
		// thumbnail a picture of the asset today.
		const glm::vec3 cameraRight = glm::normalize(glm::cross(direction, glm::vec3(0.0f, 1.0f, 0.0f)));
		// Behind the camera and above it, turned slightly to one side: every face the
		// camera can see gets light, and the turn is what keeps the two side faces from
		// shading identically.
		const glm::vec3 keyDirection = glm::normalize(-direction + glm::vec3(0.0f, 0.7f, 0.0f) + cameraRight * 0.35f);
		const glm::vec3 keyRight = glm::normalize(glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), keyDirection));
		const glm::mat3 keyBasis(keyRight, glm::cross(keyDirection, keyRight), keyDirection);
		Entity keyEntity = scene.CreateEntity("KeyLight");
		keyEntity.GetOrAddComponent<TransformComponent>().Rotation = glm::quat_cast(keyBasis);
		DirectionalLightComponent& key = keyEntity.GetOrAddComponent<DirectionalLightComponent>();
		// The intensity of a scene's own sun, and no shadows: a thumbnail has no floor to
		// cast onto, and a cascade fit for a one-metre asset is work for nothing.
		key.Intensity = 3.0f;
		key.CastShadows = false;

		PostProcessComponent& postProcess = cameraEntity.GetOrAddComponent<PostProcessComponent>();
		// A thumbnail is a reference image rather than a photograph: a fixed exposure and
		// no bloom, ambient occlusion or anti-aliasing, so the same asset always renders
		// the same pixels whatever the scene's own settings say.
		postProcess.Exposure = ExposureMode::Manual;
		postProcess.ManualExposure = 0.0f;
		postProcess.Bloom = false;
		postProcess.AmbientOcclusion = false;
		postProcess.AntiAliasing = AntiAliasingMode::None;
		postProcess.Vignette = 0.0f;

		if (!EnsureRenderer(assets, size)) return false;

		TransformSystem::Update(scene);
		RenderScene renderScene;
		scene.BuildRenderScene(renderScene, &assets, size, size);
		// A thumbnail is drawn on the editor's own background, not in a room: the ambient
		// floor keeps a face turned away from the key light from going to pure black, and
		// it is set here rather than in the scene because section 6.4.3 leaves it black
		// until ProjectSettings lands (NOTE at the ambient colour of SceneExtraction).
		renderScene.Environment.AmbientColor = glm::vec3(AmbientFloor);
		m_Renderer->Render(renderScene);

		nvrhi::ITexture* output = m_Renderer->GetOutput();
		nvrhi::IStagingTexture* staging = GetStaging(size);
		if (output == nullptr || staging == nullptr) return false;

		// The copy of this frame's output, on a command list of its own: the render above
		// executed its own list, so both submissions ride the same queue in order and the
		// copy sees the frame.
		const nvrhi::CommandListHandle commandList = m_Device->GetDevice()->createCommandList();
		if (commandList == nullptr) return false;
		commandList->open();
		// This list has never seen Output, so it has to say what state it is in: a render
		// target the output pass wrote (06-Renderer.md section 6.6.9).
		commandList->beginTrackingTextureState(output, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::Common);
		commandList->copyTexture(staging, nvrhi::TextureSlice(), output, nvrhi::TextureSlice());
		commandList->close();
		m_Device->GetDevice()->executeCommandList(commandList);

		m_StagingSize = size;
		m_Pending = true;
		m_FramesWaiting = 0;
		return true;
	}

	bool ThumbnailRenderer::End(uint32_t size, std::vector<uint8_t>& pixels)
	{
		if (!m_Pending) return false;

		++m_FramesWaiting;
		if (m_FramesWaiting < FramesUntilReadable) return false;

		m_Pending = false;
		if (m_Staging == nullptr || size != m_StagingSize) return false;

		// Section 6.12.2 step 3: the copy has run two frames ago, and this makes it
		// certain rather than likely.
		m_Device->GetDevice()->waitForIdle();

		size_t rowPitch = 0;
		void* mapped = m_Device->GetDevice()->mapStagingTexture(m_Staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch);
		if (mapped == nullptr) return false;

		pixels.resize(static_cast<size_t>(size) * size * 4);
		const uint8_t* source = static_cast<const uint8_t*>(mapped);
		for (uint32_t row = 0; row < size; ++row)
		{
			std::memcpy(&pixels[static_cast<size_t>(row) * size * 4], source + row * rowPitch, static_cast<size_t>(size) * 4);
		}
		// The output pass stores luminance in alpha (06-Renderer.md section 6.6.9's
		// tonemap writes float4(sRGB, luminance)), and a thumbnail is an opaque picture
		// the ImGui backend blends over a panel: a dark thumbnail drawn with that alpha
		// would be nearly invisible.
		for (size_t offset = 3; offset < pixels.size(); offset += 4)
		{
			pixels[offset] = 255;
		}
		m_Device->GetDevice()->unmapStagingTexture(m_Staging);
		return true;
	}

} // namespace Basalt::Editor
