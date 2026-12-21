// The editor's debug visualisation, docs/design/06-Renderer.md section 6.12.4.

#include "EditorDebugDraw.h"

#include "../Selection.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Math.h"
#include "Basalt/Math/Projection.h"
#include "Basalt/Physics/ColliderOutlines.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <map>
#include <string>
#include <tuple>

namespace Basalt::Editor
{
	namespace
	{
		// The collider wireframe colour of a body: a trigger is yellow whatever its
		// motion type, and otherwise the colour follows the body's kind.
		glm::vec4 ColliderColour(const RigidBodyComponent& body)
		{
			if (body.IsTrigger) return EditorDebugColours::Trigger;
			switch (body.Type)
			{
				case BodyType::Static:
					return EditorDebugColours::Static;
				case BodyType::Dynamic:
					return EditorDebugColours::Dynamic;
				case BodyType::Kinematic:
					return EditorDebugColours::Kinematic;
			}
			return EditorDebugColours::Dynamic;
		}

		// The MeshCollider's own mesh. Its handle names the mesh when it names one, and
		// otherwise the entity's Mesh component is what 07-Physics.md section 7.3.3 says
		// the invalid handle means. Null when neither resolves, or when what resolves is
		// the error asset or the same object as the error asset: a gizmo that cannot know
		// the shape draws nothing rather than a stand-in the collider does not have.
		Ref<Mesh> ResolveColliderMesh(Entity& entity, const MeshColliderComponent& collider, AssetManagerBase* assets)
		{
			if (assets == nullptr) return nullptr;
			const UUID handle = collider.Mesh.IsValid() ? collider.Mesh : entity.GetComponent<MeshComponent>().Mesh;
			if (!handle.IsValid()) return nullptr;
			Ref<Mesh> mesh = assets->GetAsset<Mesh>(handle);
			if (mesh == nullptr) return nullptr;
			const Ref<Asset> errorMesh = assets->GetErrorAsset(AssetType::Mesh);
			if (mesh->HasFlag(AssetFlags::Error) || (errorMesh != nullptr && errorMesh.get() == mesh.get()))
			{
				return nullptr;
			}
			return mesh;
		}

		// Places a body-frame point -- one the outline API already scaled the way
		// physics scales it (07-Physics.md section 7.3.3) -- into the world: the
		// entity's translation and rotation and nothing else. Applying the full
		// world matrix here would scale the point a second time.
		glm::vec3 PlacePoint(const glm::vec3& translation, const glm::quat& rotation, const glm::vec3& point)
		{
			return translation + rotation * point;
		}

		// The four things a mesh collider's outline depends on (07-Physics.md
		// section 7.3.3): the mesh, the world scale, the convex flag and whether
		// the body is dynamic. Translation and rotation place the outline and do
		// not shape it, so they are not part of the key.
		struct MeshOutlineKey
		{
			// Named MeshAsset, not Mesh: a member called Mesh would change the
			// meaning of the type name inside the struct, which GCC's
			// -Wchanges-meaning rejects under -Werror.
			const Mesh* MeshAsset = nullptr;
			glm::vec3 WorldScale{ 0.0F };
			bool Convex = false;
			bool BodyIsDynamic = false;

			friend bool operator<(const MeshOutlineKey& a, const MeshOutlineKey& b)
			{
				if (a.MeshAsset != b.MeshAsset) return a.MeshAsset < b.MeshAsset;
				if (a.WorldScale.x != b.WorldScale.x) return a.WorldScale.x < b.WorldScale.x;
				if (a.WorldScale.y != b.WorldScale.y) return a.WorldScale.y < b.WorldScale.y;
				if (a.WorldScale.z != b.WorldScale.z) return a.WorldScale.z < b.WorldScale.z;
				if (a.Convex != b.Convex) return a.Convex < b.Convex;
				return a.BodyIsDynamic < b.BodyIsDynamic;
			}
		};

		struct MeshOutlineEntry
		{
			// The reference keeps the mesh alive, so its address cannot be reused
			// by another mesh while an entry lives -- which is what makes the raw
			// pointer a safe key.
			Ref<Mesh> MeshAsset;
			ColliderOutline Outline;
		};

