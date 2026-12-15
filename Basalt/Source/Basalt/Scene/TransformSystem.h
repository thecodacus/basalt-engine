// TransformSystem, docs/design/05-ECS-Scene.md section 5.3.4.
//
// Recomputes every entity's world matrix every frame; there is no dirty
// tracking in 1.0. The full pass is O(n) (about 0.1 ms for 10,000 entities),
// so it is cheaper than the bookkeeping a dirty set would need and it can
// never serve a stale matrix. LocalMatrix is the shared TRS composition used
// both by the system and by Scene::GetWorldTransform, which multiplies the
// parent chain directly so queries stay current between updates.

#pragma once

#include "Basalt/Scene/Components.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace Basalt
{
	class Scene;

	// The local matrix of a TransformComponent:
	//   translate(Translation) * mat4_cast(Rotation) * scale(Scale)
	// (section 5.3.1). Built column-wise so the TRS composition is exact;
	// mat4_cast of a unit quaternion is a pure rotation, and scaling the three
	// basis columns post-multiplies the rotation by the scale matrix.
	inline glm::mat4 LocalMatrix(const TransformComponent& transform)
	{
		glm::mat4 result{ 1.0f };
		result[3] = glm::vec4(transform.Translation, 1.0f);
		result = result * glm::mat4_cast(transform.Rotation);
		result[0] *= transform.Scale.x;
		result[1] *= transform.Scale.y;
		result[2] *= transform.Scale.z;
		return result;
	}

	namespace TransformSystem
	{
		// Recomputes every WorldTransformComponent.Matrix. For each root, in
		// root order, world = parentWorld * LocalMatrix(Transform) is stored on
		// the entity and each child is visited with that world as its parent
		// matrix. The traversal uses an explicit stack, so a deep hierarchy
		// cannot overflow the call stack. Entities carrying a PendingDestroyTag
		// are still updated until the deferred-destroy pass removes them
		// (section 5.3.4); the destroy flow is M3.4.
		void Update(Scene& scene);
	}
}
