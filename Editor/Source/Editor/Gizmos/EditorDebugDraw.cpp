// The editor's debug visualisation, docs/design/06-Renderer.md section 6.12.4.

#include "EditorDebugDraw.h"

#include "../Selection.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Math/Projection.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>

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

		// A collider offset is in the entity's local space, so it is rotated into the
		// world by the world rotation's linear part before it is drawn.
		glm::vec3 WorldOffset(const glm::mat4& world, const glm::vec3& offset)
		{
			return glm::vec3(world * glm::vec4(offset, 0.0F));
		}

		// The MeshCollider's own mesh. Its handle names the mesh when it names one, and
		// otherwise the entity's Mesh component is what 07-Physics.md section 7.3.3 says
		// the invalid handle means. Null when neither resolves, or when what resolves is
		// the error asset or the same object as the error asset: a gizmo that cannot know
		// the shape draws nothing rather than a stand-in the collider does not have.
		const Mesh* ResolveColliderMesh(Entity& entity, const MeshColliderComponent& collider, AssetManagerBase* assets)
		{
			if (assets == nullptr) return nullptr;
			const UUID handle = collider.Mesh.IsValid() ? collider.Mesh : entity.GetComponent<MeshComponent>().Mesh;
			if (!handle.IsValid()) return nullptr;
			const Ref<Mesh> mesh = assets->GetAsset<Mesh>(handle);
			if (mesh == nullptr) return nullptr;
			const Ref<Asset> errorMesh = assets->GetErrorAsset(AssetType::Mesh);
			if (mesh->HasFlag(AssetFlags::Error) || (errorMesh != nullptr && errorMesh.get() == mesh.get()))
			{
				return nullptr;
			}
			return mesh.get();
		}

		// A mesh's triangle edges as lines. Each edge is emitted once: an edge belongs to
		// the triangle whose smallest index it holds, so an edge shared by two triangles
		// is one line rather than two. Out-of-range indices skip the triangle, which is
		// what PhysicsShapes does too, so the outline stays the shape's own.
		void DrawMeshWireframe(DebugRenderer& debug, const std::vector<glm::vec3>& positions, const std::vector<uint32_t>& indices,
			const glm::mat4& localToWorld, const glm::vec4& colour)
		{
			for (size_t i = 0; i + 2 < indices.size(); i += 3)
			{
				const uint32_t triangle[3] = { indices[i], indices[i + 1], indices[i + 2] };
				if (triangle[0] >= positions.size() || triangle[1] >= positions.size() || triangle[2] >= positions.size()) continue;
				for (int edge = 0; edge < 3; ++edge)
				{
					const uint32_t from = triangle[edge];
					const uint32_t to = triangle[(edge + 1) % 3];
					if (to <= from) continue;
					debug.DrawLine(glm::vec3(localToWorld * glm::vec4(positions[from], 1.0F)),
						glm::vec3(localToWorld * glm::vec4(positions[to], 1.0F)), colour);
				}
			}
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
			const glm::vec3 centre = glm::vec3(world[3]);
			const glm::quat rotation = glm::quat_cast(glm::mat3(world));
			const bool selected = selection.Contains(entity.GetUUID());

			// Section 6.12.4: collider wireframes, drawn when selected or always when the
			// viewport toggle is on. A character controller is always cyan.
			if (options.ShowAllColliders || selected)
			{
				if (const BoxColliderComponent* box = entity.TryGetComponent<BoxColliderComponent>(); box != nullptr)
				{
					const glm::vec4 colour = entity.HasComponent<RigidBodyComponent>()
						? ColliderColour(entity.GetComponent<RigidBodyComponent>())
						: EditorDebugColours::Static;
					debug.DrawBox(centre + WorldOffset(world, box->Offset), box->HalfExtents, rotation, colour);
				}
				else if (const SphereColliderComponent* sphere = entity.TryGetComponent<SphereColliderComponent>(); sphere != nullptr)
				{
					const glm::vec4 colour = entity.HasComponent<RigidBodyComponent>()
						? ColliderColour(entity.GetComponent<RigidBodyComponent>())
						: EditorDebugColours::Static;
					debug.DrawSphere(centre + WorldOffset(world, sphere->Offset), sphere->Radius, colour);
				}
				else if (const CapsuleColliderComponent* capsule = entity.TryGetComponent<CapsuleColliderComponent>(); capsule != nullptr)
				{
					const glm::vec4 colour = entity.HasComponent<RigidBodyComponent>()
						? ColliderColour(entity.GetComponent<RigidBodyComponent>())
						: EditorDebugColours::Static;
					debug.DrawCapsule(centre + WorldOffset(world, capsule->Offset), rotation, capsule->Radius, capsule->HalfHeight, colour);
				}
				else if (const MeshColliderComponent* meshCollider = entity.TryGetComponent<MeshColliderComponent>();
						 meshCollider != nullptr)
				{
					// Section 6.12.4 asks for the collider's wireframe, and a mesh collider's
					// shape is its triangle list, so the outline is the mesh's own edges --
					// the same positions and indices PhysicsShapes builds the Jolt shape
					// from. A convex shape, or a dynamic body, simulates a hull
					// (07-Physics.md section 7.3.3), so its honest outline is the hull's
					// bounds rather than edges nobody can collide with.
					const glm::vec4 colour = entity.HasComponent<RigidBodyComponent>()
						? ColliderColour(entity.GetComponent<RigidBodyComponent>())
						: EditorDebugColours::Static;
					const Mesh* colliderMesh = ResolveColliderMesh(entity, *meshCollider, options.Assets);
					if (colliderMesh == nullptr || colliderMesh->GetPositions().empty()) continue;

					// A MeshColliderComponent carries no Offset of its own: unlike the three
					// primitives above its shape is the mesh itself, placed by the entity's
					// world transform and nothing else.
					const bool hull = meshCollider->Convex ||
						(entity.HasComponent<RigidBodyComponent>() && entity.GetComponent<RigidBodyComponent>().Type == BodyType::Dynamic);
					if (hull)
					{
						glm::vec3 minimum = colliderMesh->GetPositions().front();
						glm::vec3 maximum = minimum;
						for (const glm::vec3& position : colliderMesh->GetPositions())
						{
							minimum = glm::min(minimum, position);
							maximum = glm::max(maximum, position);
						}
						debug.DrawBox(centre + glm::vec3(world * glm::vec4((minimum + maximum) * 0.5F, 1.0F)), (maximum - minimum) * 0.5F,
							rotation, colour);
					}
					else
					{
						DrawMeshWireframe(debug, colliderMesh->GetPositions(), colliderMesh->GetIndices(), world, colour);
					}
				}
			}

			if (entity.HasComponent<CharacterControllerComponent>())
			{
				const CharacterControllerComponent& character = entity.GetComponent<CharacterControllerComponent>();
				// The controller is a capsule of the given radius spanning the height; the
				// cylindrical half is the height less the two caps.
				const float radius = character.Radius;
				const float halfHeight = std::max(0.0F, character.Height * 0.5F - radius);
				const glm::vec3 capsuleCentre = centre + glm::vec3(0.0F, character.Height * 0.5F, 0.0F);
				debug.DrawCapsule(capsuleCentre, rotation, radius, halfHeight, EditorDebugColours::Character);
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