		// Bounded: a pathological session -- a scale dragged across every value --
		// must not grow the cache forever. Clearing costs one frame of rebuilds.
		constexpr size_t MaxMeshOutlineCache = 256;

		// The gizmo runs every frame and a convex hull is not cheap to build, so a
		// mesh collider's outline is cached and rebuilt only when one of the four
		// things it depends on changes. A mesh with no usable triangles builds no
		// shape at all and the outline draws nothing; the cache keeps that from
		// being rebuilt -- and re-warned about -- every frame. Main thread only,
		// like everything the editor draws.
		const ColliderOutline* GetMeshOutline(const MeshColliderComponent& collider, const Ref<Mesh>& mesh, const glm::vec3& worldScale,
			bool bodyIsDynamic, const std::string& entityName)
		{
			static std::map<MeshOutlineKey, MeshOutlineEntry> s_Cache;

			MeshOutlineKey key;
			key.MeshAsset = mesh.get();
			key.WorldScale = worldScale;
			key.Convex = collider.Convex;
			key.BodyIsDynamic = bodyIsDynamic;

			const auto found = s_Cache.find(key);
			if (found != s_Cache.end()) return &found->second.Outline;

			if (s_Cache.size() >= MaxMeshOutlineCache) s_Cache.clear();

			ColliderOutline outline = MakeMeshColliderOutline(collider, mesh.get(), worldScale, bodyIsDynamic);
			// Nothing to draw: either no shape at all, or a triangle-mesh outline with
			// no triangles in it -- every index of the mesh out of range, so the
			// collider's shape is empty even though the mesh has positions. Once per
			// key: the cached result ends the rebuild, so the warning cannot repeat.
			const bool nothingToDraw =
				outline.Kind == ColliderOutlineKind::None || (outline.Kind == ColliderOutlineKind::Lines && outline.Segments.empty());
			if (nothingToDraw)
			{
				BS_CORE_WARN_TAG("Editor", "MeshCollider on '{}' has no usable triangles; no outline is drawn", entityName);
			}

			auto& entry = s_Cache.emplace(key, MeshOutlineEntry{ mesh, std::move(outline) }).first->second;
			return &entry.Outline;
		}
	} // namespace

