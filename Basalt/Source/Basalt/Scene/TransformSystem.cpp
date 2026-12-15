// TransformSystem, docs/design/05-ECS-Scene.md section 5.3.4.

#include "Basalt/Scene/TransformSystem.h"

#include "Basalt/Scene/Scene.h"

#include <utility>
#include <vector>

namespace Basalt
{
	void TransformSystem::Update(Scene& scene)
	{
		// An explicit stack of (entity, parent world matrix) pairs. A child is
		// only pushed once its parent's world matrix is final, so every parent
		// is resolved before its child regardless of traversal order; the root
		// order itself does not affect any result. std::pair (not a named struct)
		// keeps the traversal locals camelCase: project clang-tidy requires
		// PascalCase public members and a member cannot be named Entity.
		std::vector<std::pair<Entity, glm::mat4>> stack;
		stack.reserve(scene.GetEntityCount());

		for (UUID rootUuid : scene.GetRootEntities())
		{
			Entity root = scene.FindEntityByUUID(rootUuid);
			if (root.IsValid())
			{
				stack.emplace_back(root, glm::mat4{ 1.0f });
			}
		}

		while (!stack.empty())
		{
			// Copy the top entry out before popping; the structured binding is a
			// copy, so it stays valid once the vector entry is destroyed.
			auto [entity, parentWorld] = stack.back();
			stack.pop_back();

			const glm::mat4 world = parentWorld * LocalMatrix(entity.GetComponent<TransformComponent>());
			entity.GetComponent<WorldTransformComponent>().Matrix = world;

			for (Entity child : entity.GetChildren())
			{
				if (child.IsValid())
				{
					stack.emplace_back(child, world);
				}
			}
		}
	}
}
