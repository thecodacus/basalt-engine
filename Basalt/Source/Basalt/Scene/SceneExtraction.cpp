// Scene::BuildRenderScene, docs/design/06-Renderer.md section 6.4.4.
//
// Extraction, in its own translation unit because it is the one place the ECS
// and the asset registry meet the renderer's data: it walks components,
// resolves handles and clamps every field, and hands the result over as plain
// data so that no pass ever has to touch the registry (section 6.1.6).
//
// The rules of section 6.4.4 are followed step by step, in order, so a reader
// comparing this with the specification finds them in the same sequence.

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/EnvironmentMap.h"
#include "Basalt/Asset/Font.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Math/Projection.h"
#include "Basalt/Scene/Scene.h"

#include <glm/gtc/matrix_inverse.hpp>

#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace Basalt
{
	namespace
	{
		constexpr float DegreesToRadiansFactor = 3.14159265358979323846f / 180.0f;

		// The world matrix with its scale removed, so that View is a rigid
		// transform: an inverted scale would flip the frustum and the culler
		// would reject everything (section 6.4.4 step 1).
		glm::mat4 StripScale(const glm::mat4& world)
		{
			glm::mat4 rigid = world;
			for (int axis = 0; axis < 3; ++axis)
			{
				const glm::vec3 basis(rigid[axis]);
				const float length = glm::length(basis);
				// A degenerate axis carries no rotation; leaving it zeroed keeps
				// the matrix finite instead of dividing by zero.
				rigid[axis] = length > 1e-6f ? glm::vec4(basis / length, 0.0f) : rigid[axis];
			}
			return rigid;
		}

		bool HasFiniteElement(const glm::mat4& matrix)
		{
			for (int column = 0; column < 4; ++column)
			{
				for (int row = 0; row < 4; ++row)
				{
					if (!std::isfinite(matrix[column][row]))
					{
						return false;
					}
				}
			}
			return true;
		}

		float ClampField(float value, float low, float high)
		{
			return value < low ? low : (value > high ? high : value);
		}
		// Section 6.4.4 step 1, from one entity's camera: what the frustum looks like
		// and where it is. `aspect` is the target's, never a stored default.
		void FillCamera(RenderCamera& out, const CameraComponent& camera, const glm::mat4& world, float aspect)
		{
			const glm::mat4 rigid = StripScale(world);

			out.View = glm::inverse(rigid);
			// -Z of the world rotation: a camera looks down its own negative Z.
			out.Forward = -glm::normalize(glm::vec3(rigid[2]));
			out.Position = glm::vec3(world[3]);
			out.IsOrthographic = camera.Projection == ProjectionType::Orthographic;

			// Field conversion with the clamps of step 1: degrees to radians,
			// then the near and far limits.
			const float fovDegrees = ClampField(camera.FieldOfView, 1.0f, 179.0f);
			const float nearClip = std::max(camera.NearClip, 0.001f);
			const float farClip = std::max(camera.FarClip, nearClip + 0.01f);

			out.VerticalFov = fovDegrees * DegreesToRadiansFactor;
			out.OrthographicHeight = camera.OrthographicSize;
			out.NearClip = nearClip;
			out.FarClip = farClip;
			out.ClearColor = camera.ClearColor;

			out.Projection = camera.Projection == ProjectionType::Orthographic
				? Math::OrthographicReversedZ(camera.OrthographicSize, aspect, nearClip, farClip)
				: Math::PerspectiveReversedZ(out.VerticalFov, aspect, nearClip, farClip);
		}

		// Step 5. The chain is the camera entity's own (section 11.4.12).
		void FillPostProcess(RenderPostProcess& out, const PostProcessComponent& post)
		{
			out.Exposure = post.Exposure;
			out.ExposureCompensation = post.ExposureCompensation;
			out.ManualExposure = post.ManualExposure;
			out.AdaptationSpeed = post.AdaptationSpeed;
			out.Bloom = post.Bloom;
			out.BloomIntensity = post.BloomIntensity;
			out.AmbientOcclusion = post.AmbientOcclusion;
			out.AORadius = post.AORadius;
			out.AOIntensity = post.AOIntensity;
			out.ToneMapper = post.Tonemapper;
			out.AA = post.AntiAliasing;
			out.Vignette = post.Vignette;
		}

		// The pick id of an entity, added once per entity (section 6.4.4 step
		// 2). Section 6.4.3 makes index 0 of the table invalid, so the table
		// starts with a placeholder and an id is exactly its index; a PickId of
		// 0 then means "not pickable" without a second mapping.
		// `seen` caches the lookup so that a mesh with many submeshes, or an
		// entity with both a mesh and world text, gets one id.
		uint32_t AddPickId(UUID uuid, std::vector<UUID>& table, std::unordered_map<UUID, uint32_t>& seen)
		{
			if (const auto found = seen.find(uuid); found != seen.end())
			{
				return found->second;
			}
			if (table.empty())
			{
				// UUID() draws a random value, so the placeholder has to be
				// spelled out as zero.
				const UUID invalid(0);
				table.push_back(invalid);
			}
			const uint32_t next = static_cast<uint32_t>(table.size());
			table.push_back(uuid);
			seen.emplace(uuid, next);
			return next;
		}

		// The material of one submesh, section 6.4.4 step 2: the entity's own
		// slot, then the mesh's default, then the built-in DefaultLit. An invalid
		// handle moves to the next candidate; a non-null handle that fails to
		// resolve gives the error material, so a broken reference is visible
		// instead of quietly drawing with somebody else's material.
		const Material* ResolveSubmeshMaterial(AssetManagerBase& assets, std::span<const UUID> slots, const Ref<Mesh>& mesh,
			uint32_t submeshIndex, const Material* defaultLit, const Material* errorMaterial,
			std::unordered_set<AssetHandle>& warnedBadMaterials)
		{
			for (int candidate = 0; candidate < 2; ++candidate)
			{
				AssetHandle handle;
				if (candidate == 0)
				{
					if (submeshIndex >= slots.size())
					{
						// No slot for this submesh is not the end of the search: an
						// imported mesh carries its materials as the mesh's own
						// defaults and its entities list none (04 section 4.4.4), so
						// leaving here drew every imported model in DefaultLit.
						continue;
					}
					handle = slots[submeshIndex];
				}
				else
				{
					const std::vector<AssetHandle>& defaults = mesh->GetDefaultMaterials();
					if (submeshIndex >= defaults.size())
					{
						break;
					}
					handle = defaults[submeshIndex];
				}
				if (!handle.IsValid())
				{
					continue;
				}
				if (const Ref<Material> material = assets.GetAsset<Material>(handle); material != nullptr)
				{
					return material.get();
				}
				if (warnedBadMaterials.insert(handle).second)
				{
					BS_CORE_WARN_TAG(
						"Renderer", "material {} could not be resolved; using the error material", AssetHandleToString(handle));
				}
				return errorMaterial != nullptr ? errorMaterial : defaultLit;
			}
			return defaultLit;
		}
	}

	void Scene::BuildRenderScene(RenderScene& out, AssetManagerBase* manager, uint32_t outputWidth, uint32_t outputHeight)
	{
		out.Clear();
		out.DeltaTime = m_Time.UnscaledDeltaTime;
		out.Time = m_Time.UnscaledTimeSinceStart;

		std::vector<Entity> entities = GetEntitiesInCreationOrder();

		// The pick-id table and its lookup, local to one frame: ids are
		// frame-local, so nothing carries over between frames.
		std::unordered_map<UUID, uint32_t> pickSeen;
		auto addPickId = [&](UUID uuid) { return AddPickId(uuid, out.PickIdToEntity, pickSeen); };
		// Warn-once state for the two situations section 6.16 says must not be
		// repeated every frame.
		std::unordered_set<AssetHandle> warnedBadMaterials;
		std::unordered_set<UUID> warnedBadTransforms;

		// --- Step 1: the camera (section 6.4.4) ---
		//
		// NOTE (M9): the editor viewport override comes with the editor's
		// viewport camera, which overrides this entity choice.
		//

		// The camera is found once and its two components are kept as pointers.
		// Holding an Entity instead would mean a default-constructed one when no
		// camera exists, and every use of it would have to re-check validity.
		const CameraComponent* primaryCamera = nullptr;
		const PostProcessComponent* primaryPostProcess = nullptr;
		glm::mat4 cameraWorld{ 1.0f };
		for (Entity& entity : entities)
		{
			if (!entity.IsValid() || !entity.IsActive() || !entity.HasComponent<CameraComponent>())
			{
				continue;
			}
			CameraComponent& camera = entity.GetComponent<CameraComponent>();
			if (!camera.Primary)
			{
				continue;
			}
			primaryCamera = &camera;
			primaryPostProcess = entity.TryGetComponent<PostProcessComponent>();
			cameraWorld = GetWorldTransform(entity);
			break;
		}

		if (primaryCamera == nullptr)
		{
			// The camera stays at its defaults, the renderer clears to black and
			// draws the overlay text, and this is logged once per scene.
			if (!m_NoCameraWarned)
			{
				m_NoCameraWarned = true;
				BS_CORE_WARN_TAG("Renderer", "scene '{}' has no active camera; rendering black", GetName());
			}
		}
		else
		{
			// The aspect is the viewport's, never a stored default: a scene
			// rendered into two viewports of different shapes needs two
			// projections. A zero-sized viewport keeps the default instead of
			// producing an infinite aspect.
			const float aspect =
				outputHeight > 0u ? static_cast<float>(outputWidth) / static_cast<float>(outputHeight) : out.Camera.AspectRatio;
			FillCamera(out.Camera, *primaryCamera, cameraWorld, aspect);
		}

		// NOTE (M10): ProjectSettings carries SceneSettings.AmbientColor, so the
		// ambient colour below stays black until that milestone lands; the
		// environment map is what drives ambient before then.

		// --- Steps 2 and 6: meshes and world text, one pass over the entities
		// so a single walk assigns pick ids and gathers text in creation order.

		Material* defaultLit = nullptr;
		Material* errorMaterial = nullptr;
		Font* defaultFont = nullptr;
		if (manager != nullptr)
		{
			// Non-const: extraction hands the renderer pointers into the asset
			// manager's cache, which owns the objects for as long as they stay
			// loaded (04-AssetSystem.md section 4.3).
			AssetManagerBase& mutableAssets = *manager;
			if (const Ref<Material> material = mutableAssets.GetAsset<Material>(AssetHandle(BuiltinAssets::MaterialDefaultLit));
				material != nullptr)
			{
				defaultLit = material.get();
			}
			if (const Ref<Material> material = mutableAssets.GetAsset<Material>(AssetHandle(BuiltinAssets::MaterialError));
				material != nullptr)
			{
				errorMaterial = material.get();
			}
			if (const Ref<Font> font = mutableAssets.GetAsset<Font>(AssetHandle(BuiltinAssets::FontDefault)); font != nullptr)
			{
				defaultFont = font.get();
			}
		}

		for (Entity& entity : entities)
		{
			if (!entity.IsValid() || !entity.IsActive())
			{
				continue;
			}

			// Step 6: world text.
			if (TextComponent* text = entity.TryGetComponent<TextComponent>(); text != nullptr && text->Space == TextSpace::World)
			{
				RenderWorldText worldText;
				worldText.Text = text->Text;
				worldText.World = entity.HasComponent<WorldTransformComponent>() ? entity.GetComponent<WorldTransformComponent>().Matrix
																				 : glm::mat4{ 1.0f };
				worldText.WorldSize = text->WorldSize;
				worldText.Billboard = text->Billboard;
				worldText.Color = text->Color;
				worldText.Anchor = text->Anchor;
				worldText.Alignment = text->Alignment;
				if (manager != nullptr && text->Font.IsValid())
				{
					AssetManagerBase& mutableAssets = *manager;
					if (const Ref<Font> font = mutableAssets.GetAsset<Font>(text->Font); font != nullptr)
					{
						worldText.FontAsset = font.get();
					}
				}
				if (worldText.FontAsset == nullptr)
				{
					worldText.FontAsset = defaultFont;
				}
				worldText.PickId = addPickId(entity.GetUUID());
				out.WorldTexts.push_back(std::move(worldText));
			}

			// Section 6.13.3's screen text: the same component with Space Screen.
			// It is not pickable and takes no pick id, because the overlay is drawn
			// over the finished image with no depth and no ID pass of its own.
			if (TextComponent* text = entity.TryGetComponent<TextComponent>();
				text != nullptr && text->Space == TextSpace::Screen && !text->Text.empty())
			{
				RenderScreenText screenText;
				screenText.Text = text->Text;
				screenText.Size = text->Size;
				screenText.Color = text->Color;
				screenText.Anchor = text->Anchor;
				screenText.Alignment = text->Alignment;
				screenText.Offset = text->Offset;
				if (const IDComponent* identity = entity.TryGetComponent<IDComponent>(); identity != nullptr)
				{
					screenText.CreationIndex = identity->CreationIndex;
				}
				if (manager != nullptr && text->Font.IsValid())
				{
					AssetManagerBase& mutableAssets = *manager;
					if (const Ref<Font> font = mutableAssets.GetAsset<Font>(text->Font); font != nullptr)
					{
						screenText.FontAsset = font.get();
					}
				}
				if (screenText.FontAsset == nullptr)
				{
					screenText.FontAsset = defaultFont;
				}
				out.ScreenTexts.push_back(std::move(screenText));
			}

			// Step 2: meshes.
			const MeshComponent* meshComponent = entity.TryGetComponent<MeshComponent>();
			const WorldTransformComponent* transform = entity.TryGetComponent<WorldTransformComponent>();
			if (meshComponent == nullptr || transform == nullptr)
			{
				continue;
			}
			if (!meshComponent->Mesh.IsValid())
			{
				continue;
			}
			if (!HasFiniteElement(transform->Matrix))
			{
				// Warn once per entity: the fix-up that removes the bad value is
				// not this milestone's, and repeating it every frame would bury
				// the log.
				if (warnedBadTransforms.insert(entity.GetUUID()).second)
				{
					BS_CORE_WARN_TAG(
						"Renderer", "entity {} has a non-finite world transform; skipped this frame", entity.GetUUID().ToString());
				}
				continue;
			}
			if (manager == nullptr)
			{
				continue;
			}

			AssetManagerBase& mutableAssets = *manager;
			const Ref<Mesh> mesh = mutableAssets.GetAsset<Mesh>(meshComponent->Mesh);
			if (mesh == nullptr)
			{
				// Not loaded yet: the mesh is skipped this frame and nothing is
				// logged (section 6.16).
				continue;
			}

			const uint32_t pickId = addPickId(entity.GetUUID());
			const bool mirrored = glm::determinant(glm::mat3(transform->Matrix)) < 0.0f;
			uint8_t flags = 0;
			if (meshComponent->CastShadows)
			{
				flags |= MeshItemFlags::CastShadows;
			}
			if (meshComponent->ReceiveShadows)
			{
				flags |= MeshItemFlags::ReceiveShadows;
			}
			if (mirrored)
			{
				flags |= MeshItemFlags::Mirrored;
			}

			const std::vector<Submesh>& submeshes = mesh->GetSubmeshes();
			for (uint32_t submeshIndex = 0; submeshIndex < submeshes.size(); ++submeshIndex)
			{
				RenderMeshItem item;
				item.MeshAsset = mesh.get();
				item.SubmeshIndex = submeshIndex;
				item.World = transform->Matrix;
				item.PickId = pickId;
				item.Flags = flags;
				item.MaterialAsset = ResolveSubmeshMaterial(
					mutableAssets, meshComponent->Materials, mesh, submeshIndex, defaultLit, errorMaterial, warnedBadMaterials);
				out.Meshes.push_back(item);
			}
		}

		// --- Step 3: lights ---

		uint32_t directionalTaken = 0;
		for (Entity& entity : entities)
		{
			if (!entity.IsValid() || !entity.IsActive())
			{
				continue;
			}
			const WorldTransformComponent* transform = entity.TryGetComponent<WorldTransformComponent>();
			const glm::mat3 rotation = transform != nullptr ? glm::mat3(StripScale(transform->Matrix)) : glm::mat3{ 1.0f };

			if (const DirectionalLightComponent* light = entity.TryGetComponent<DirectionalLightComponent>();
				light != nullptr && light->Intensity > 0.0f && directionalTaken < 4)
			{
				++directionalTaken;
				RenderDirectionalLight render;
				// The sun's direction is +Z of the entity's rotation.
				render.DirectionToLight = glm::normalize(rotation * glm::vec3(0.0f, 0.0f, 1.0f));
				render.Color = light->Color;
				render.Intensity = light->Intensity;
				render.CastShadows = light->CastShadows;
				render.ShadowDistance = light->ShadowDistance;
				render.CascadeCount = light->CascadeCount;
				render.AngularDiameter = light->LightSize * DegreesToRadiansFactor;
				render.ShadowBias = light->ShadowBias;
				render.NormalBias = light->NormalBias;
				out.DirectionalLights.push_back(render);
			}
			if (const PointLightComponent* light = entity.TryGetComponent<PointLightComponent>();
				light != nullptr && light->Intensity > 0.0f)
			{
				RenderPointLight render;
				render.Position = transform != nullptr ? glm::vec3(transform->Matrix[3]) : glm::vec3(0.0f);
				render.Color = light->Color;
				render.Intensity = light->Intensity;
				render.Range = light->Range;
				render.SourceRadius = light->SourceRadius;
				render.CastShadows = light->CastShadows;
				out.PointLights.push_back(render);
			}
			if (const SpotLightComponent* light = entity.TryGetComponent<SpotLightComponent>(); light != nullptr && light->Intensity > 0.0f)
			{
				RenderSpotLight render;
				render.Position = transform != nullptr ? glm::vec3(transform->Matrix[3]) : glm::vec3(0.0f);
				// A spot points down its own negative Z.
				render.Direction = glm::normalize(rotation * glm::vec3(0.0f, 0.0f, -1.0f));
				render.Color = light->Color;
				render.Intensity = light->Intensity;
				render.Range = light->Range;
				const float outer = ClampField(light->OuterAngle, 1.0f, 80.0f) * DegreesToRadiansFactor;
				render.OuterAngle = outer;
				// The inner cone is always inside the outer one, with half a
				// degree of penumbra left.
				const float innerDegrees = ClampField(light->InnerAngle, 0.0f, outer / DegreesToRadiansFactor - 0.5f);
				render.InnerAngle = innerDegrees * DegreesToRadiansFactor;
				render.SourceRadius = light->SourceRadius;
				render.CastShadows = light->CastShadows;
				out.SpotLights.push_back(render);
			}
		}

		// --- Step 4: the environment ---

		for (Entity& entity : entities)
		{
			if (!entity.IsValid() || !entity.IsActive())
			{
				continue;
			}
			const SkyLightComponent* sky = entity.TryGetComponent<SkyLightComponent>();
			if (sky == nullptr || manager == nullptr)
			{
				continue;
			}
			AssetManagerBase& mutableAssets = *manager;
			// An environment map the IBL pass never filled carries sizes and nothing else
			// (the built-in default sky is one until something can cook it), so it is not an
			// environment: publishing it would draw a skybox of unbound samplers.
			if (const Ref<EnvironmentMap> map = mutableAssets.GetAsset<EnvironmentMap>(sky->Environment);
				map != nullptr && map->HasCubeData())
			{
				out.Environment.Map = map.get();
			}
			out.Environment.Intensity = sky->Intensity;
			out.Environment.Rotation = sky->Rotation * DegreesToRadiansFactor;
			out.Environment.ShowSkybox = sky->ShowSkybox;
			out.Environment.SkyboxBlur = sky->SkyboxBlur;
			break;
		}

		// --- Step 5: post-process ---

		if (primaryPostProcess != nullptr)
		{
			FillPostProcess(out.PostProcess, *primaryPostProcess);
		}

		// Step 7: DebugView stays Lit. NOTE (M9): the editor viewport setting
		// sets it; the runtime is always Lit.
	}

	bool Scene::SetRenderCamera(RenderScene& out, Entity camera)
	{
		if (!camera.IsValid() || !camera.IsActive() || !camera.HasComponent<CameraComponent>())
		{
			return false;
		}

		// The target's aspect, which the caller chose when it made the target.
		const float aspect = out.Camera.AspectRatio;
		FillCamera(out.Camera, camera.GetComponent<CameraComponent>(), GetWorldTransform(camera), aspect);
		out.Camera.AspectRatio = aspect;

		// The chain of the entity that will be looked through, if it has one: the
		// primary camera's chain describes a frame this is not.
		const PostProcessComponent* postProcess = camera.TryGetComponent<PostProcessComponent>();
		if (postProcess != nullptr)
		{
			FillPostProcess(out.PostProcess, *postProcess);
		}
		return true;
	}
}
