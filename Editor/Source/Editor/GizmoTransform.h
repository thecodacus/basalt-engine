// The two conversions the viewport's gizmo drag needs and nothing else can do:
// turning the matrix ImGuizmo edited back into a local pose, and turning a
// world-space drag delta into the local pose of an entity that is not the one
// being dragged (docs/design/10-Editor.md section 10.3.1).
//
// They are free functions over a Scene, not methods of the panel, so the drag
// can be tested without a mouse: ImGuizmo reads ImGui's state, and a test cannot
// give it one.

#pragma once

#include "Basalt/Core/UUID.h"
#include "Basalt/Scene/Entity.h"
#include "Basalt/Scene/Scene.h"
#include "Commands/CommandUtils.h"

#include <glm/glm.hpp>

#include <vector>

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

	// The same, measured from `startWorld` rather than from the pose the scene holds.
	// A drag needs this: every frame of it applies the whole delta since the drag
	// began, so the base has to be the pose the drag began with. Reading the scene
	// instead would apply this frame's delta on top of the one the previous frame
	// already wrote, and the entity would run away from the cursor.
	[[nodiscard]] TransformData DeltaToWorldTransform(Scene& scene, Entity& entity, const glm::mat4& startWorld, const glm::mat4& delta);

	// The entities a drag of `active` moves (10-Editor.md section 10.3.1: with several
	// entities selected, every selected entity moves by the same world delta). It is the
	// selection with the descendants of a selected entity taken out and the entities the
	// scene cannot hold dropped: a selected entity under a selected one is carried by its
	// ancestor's move, and writing both would move it twice. The active entity comes
	// first and the rest keep their selection order, so a drag submits its commands in a
	// stable order from the first frame to the last -- which is what lets the undo stack
	// merge them into the one entry a drag is.
	[[nodiscard]] std::vector<Entity> DragTargets(Scene& scene, const std::vector<UUID>& selection, Entity active);

	// The world-space transform a drag has applied so far: the matrix ImGuizmo edited,
	// measured against the pose the active entity held when the drag began. It is what
	// DeltaToTransform is given for every other selected entity.
	[[nodiscard]] glm::mat4 DragDelta(const glm::mat4& startActiveWorld, const glm::mat4& edited);
} // namespace Basalt::Editor
