// The two gizmo conversions of 10-Editor.md section 10.3.1: the matrix ImGuizmo
// edited turned back into a local pose, and the world-space delta of a
// multi-selection drag turned into the local pose of an entity that is not the
// one being dragged.
//
// They are the parts of the drag a test can reach: ImGuizmo itself reads ImGui's
// mouse state, which a test cannot give it, so the drag is tested through the
// arithmetic it rests on.

#include "Editor/GizmoTransform.h"

#include "Basalt/Core/Result.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"

#include <doctest.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <vector>

using Basalt::Entity;
using Basalt::Result;
using Basalt::Scene;
using Basalt::TransformComponent;
using Basalt::Editor::DeltaToTransform;
using Basalt::Editor::DragDelta;
using Basalt::Editor::DragTargets;
using Basalt::Editor::TransformData;
using Basalt::Editor::WorldToTransform;

namespace
{
	constexpr float kEpsilon = 1.0e-4f;
	constexpr float kQuarterTurn = 3.14159265358979f * 0.5f;

	// Parents the two entities under a pose whose axes and units do not line up with
	// the world's: a quarter turn about Y and a scale of two. World X is the parent's
	// local Z, and a metre in the world is half a metre of the parent's translation.
	struct Rig
	{
		Entity Parent;
		Entity Child;
	};

	Rig BuildRig(Scene& scene)
	{
		Rig rig;
		rig.Parent = scene.CreateEntity("Parent");
		auto& parent = rig.Parent.GetComponent<TransformComponent>();
		parent.Translation = glm::vec3(2.0f, 1.0f, -3.0f);
		parent.Rotation = glm::angleAxis(kQuarterTurn, glm::vec3(0.0f, 1.0f, 0.0f));
		parent.Scale = glm::vec3(2.0f, 2.0f, 2.0f);

		rig.Child = scene.CreateEntity("Child");
		const Result<void> parented = scene.SetParent(rig.Child, rig.Parent, /*keepWorldTransform=*/false);
		if (parented.IsError()) FAIL(parented.GetError().Message);
		auto& child = rig.Child.GetComponent<TransformComponent>();
		child.Translation = glm::vec3(1.0f, 0.0f, 0.0f);

		Basalt::TransformSystem::Update(scene);
		return rig;
	}

