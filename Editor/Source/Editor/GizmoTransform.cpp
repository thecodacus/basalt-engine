#include "GizmoTransform.h"

#include "Basalt/Scene/Components.h"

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

		// True when `entity` sits under one of `ids`, walking to the root. The parent
		// chain is a tree, so the walk ends and every entity is visited once.
		bool HasSelectedAncestor(Entity entity, const std::vector<UUID>& ids)
		{
			Entity parent = entity.GetParent();
			while (parent.IsValid())
			{
				for (const UUID& id : ids)
				{
					if (id == parent.GetUUID()) return true;
				}
				parent = parent.GetParent();
			}
			return false;
		}
	} // namespace

	TransformData WorldToTransform(Scene& scene, Entity& entity, const glm::mat4& world)
	{
		return Decompose(glm::inverse(ParentWorld(scene, entity)) * world);
	}

	TransformData DeltaToTransform(Scene& scene, Entity& entity, const glm::mat4& delta)
	{
		return DeltaToWorldTransform(scene, entity, scene.GetWorldTransform(entity), delta);
	}

	TransformData DeltaToWorldTransform(Scene& scene, Entity& entity, const glm::mat4& startWorld, const glm::mat4& delta)
	{
		return Decompose(glm::inverse(ParentWorld(scene, entity)) * delta * startWorld);
	}

	std::vector<Entity> DragTargets(Scene& scene, const std::vector<UUID>& selection, Entity active)
	{
		std::vector<Entity> targets;
		targets.reserve(selection.size());

		// The active entity first, whatever its place in the selection: the caller
		// submits the commands in this order every frame of the drag, and a stable
		// order is what lets the undo stack merge frame after frame into one entry.
		const auto append = [&scene, &targets, &selection](const UUID& id)
		{
			const Entity entity = scene.FindEntityByUUID(id);
			if (!entity.IsValid() || !entity.HasComponent<TransformComponent>()) return;
			if (HasSelectedAncestor(entity, selection)) return;
			for (const Entity& held : targets)
			{
				if (held.GetUUID() == id) return;
			}
			targets.push_back(entity);
		};

		append(active.GetUUID());
		for (const UUID& id : selection)
		{
			append(id);
		}
		return targets;
	}

	glm::mat4 DragDelta(const glm::mat4& startActiveWorld, const glm::mat4& edited)
	{
		return edited * glm::inverse(startActiveWorld);
	}
} // namespace Basalt::Editor
