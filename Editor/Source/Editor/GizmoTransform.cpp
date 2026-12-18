#include "GizmoTransform.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/matrix_decompose.hpp>

namespace Basalt::Editor
{
	namespace
	{
		// The world matrix of `entity`'s parent, or the identity for a root
		// (section 5.3.4). Scene::GetWorldTransform takes a non-const Entity because
		// its accessor reaches into the registry, so the parent is copied.
		glm::mat4 ParentWorld(Scene& scene, Entity& entity)
		{
			Entity parent = entity.GetParent();
			if (!parent.IsValid())
			{
				return glm::mat4{ 1.0f };
			}
			return scene.GetWorldTransform(parent);
		}

		TransformData Decompose(const glm::mat4& local)
		{
			glm::vec3 scale{ 1.0f, 1.0f, 1.0f };
			glm::vec3 translation{ 0.0f, 0.0f, 0.0f };
			glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
			glm::vec3 skew{ 0.0f, 0.0f, 0.0f };
			glm::vec4 perspective{ 0.0f, 0.0f, 0.0f, 1.0f };
			// glm refuses a shear: the decompose of a matrix that is not T*R*S gets
			// the rotation of its polar factor and the shear is dropped. That is the
			// right answer for a gizmo drag, whose matrix is always T*R*S.
			glm::decompose(local, scale, rotation, translation, skew, perspective);
			return TransformData{ translation, rotation, scale };
		}
	} // namespace

	TransformData WorldToTransform(Scene& scene, Entity& entity, const glm::mat4& world)
	{
		return Decompose(glm::inverse(ParentWorld(scene, entity)) * world);
	}

	TransformData DeltaToTransform(Scene& scene, Entity& entity, const glm::mat4& delta)
	{
		return Decompose(glm::inverse(ParentWorld(scene, entity)) * delta * scene.GetWorldTransform(entity));
	}
} // namespace Basalt::Editor
