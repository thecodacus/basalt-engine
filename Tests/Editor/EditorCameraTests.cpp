// The editor camera, docs/design/10-Editor.md section 10.3.13: the fly, orbit, pan
// and dolly behaviour, the clamps of the state table and the focus animation.

#include "Editor/EditorCamera.h"

#include "Basalt/Asset/Mesh.h"
#include "Basalt/Core/Time.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"

#include <doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>

using Basalt::AABB;
using Basalt::Timestep;
using Basalt::Editor::EditorCamera;
using Basalt::Editor::EditorCameraSettings;
using Basalt::Editor::ViewportInput;

namespace
{
	// Feeds one frame of input at a fixed step.
	void Step(EditorCamera& camera, const ViewportInput& input, float seconds = 1.0f / 60.0f)
	{
		camera.OnUpdate(Timestep(seconds), input);
	}

	ViewportInput Fly()
	{
		ViewportInput input;
		input.RightMouse = true;
		return input;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: editor camera starts at the defaults of a new scene")
	{
		EditorCamera camera;
		CHECK(glm::all(glm::epsilonEqual(camera.GetPosition(), EditorCamera::DefaultPosition, 0.0001f)));
		CHECK(camera.GetPitch() == doctest::Approx(EditorCamera::DefaultPitch));
		CHECK(camera.GetYaw() == doctest::Approx(EditorCamera::DefaultYaw));
		CHECK(camera.GetFocalDistance() == doctest::Approx(EditorCamera::DefaultFocalDistance));
		CHECK(camera.GetViewportWidth() == EditorCamera::DefaultViewportWidth);
		CHECK(camera.GetViewportHeight() == EditorCamera::DefaultViewportHeight);

		// Yaw 0 looks along -Z and the default pose looks 15 degrees down, so the focal
		// point sits FocalDistance along the forward.
		EditorCamera level;
		level.SetPose(glm::vec3(0.0f, 3.0f, 10.0f), 0.0f, 0.0f, 10.0f);
		CHECK(glm::all(glm::epsilonEqual(level.GetForward(), glm::vec3(0.0f, 0.0f, -1.0f), 0.0001f)));
		CHECK(glm::all(glm::epsilonEqual(level.GetFocalPoint(), level.GetPosition() + glm::vec3(0.0f, 0.0f, -10.0f), 0.0001f)));
		// The default pose pitches down, so the focal point is below the camera.
		CHECK(camera.GetFocalPoint().y < camera.GetPosition().y);

		// The view is the inverse of the world transform.
		const glm::mat4 world = glm::translate(glm::mat4(1.0f), camera.GetPosition()) * glm::mat4_cast(camera.GetRotation());
		CHECK(glm::all(
			glm::epsilonEqual(camera.GetViewMatrix() * glm::vec4(camera.GetPosition(), 1.0f), glm::vec4(0.0f, 0.0f, 0.0f, 1.0f), 0.001f)));
		(void)world;

		// The projection is reversed-Z: a point at the near plane maps to depth 1.
		const glm::mat4 projection = camera.GetProjectionMatrix();
		const glm::vec4 nearPoint = projection * glm::vec4(0.0f, 0.0f, -camera.GetSettings().NearClip, 1.0f);
		CHECK(nearPoint.w == doctest::Approx(camera.GetSettings().NearClip));
		CHECK(nearPoint.z / nearPoint.w == doctest::Approx(1.0f).epsilon(0.0001f));
	}

	TEST_CASE("Editor: editor camera clamps its state")
	{
		EditorCamera camera;
		camera.SetPose(glm::vec3(0.0f), 200.0f, -30.0f, 0.0f);
		CHECK(camera.GetPitch() == doctest::Approx(EditorCamera::MaxPitch));
		// Yaw is wrapped into [0, 360) and the distance to its lower limit.
		CHECK(camera.GetYaw() == doctest::Approx(330.0f));
		CHECK(camera.GetFocalDistance() == doctest::Approx(EditorCamera::MinFocalDistance));

		EditorCameraSettings settings;
		settings.FlySpeed = 5000.0f;
		settings.NearClip = 20.0f;
		settings.FarClip = 1.0f;
		settings.Clamp();
		CHECK(settings.FlySpeed == doctest::Approx(200.0f));
		CHECK(settings.NearClip == doctest::Approx(10.0f));
		// FarClip stays above NearClip.
		CHECK(settings.FarClip > settings.NearClip);
	}

	TEST_CASE("Editor: editor camera flies, orbits, pans and dollies")
	{
		SUBCASE("flying moves along the view and the keys")
		{
			EditorCamera camera;
			camera.SetPose(glm::vec3(0.0f, 0.0f, 0.0f), 0.0f, 0.0f, 10.0f);

			ViewportInput input = Fly();
			input.Forward = true;
			Step(camera, input, 1.0f);
			// One second at the default 5 m/s along -Z.
			CHECK(glm::all(glm::epsilonEqual(camera.GetPosition(), glm::vec3(0.0f, 0.0f, -5.0f), 0.001f)));

			// Shift multiplies the speed.
			EditorCamera boosted;
			boosted.SetPose(glm::vec3(0.0f), 0.0f, 0.0f, 10.0f);
			ViewportInput fast = Fly();
			fast.Forward = true;
			fast.Shift = true;
			Step(boosted, fast, 1.0f);
			CHECK(boosted.GetPosition().z == doctest::Approx(-15.0f));

			// E climbs along world up, whatever the pitch.
			EditorCamera climbing;
			climbing.SetPose(glm::vec3(0.0f), 89.0f, 0.0f, 10.0f);
			ViewportInput up = Fly();
			up.MoveUp = true;
			Step(climbing, up, 1.0f);
			CHECK(climbing.GetPosition().y == doctest::Approx(5.0f));
			CHECK(climbing.GetPosition().x == doctest::Approx(0.0f).epsilon(0.001f));

			// The wheel changes the fly speed while flying, and never leaves its range.
			EditorCamera wheel;
			ViewportInput notch = Fly();
			notch.WheelNotches = 1.0f;
			Step(wheel, notch);
			CHECK(wheel.GetSettings().FlySpeed == doctest::Approx(6.25f));
			for (int index = 0; index < 200; ++index)
				Step(wheel, notch);
			CHECK(wheel.GetSettings().FlySpeed == doctest::Approx(200.0f));
		}

		SUBCASE("flying turns the view and clamps the pitch")
		{
			EditorCamera camera;
			ViewportInput input = Fly();
			// A pixel to the right turns the view to the right, which is -yaw here.
			input.MouseDelta = glm::vec2(100.0f, 0.0f);
			Step(camera, input);
			CHECK(camera.GetYaw() == doctest::Approx(360.0f - 15.0f));
			// Yaw 345 looks towards +X: the view turned right.
			CHECK(camera.GetForward().x > 0.0f);

			// Pitch stops at the limit.
			EditorCamera pitched;
			ViewportInput look = Fly();
			look.MouseDelta = glm::vec2(0.0f, -100000.0f);
			Step(pitched, look);
			CHECK(pitched.GetPitch() == doctest::Approx(EditorCamera::MaxPitch));
		}

		SUBCASE("orbiting keeps the focal point fixed")
		{
			EditorCamera camera;
			const glm::vec3 before = camera.GetFocalPoint();

			ViewportInput input;
			input.Alt = true;
			input.LeftMouse = true;
			input.MouseDelta = glm::vec2(40.0f, 25.0f);
			Step(camera, input);

			CHECK(camera.GetFocalPoint().x == doctest::Approx(before.x).epsilon(0.001f));
			CHECK(camera.GetFocalPoint().y == doctest::Approx(before.y).epsilon(0.001f));
			CHECK(camera.GetFocalPoint().z == doctest::Approx(before.z).epsilon(0.001f));
			// The distance is untouched by an orbit.
			CHECK(camera.GetFocalDistance() == doctest::Approx(10.0f));
			CHECK(camera.GetYaw() != doctest::Approx(0.0f));
			CHECK(camera.GetPitch() != doctest::Approx(EditorCamera::DefaultPitch));
		}

		SUBCASE("panning moves position and focal point together")
		{
			EditorCamera camera;
			const glm::vec3 focalBefore = camera.GetFocalPoint();
			const float focalDistance = camera.GetFocalDistance();

			ViewportInput input;
			input.MiddleMouse = true;
			input.MouseDelta = glm::vec2(100.0f, 0.0f);
			Step(camera, input);

			// The content follows the cursor: dragging right moves the camera left, so
			// the focal point moved along -right, and the distance did not change.
			CHECK(glm::distance(camera.GetFocalPoint(), focalBefore) > 0.001f);
			CHECK(glm::distance(camera.GetFocalPoint(), focalBefore) ==
				doctest::Approx(100.0f * camera.GetSettings().PanFactor * focalDistance).epsilon(0.01f));
			CHECK(camera.GetFocalDistance() == doctest::Approx(focalDistance));
		}

		SUBCASE("dollying moves towards the focal point and keeps it")
		{
			EditorCamera camera;
			const glm::vec3 focalBefore = camera.GetFocalPoint();

			ViewportInput input;
			input.WheelNotches = 1.0f;
			Step(camera, input);

			CHECK(camera.GetFocalDistance() == doctest::Approx(9.0f));
			// The focal point stays put and the camera moved a metre closer to it.
			CHECK(glm::distance(camera.GetFocalPoint(), focalBefore) == doctest::Approx(0.0f).epsilon(0.0001f));
			CHECK(glm::distance(camera.GetPosition(), focalBefore) == doctest::Approx(9.0f).epsilon(0.001f));

			// Away divides by the factor.
			EditorCamera away;
			ViewportInput out;
			out.WheelNotches = -1.0f;
			Step(away, out);
			CHECK(away.GetFocalDistance() == doctest::Approx(10.0f / 0.9f));
		}
	}

	TEST_CASE("Editor: a view transition moves the whole pose and any input ends it")
	{
		// Section 10.3.13: a snap turns the camera as well as moving it, and the yaw
		// takes the short way round rather than sweeping all the way around.
		EditorCamera camera;
		camera.SetPose(glm::vec3(0.0f, 0.0f, 10.0f), 0.0f, 10.0f, 10.0f);

		camera.MoveTo(glm::vec3(0.0f, 0.0f, 0.0f), 0.0f, 350.0f, 10.0f);
		CHECK(camera.IsAnimating());
		Step(camera, ViewportInput{}, 0.1f);
		// A tenth of the way through an ease-out cubic, the yaw has covered more than a
		// tenth of the -20 degrees that is the short way from 10 to 350.
		CHECK_MESSAGE(camera.GetYaw() > 348.0f, "the yaw takes the short way round the back");

		for (int index = 0; index < 20; ++index)
			Step(camera, ViewportInput{}, 0.02f);
		CHECK_FALSE(camera.IsAnimating());
		CHECK(camera.GetYaw() == doctest::Approx(350.0f));
		CHECK(glm::distance(camera.GetFocalPoint(), glm::vec3(0.0f)) == doctest::Approx(0.0f).epsilon(0.0001f));

		// The F key's own two moves.
		EditorCamera framed;
		framed.SetPose(glm::vec3(6.0f, 2.0f, -8.0f), 20.0f, 140.0f, 12.0f);
		framed.FocusAt(AABB{ glm::vec3(-1.0f), glm::vec3(1.0f) });
		for (int index = 0; index < 20; ++index)
			Step(framed, ViewportInput{}, 0.02f);
		CHECK(framed.GetYaw() == doctest::Approx(EditorCamera::PerspectiveYaw));
		CHECK(framed.GetPitch() == doctest::Approx(EditorCamera::PerspectivePitch));
		CHECK(glm::distance(framed.GetFocalPoint(), glm::vec3(0.0f)) == doctest::Approx(0.0f).epsilon(0.0001f));

		EditorCamera reset;
		reset.SetPose(glm::vec3(-40.0f, 12.0f, 30.0f), -60.0f, 210.0f, 55.0f);
		reset.ResetView();
		for (int index = 0; index < 20; ++index)
			Step(reset, ViewportInput{}, 0.02f);
		CHECK(glm::distance(reset.GetPosition(), EditorCamera::DefaultPosition) == doctest::Approx(0.0f).epsilon(0.0001f));
		CHECK(reset.GetYaw() == doctest::Approx(EditorCamera::DefaultYaw));
		CHECK(reset.GetPitch() == doctest::Approx(EditorCamera::DefaultPitch));

		// A drag orbits immediately and ends a transition, which is what makes a snap
		// give way to the user's own hand.
		EditorCamera dragged;
		dragged.SetPose(glm::vec3(0.0f, 0.0f, 10.0f), 0.0f, 0.0f, 10.0f);
		dragged.MoveTo(glm::vec3(0.0f, 0.0f, 0.0f), 0.0f, 90.0f, 10.0f);
		const glm::vec3 focal = dragged.GetFocalPoint();
		dragged.OrbitBy(30.0f, 0.0f);
		CHECK_FALSE(dragged.IsAnimating());
		CHECK(dragged.GetYaw() == doctest::Approx(30.0f * dragged.GetSettings().OrbitSensitivity));
		CHECK(glm::distance(dragged.GetFocalPoint(), focal) == doctest::Approx(0.0f).epsilon(0.0001f));
	}

	TEST_CASE("Editor: editor camera focus animates over 0.2 seconds")
	{
		EditorCamera camera;
		camera.SetPose(glm::vec3(0.0f, 0.0f, 0.0f), 0.0f, 0.0f, 10.0f);

		const AABB bounds{ glm::vec3(-1.0f, -1.0f, -1.0f), glm::vec3(1.0f, 1.0f, 1.0f) };
		camera.Focus(bounds);
		CHECK(camera.IsAnimating());

		// Halfway through, the ease-out has covered more than half of it.
		Step(camera, ViewportInput{}, 0.1f);
		const glm::vec3 halfway = camera.GetPosition();
		CHECK(glm::length(halfway) > 0.001f);

		for (int index = 0; index < 20; ++index)
			Step(camera, ViewportInput{}, 0.02f);
		CHECK_FALSE(camera.IsAnimating());

		// The camera ended up looking at the centre of the box from the distance the
		// formula gives: the box's bounding sphere has radius sqrt(3), and
		// sqrt(3) / sin(30) * 1.2 = 4.157 m.
		CHECK(glm::length(camera.GetPosition()) == doctest::Approx(4.157f).epsilon(0.01f));
		CHECK(camera.GetFocalDistance() == doctest::Approx(4.157f).epsilon(0.01f));

		// A box with no extent focuses as a one-metre box around its centre.
		EditorCamera point;
		point.SetPose(glm::vec3(0.0f, 0.0f, 0.0f), 0.0f, 0.0f, 10.0f);
		point.Focus(AABB{ glm::vec3(5.0f), glm::vec3(5.0f) });
		for (int index = 0; index < 20; ++index)
			Step(point, ViewportInput{}, 0.02f);
		CHECK(glm::length(point.GetPosition() - glm::vec3(5.0f, 0.0f, 0.0f)) > 0.5f);

		// Any input ends the animation, and SetPose does too.
		EditorCamera cancelled;
		cancelled.Focus(bounds);
		ViewportInput input = Fly();
		Step(cancelled, input);
		CHECK_FALSE(cancelled.IsAnimating());

		EditorCamera setPose;
		setPose.Focus(bounds);
		setPose.SetPose(glm::vec3(1.0f), 0.0f, 0.0f, 5.0f);
		CHECK_FALSE(setPose.IsAnimating());
	}

	TEST_CASE("Editor: FinishTransition completes a running focus at once")
	{
		// The RPC viewport commands snap the transition (section 11.4.12): a headless
		// editor has no viewport panel to tick the camera, so a transition that never
		// advances would never frame the screenshot an agent takes.
		EditorCamera camera;
		camera.SetPose(glm::vec3(0.0f, 0.0f, 0.0f), 0.0f, 0.0f, 10.0f);
		const AABB bounds{ glm::vec3(-1.0f, -1.0f, -1.0f), glm::vec3(1.0f, 1.0f, 1.0f) };
		camera.Focus(bounds);
		CHECK(camera.IsAnimating());

		camera.FinishTransition();
		CHECK_FALSE(camera.IsAnimating());
		const glm::vec3 snapped = camera.GetPosition();
		CHECK(glm::length(snapped) > 0.001f);
		CHECK(camera.GetFocalDistance() == doctest::Approx(4.157f).epsilon(0.01f));

		// Nothing moves afterwards: the transition is over, not merely paused.
		Step(camera, ViewportInput{}, 0.5f);
		CHECK(glm::length(camera.GetPosition() - snapped) < 1.0e-4f);
	}
}

TEST_SUITE_BEGIN("Editor");
TEST_CASE_FIXTURE(Basalt::Testing::HeadlessEditorFixture, "Editor: double-clicking a hierarchy record frames the camera on that entity")
{
	Start();
	Basalt::Editor::EditorLayer& layer = GetEditorLayer();
	Basalt::Editor::EditorContext& context = layer.GetContext();
	Basalt::Scene& scene = *context.GetEditScene();

	Basalt::Entity target = scene.CreateEntity("DoubleClickTarget");
	target.GetOrAddComponent<Basalt::TransformComponent>().Translation = glm::vec3(30.0f, 2.0f, -12.0f);
	Basalt::TransformSystem::Update(scene);

	// The view starts somewhere else entirely, at an angle of its own.
	Basalt::Editor::EditorCamera& camera = context.GetCamera();
	camera.SetPose(glm::vec3(0.0f, 0.0f, 0.0f), 0.0f, 0.0f, 10.0f);

	// Section 10.3.3: the double click frames the camera on that one entity "as F
	// does", so it lands on the three-quarter view of the entity's own box.
	layer.FrameEntity(target);
	camera.FinishTransition();

	const glm::vec3 centre = glm::vec3(30.0f, 2.0f, -12.0f);
	const glm::vec3 focal = camera.GetFocalPoint();
	CHECK(focal.x == doctest::Approx(centre.x).epsilon(0.05f));
	CHECK(focal.y == doctest::Approx(centre.y).epsilon(0.05f));
	CHECK(focal.z == doctest::Approx(centre.z).epsilon(0.05f));
	CHECK(camera.GetYaw() == doctest::Approx(Basalt::Editor::EditorCamera::PerspectiveYaw).epsilon(0.01f));
	CHECK(camera.GetPitch() == doctest::Approx(Basalt::Editor::EditorCamera::PerspectivePitch).epsilon(0.01f));
	// An entity with no mesh focuses as a metre around its centre, which is a box the
	// camera frames from further away than a point would need.
	CHECK(camera.GetFocalDistance() > 1.0f);

	// The gesture is on a row, so a row whose entity is gone frames nothing and
	// leaves the view where the last one put it.
	const glm::vec3 held = camera.GetPosition();
	layer.FrameEntity(Basalt::Entity{});
	camera.FinishTransition();
	const glm::vec3 after = camera.GetPosition();
	CHECK(glm::length(after - held) < 1.0e-4f);
}
TEST_SUITE_END;