	void EditorDebugDraw::Collect(Scene& scene, DebugRenderer& debug, const Selection& selection, const EditorDebugDrawOptions& options)
	{
		// The gizmos are rebuilt every frame, so the frame starts empty.
		debug.Clear();

		for (Entity& entity : scene.GetEntitiesInCreationOrder())
		{
			if (!entity.IsValid() || !entity.IsActive()) continue;

			const glm::mat4 world = scene.GetWorldTransform(entity);
			// Physics builds every body from this entity's world transform decomposed
			// the same way (07-Physics.md section 7.3.3), so the outlines decompose it
			// the same way and apply only the translation and rotation: the world
			// scale is already baked into each outline the way physics bakes it into
			// the shape. A collapsed transform decomposes to identity rotation and the
			// measured axis lengths, which is what physics builds too.
			glm::vec3 translation{ 0.0F };
			glm::quat rotation{ 1.0F, 0.0F, 0.0F, 0.0F };
			glm::vec3 worldScale{ 1.0F };
			// A collapsed transform decomposes to identity rotation and the measured
			// axis lengths, which is what physics builds too: section 7.3.3 warns once
			// per entity when it creates the body, and the gizmo draws the measured box
			// and says nothing every frame.
			std::ignore = Math::DecomposeTransform(world, translation, rotation, worldScale);
			const glm::vec3 centre = translation;
			const bool selected = selection.Contains(entity.GetUUID());

			// Section 6.12.4: collider wireframes, drawn when selected or always when the
			// viewport toggle is on. A character controller is always cyan.
			if (options.ShowAllColliders || selected)
			{
				// Every collider's outline comes from the shape physics builds
				// (ColliderOutlines.h): the same dimension factories, the same mesh
				// geometry, the same hull. The gizmo places the outline and draws it,
				// and nothing here re-derives a dimension.
				if (const BoxColliderComponent* box = entity.TryGetComponent<BoxColliderComponent>(); box != nullptr)
				{
					const glm::vec4 colour = entity.HasComponent<RigidBodyComponent>()
						? ColliderColour(entity.GetComponent<RigidBodyComponent>())
						: EditorDebugColours::Static;
					const ColliderOutline outline = MakeColliderOutline(*box, worldScale);
					// Overlay (pass 13, no depth): a collider inside its mesh -- a character's
					// capsule, a convex hull -- must show through the mesh instead of hiding.
					debug.DrawBox(PlacePoint(translation, rotation, outline.Centre), outline.HalfExtents, rotation, colour, 0.0F, true);
				}
				else if (const SphereColliderComponent* sphere = entity.TryGetComponent<SphereColliderComponent>(); sphere != nullptr)
				{
					const glm::vec4 colour = entity.HasComponent<RigidBodyComponent>()
						? ColliderColour(entity.GetComponent<RigidBodyComponent>())
						: EditorDebugColours::Static;
					const ColliderOutline outline = MakeColliderOutline(*sphere, worldScale);
					debug.DrawSphere(PlacePoint(translation, rotation, outline.Centre), outline.Radius, colour, 0.0F, true);
				}
				else if (const CapsuleColliderComponent* capsule = entity.TryGetComponent<CapsuleColliderComponent>(); capsule != nullptr)
				{
					const glm::vec4 colour = entity.HasComponent<RigidBodyComponent>()
						? ColliderColour(entity.GetComponent<RigidBodyComponent>())
						: EditorDebugColours::Static;
					const ColliderOutline outline = MakeColliderOutline(*capsule, worldScale);
					if (outline.Kind == ColliderOutlineKind::Sphere)
					{
						// A capsule with no cylinder is a sphere (section 7.3.3), and the
						// outline is the same shape.
						debug.DrawSphere(PlacePoint(translation, rotation, outline.Centre), outline.Radius, colour, 0.0F, true);
					}
					else
					{
						debug.DrawCapsule(PlacePoint(translation, rotation, outline.Centre), rotation, outline.Radius, outline.HalfHeight,
							colour, 0.0F, true);
					}
				}
				else if (const MeshColliderComponent* meshCollider = entity.TryGetComponent<MeshColliderComponent>();
						 meshCollider != nullptr)
				{
					// Section 6.12.4 asks for the collider's wireframe, and the outline
					// API builds the shape physics would build -- the mesh's own triangle
					// edges, or the hull's face loops for a convex shape or a dynamic body
					// (07-Physics.md section 7.3.3) -- and returns that shape's wireframe.
					const glm::vec4 colour = entity.HasComponent<RigidBodyComponent>()
						? ColliderColour(entity.GetComponent<RigidBodyComponent>())
						: EditorDebugColours::Static;
					const Ref<Mesh> colliderMesh = ResolveColliderMesh(entity, *meshCollider, options.Assets);
					if (colliderMesh == nullptr || colliderMesh->GetPositions().empty())
					{
						continue;
					}

					// A MeshColliderComponent carries no Offset of its own: unlike the three
					// primitives above its shape is the mesh itself, placed by the entity's
					// world transform and nothing else.
					const bool bodyIsDynamic =
						entity.HasComponent<RigidBodyComponent>() && entity.GetComponent<RigidBodyComponent>().Type == BodyType::Dynamic;
					const ColliderOutline& outline =
						*GetMeshOutline(*meshCollider, colliderMesh, worldScale, bodyIsDynamic, entity.GetName());
					if (outline.Kind == ColliderOutlineKind::Box)
					{
						// Section 7.3.3 step 6: a planar or degenerate point set has no hull
						// at all, so the collider becomes the box that encloses it, and the
						// outline is that box.
						debug.DrawBox(PlacePoint(translation, rotation, outline.Centre), outline.HalfExtents, rotation, colour, 0.0F, true);
					}
					else if (outline.Kind == ColliderOutlineKind::Lines)
					{
						for (size_t i = 0; i + 1 < outline.Segments.size(); i += 2)
						{
							const glm::vec3 a = PlacePoint(translation, rotation, outline.Points[outline.Segments[i]]);
							const glm::vec3 b = PlacePoint(translation, rotation, outline.Points[outline.Segments[i + 1]]);
							debug.DrawLine(a, b, colour, 0.0F, true);
						}
					}
				}
				// The character's capsule is a collider wireframe like the rest (§6.12.4),
				// so the same gate governs it: selected entities, or every entity with the
				// viewport toggle on.
				if (entity.HasComponent<CharacterControllerComponent>())
				{
					// Section 7.5.1: the capsule is centred on the entity's origin and built
					// without the entity's scale. The outline carries exactly the dimensions
					// PhysicsSystem builds the character from, so the gizmo and the character
					// cannot disagree about where the capsule is or how big it is.
					const ColliderOutline outline = MakeCharacterOutline(entity.GetComponent<CharacterControllerComponent>());
					if (outline.Kind == ColliderOutlineKind::Capsule)
					{
						debug.DrawCapsule(centre, rotation, outline.Radius, outline.HalfHeight, EditorDebugColours::Character, 0.0F, true);
					}
					else if (outline.Kind == ColliderOutlineKind::Sphere)
					{
						debug.DrawSphere(centre, outline.Radius, EditorDebugColours::Character, 0.0F, true);
					}
				}
			}

			// Light ranges, directional arrows.
			if (options.ShowLights)
			{
				if (const PointLightComponent* point = entity.TryGetComponent<PointLightComponent>(); point != nullptr)
				{
					debug.DrawSphere(centre, point->Range, glm::vec4(point->Color, 1.0F));
				}
				else if (const SpotLightComponent* spot = entity.TryGetComponent<SpotLightComponent>(); spot != nullptr)
				{
					// The cone opens along the entity's forward axis, the way the light
					// shines (SceneExtraction reads the spot's direction the same way).
					const glm::vec3 direction = glm::normalize(glm::mat3(world) * glm::vec3(0.0F, 0.0F, 1.0F));
					const float halfAngle = glm::radians(spot->OuterAngle);
					debug.DrawCone(centre, direction, spot->Range, halfAngle, glm::vec4(spot->Color, 1.0F));
					// The inner cone, the full-intensity core.
					const float innerHalf = glm::radians(spot->InnerAngle);
					debug.DrawCone(centre, direction, spot->Range, innerHalf, glm::vec4(spot->Color, 1.0F));
				}
				else if (entity.HasComponent<DirectionalLightComponent>())
				{
					const DirectionalLightComponent& sun = entity.GetComponent<DirectionalLightComponent>();
					// Section 6.12.4: a 1 m arrow along -DirectionToLight. The light's
					// direction is its rotated local +Z (SceneExtraction), so the arrow
					// points the way the light shines.
					const glm::vec3 directionToLight = glm::normalize(glm::mat3(world) * glm::vec3(0.0F, 0.0F, 1.0F));
					debug.DrawRay(centre, -directionToLight, glm::vec4(sun.Color, 1.0F));
				}
			}

			// Selected cameras: a frustum of NearClip..min(FarClip, 50 m).
			if (options.ShowCameras && selected && entity.HasComponent<CameraComponent>())
			{
				const CameraComponent& camera = entity.GetComponent<CameraComponent>();
				const float far = std::min(camera.FarClip, 50.0F);
				const float near = std::min(camera.NearClip, far);
				glm::mat4 projection = camera.Projection == ProjectionType::Orthographic
					? Math::OrthographicReversedZ(camera.OrthographicSize, options.AspectRatio, near, far)
					: Math::PerspectiveReversedZ(glm::radians(camera.FieldOfView), options.AspectRatio, near, far);
				const glm::mat4 view = glm::inverse(world);
				debug.DrawFrustum(glm::inverse(projection * view), EditorDebugColours::Camera);
			}

			// Audio range: the near and far spheres of a spatial source.
			if (options.ShowAudio)
			{
				if (const AudioSourceComponent* audio = entity.TryGetComponent<AudioSourceComponent>(); audio != nullptr)
				{
					debug.DrawSphere(centre, audio->MinDistance, EditorDebugColours::AudioNear);
					debug.DrawSphere(centre, audio->MaxDistance, EditorDebugColours::AudioFar);
				}
			}
		}
	}
} // namespace Basalt::Editor