	bool SameMatrix(const glm::mat4& a, const glm::mat4& b)
	{
		for (int column = 0; column < 4; ++column)
		{
			for (int row = 0; row < 4; ++row)
			{
				if (std::abs(a[column][row] - b[column][row]) >= kEpsilon) return false;
			}
		}
		return true;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: a drag over a selection moves every selected entity but not twice")
	{
		Scene scene;
		Entity active = scene.CreateEntity("Active");
		Entity child = scene.CreateEntity("Child");
		const Result<void> parented = scene.SetParent(child, active, /*keepWorldTransform=*/false);
		REQUIRE(parented.IsOk());
		Entity other = scene.CreateEntity("Other");
		Basalt::TransformSystem::Update(scene);

		const std::vector<Basalt::UUID> selection{ child.GetUUID(), other.GetUUID(), active.GetUUID() };

		SUBCASE("a selected entity under a selected one is carried by its ancestor")
		{
			// The child is selected too, but writing both would move it twice: its
			// parent's own delta already carries it. So the drag targets are the active
			// entity first and then the selection's, minus the descendants.
			const std::vector<Entity> targets = DragTargets(scene, selection, active);
			REQUIRE_MESSAGE(targets.size() == 2, "the drag targets " << targets.size() << " entities");
			CHECK(targets[0].GetUUID() == active.GetUUID());
			CHECK(targets[1].GetUUID() == other.GetUUID());
		}

		SUBCASE("the delta is the edited matrix measured against the pose the drag began from")
		{
			const glm::mat4 startActive = scene.GetWorldTransform(active);
			const glm::mat4 edited = glm::translate(glm::mat4{ 1.0f }, glm::vec3(3.0f, 0.0f, 0.0f)) * startActive;

			// No drag at all: the delta is the identity, and every entity keeps its pose.
			const glm::mat4 still = DragDelta(startActive, startActive);
			CHECK(SameMatrix(still, glm::mat4{ 1.0f }));

			// The other entity moves by the same 3 m along the world X, and the child
			// under the active one goes with it because its parent did.
			const glm::mat4 otherStart = scene.GetWorldTransform(other);
			const TransformData moved = DeltaToTransform(scene, other, DragDelta(startActive, edited));
			other.GetComponent<Basalt::TransformComponent>().Translation = moved.Translation;
			other.GetComponent<Basalt::TransformComponent>().Rotation = moved.Rotation;
			other.GetComponent<Basalt::TransformComponent>().Scale = moved.Scale;
			const glm::mat4 otherWorld = scene.GetWorldTransform(other);
			CHECK(otherWorld[3].x == doctest::Approx(otherStart[3].x + 3.0f).epsilon(kEpsilon));
			CHECK(otherWorld[3].y == doctest::Approx(otherStart[3].y).epsilon(kEpsilon));

			const glm::mat4 childStart = scene.GetWorldTransform(child);
			active.GetComponent<Basalt::TransformComponent>().Translation.x += 3.0f;
			Basalt::TransformSystem::Update(scene);
			const glm::mat4 childWorld = scene.GetWorldTransform(child);
			CHECK(childWorld[3].x == doctest::Approx(childStart[3].x + 3.0f).epsilon(kEpsilon));
		}
	}

	TEST_CASE("Editor: the gizmo drag writes the edited world matrix back into the scene")
	{
		Scene scene;
		Rig rig = BuildRig(scene);
		const glm::mat4 originalWorld = scene.GetWorldTransform(rig.Child);

		SUBCASE("the matrix a gizmo hands back is the pose the scene already holds")
		{
			// Round trip: converting the current world matrix gives back the current
			// local pose, whatever the parent does to it.
			const TransformData data = WorldToTransform(scene, rig.Child, originalWorld);

			CHECK(data.Translation.x == doctest::Approx(1.0f).epsilon(kEpsilon));
			CHECK(data.Translation.y == doctest::Approx(0.0f).epsilon(kEpsilon));
			CHECK(data.Translation.z == doctest::Approx(0.0f).epsilon(kEpsilon));
			CHECK(data.Scale.x == doctest::Approx(1.0f).epsilon(kEpsilon));
			CHECK(data.Rotation.w == doctest::Approx(1.0f).epsilon(kEpsilon));

			auto& transform = rig.Child.GetComponent<TransformComponent>();
			transform.Translation = data.Translation;
			transform.Rotation = data.Rotation;
			transform.Scale = data.Scale;
			CHECK(SameMatrix(scene.GetWorldTransform(rig.Child), originalWorld));
		}

		SUBCASE("a drag moves the entity by the world delta, in the parent's units")
		{
			// One metre along the world X axis. Under the rig that is half a metre of
			// the parent's local Z, and the entity keeps its own scale: section 10.3.1
			// moves the selection, it does not rescale it.
			const glm::mat4 drag = glm::translate(glm::mat4{ 1.0f }, glm::vec3(1.0f, 0.0f, 0.0f));
			const TransformData data = DeltaToTransform(scene, rig.Child, drag);

			CHECK(data.Translation.x == doctest::Approx(1.0f).epsilon(kEpsilon));
			CHECK(data.Translation.y == doctest::Approx(0.0f).epsilon(kEpsilon));
			CHECK(data.Translation.z == doctest::Approx(0.5f).epsilon(kEpsilon));
			CHECK(data.Scale.x == doctest::Approx(1.0f).epsilon(kEpsilon));

			auto& transform = rig.Child.GetComponent<TransformComponent>();
			transform.Translation = data.Translation;
			transform.Rotation = data.Rotation;
			transform.Scale = data.Scale;
			const glm::mat4 moved = scene.GetWorldTransform(rig.Child);
			CHECK(moved[3].x == doctest::Approx(originalWorld[3].x + 1.0f).epsilon(kEpsilon));
			CHECK(moved[3].y == doctest::Approx(originalWorld[3].y).epsilon(kEpsilon));
			CHECK(moved[3].z == doctest::Approx(originalWorld[3].z).epsilon(kEpsilon));
		}

		SUBCASE("every selected entity moves by the same world delta")
		{
			// A second entity under the same parent, somewhere else along its local Y.
			Entity other = scene.CreateEntity("Other");
			const Result<void> parented = scene.SetParent(other, rig.Parent, /*keepWorldTransform=*/false);
			if (parented.IsError()) FAIL(parented.GetError().Message);
			auto& otherTransform = other.GetComponent<TransformComponent>();
			otherTransform.Translation = glm::vec3(0.0f, 2.0f, 0.0f);
			Basalt::TransformSystem::Update(scene);
			const glm::mat4 otherWorld = scene.GetWorldTransform(other);

			const glm::mat4 drag = glm::translate(glm::mat4{ 1.0f }, glm::vec3(0.0f, 0.0f, 4.0f));
			const TransformData data = DeltaToTransform(scene, other, drag);

			auto& transform = other.GetComponent<TransformComponent>();
			transform.Translation = data.Translation;
			transform.Rotation = data.Rotation;
			transform.Scale = data.Scale;
			const glm::mat4 moved = scene.GetWorldTransform(other);

			CHECK(moved[3].x == doctest::Approx(otherWorld[3].x).epsilon(kEpsilon));
			CHECK(moved[3].y == doctest::Approx(otherWorld[3].y).epsilon(kEpsilon));
			CHECK(moved[3].z == doctest::Approx(otherWorld[3].z + 4.0f).epsilon(kEpsilon));
			// And the two entities keep the offset they had: the active one did not
			// move, so nothing between them changed.
			CHECK(SameMatrix(scene.GetWorldTransform(rig.Child), originalWorld));
		}

		SUBCASE("a dragged rotation comes back as the same world orientation")
		{
			// glm decomposes a rotation to either of two quaternions, so the check is
			// the world matrix the pose rebuilds, which does not care which one.
			auto& child = rig.Child.GetComponent<TransformComponent>();
			child.Rotation = glm::angleAxis(1.1f, glm::normalize(glm::vec3(0.3f, 1.0f, -0.2f)));
			Basalt::TransformSystem::Update(scene);
			const glm::mat4 rotated = scene.GetWorldTransform(rig.Child);

			const TransformData data = WorldToTransform(scene, rig.Child, rotated);
			auto& transform = rig.Child.GetComponent<TransformComponent>();
			transform.Translation = data.Translation;
			transform.Rotation = data.Rotation;
			transform.Scale = data.Scale;
			CHECK(SameMatrix(scene.GetWorldTransform(rig.Child), rotated));
		}
	}
} // namespace TEST_SUITE("Editor")
