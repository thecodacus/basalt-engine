// The two conversions the viewport's gizmo drag needs and nothing else can do:
// turning the matrix ImGuizmo edited back into a local pose, and turning a
// world-space drag delta into the local pose of an entity that is not the one
// being dragged (docs/design/10-Editor.md section 10.3.1).
//
// They are free functions over a Scene, not methods of the panel, so the drag
// can be tested without a mouse: ImGuizmo reads ImGui's state, and a test cannot
// give it one.

#pragma once

#include "Basalt/Scene/Entity.h"
#include "Basalt/Scene/Scene.h"
#include "Commands/CommandUtils.h"

#include <glm/glm.hpp>

namespace Basalt::Editor
{
	// The local pose whose world matrix is `world`. Section 5.3.4 defines the world
	// matrix as the local matrices up the parent chain, so this walks that chain
	// back one link: inverse(parent world) * world, then decomposed. A negative
	// determinant -- a mirrored parent -- comes back as a scale with a negative
	// axis and a flipped rotation, which is what the transform can express.
	[[nodiscard]] TransformData WorldToTransform(Scene& scene, Entity& entity, const glm::mat4& world);

	// The local pose of `entity` after everything moved by the world-space `delta`
	// (10-Editor.md section 10.3.1: with several entities selected, all of them move
	// by the same world delta around the active entity's pivot). The delta is applied
	// in world space and the result converted back through the entity's own parent
	// chain, so an entity under a rotated or scaled parent moves along the world axis
	// and keeps its own scale.
	[[nodiscard]] TransformData DeltaToTransform(Scene& scene, Entity& entity, const glm::mat4& delta);
} // namespace Basalt::Editor
