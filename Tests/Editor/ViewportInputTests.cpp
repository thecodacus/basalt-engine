// The viewport's mouse, docs/design/10-Editor.md sections 10.3.1 and 10.1.1 step 4:
// the orientation gizmo's geometry -- where the three axes land on the screen, what a
// cursor over them hits, and which view an axis asks for -- and the gate that decides
// whether the viewport takes this frame's input at all.
//
// Neither needs a GPU, and neither needs a window: the gizmo's hit test is the same pure
// function the drawing calls, and the gate is three booleans.

#include "Editor/Gizmos/ViewAxisGizmo.h"
#include "Editor/Panels/ViewportPanel.h"

#include <doctest.h>
#include <glm/glm.hpp>

using Basalt::Editor::HitTestViewAxisGizmo;
using Basalt::Editor::ProjectViewAxes;
using Basalt::Editor::RouteViewportInput;
using Basalt::Editor::ViewAxis;
using Basalt::Editor::ViewAxisEnd;
using Basalt::Editor::ViewAxisGizmoCentre;
using Basalt::Editor::ViewAxisScreen;
using Basalt::Editor::ViewForAxis;
using Basalt::Editor::ViewGizmoHit;
using Basalt::Editor::ViewportInputGate;

namespace
{
	// A direction on screen, compared component by component: doctest's Approx is for
	// scalars.
	void CheckDirection(const glm::vec2& actual, const glm::vec2& expected, double epsilon = 0.0001)
	{
		CHECK(actual.x == doctest::Approx(expected.x).epsilon(epsilon));
		CHECK(actual.y == doctest::Approx(expected.y).epsilon(epsilon));
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: the orientation gizmo projects the axes, hit-tests them and maps them to views")
	{
		SUBCASE("the axes appear where the camera's own basis puts them")
		{
			// The default view of section 10.3.13: yaw 0 and a pitch of -15 degrees, so the
			// camera looks slightly down. X is to the right, Y is up, and Z -- which points
			// back at the viewer -- appears to point down, because looking down makes the
			// ground plane's far edge rise towards the horizon.
			const ViewAxisScreen axes = ProjectViewAxes(0.0f, -15.0f);
			CheckDirection(axes.X, glm::vec2{ 1.0f, 0.0f });
			CheckDirection(axes.Y, glm::vec2{ 0.0f, -1.0f });
			CheckDirection(axes.Z, glm::vec2{ 0.0f, 1.0f });

			// Every direction is a unit vector, whatever the orientation: the gizmo is a
			// tripod that turns, not a projection that foreshortens.
			const float yaws[4] = { 0.0f, 90.0f, 200.0f, -35.0f };
			const float pitches[3] = { -89.0f, 0.0f, 45.0f };
			for (const float yaw : yaws)
			{
				for (const float pitch : pitches)
				{
					const ViewAxisScreen turned = ProjectViewAxes(yaw, pitch);
					CHECK(glm::length(turned.X) == doctest::Approx(1.0f).epsilon(0.0001f));
					CHECK(glm::length(turned.Y) == doctest::Approx(1.0f).epsilon(0.0001f));
					CHECK(glm::length(turned.Z) == doctest::Approx(1.0f).epsilon(0.0001f));
				}
			}

			// An axis pointing straight at the viewer has no screen direction, and the gizmo
			// points it down rather than answering with a zero vector.
			const ViewAxisScreen front = ProjectViewAxes(0.0f, 0.0f);
			CheckDirection(front.Z, glm::vec2{ 0.0f, 1.0f });
		}

		SUBCASE("the disc sits in the image's top-right corner and the ends sit on its rim")
		{
			const glm::vec2 centre = ViewAxisGizmoCentre(glm::vec2{ 640.0f, 420.0f }, 44.0f, 20.0f);
			// The screen's +Y is down, so the corner is measured from the top edge.
			CheckDirection(centre, glm::vec2{ 576.0f, 64.0f });
			CHECK(centre.x + 44.0f + 20.0f == doctest::Approx(640.0f));
			CHECK(centre.y - 44.0f - 20.0f == doctest::Approx(0.0f));

			// An image too small for the gizmo keeps it on screen rather than at a negative
			// coordinate, or past the bottom edge.
			const glm::vec2 tiny = ViewAxisGizmoCentre(glm::vec2{ 30.0f, 30.0f }, 44.0f, 20.0f);
			CheckDirection(tiny, glm::vec2{ 20.0f, 10.0f });

			const ViewAxisScreen axes = ProjectViewAxes(0.0f, -15.0f);
			CheckDirection(ViewAxisEnd(centre, 44.0f, axes, ViewAxis::X), centre + glm::vec2{ 44.0f, 0.0f });
			CheckDirection(ViewAxisEnd(centre, 44.0f, axes, ViewAxis::Y), centre + glm::vec2{ 0.0f, -44.0f });
		}

		SUBCASE("a cursor hits an end, the disc, or nothing")
		{
			const glm::vec2 centre{ 100.0f, 100.0f };
			const ViewAxisScreen axes = ProjectViewAxes(0.0f, -15.0f);
			ViewAxis axis = ViewAxis::Z;

			CHECK(HitTestViewAxisGizmo(centre + glm::vec2{ 50.0f, 0.0f }, centre, 44.0f, 12.0f, axes, axis) == ViewGizmoHit::Axis);
			CHECK(axis == ViewAxis::X);
			CHECK(HitTestViewAxisGizmo(centre + glm::vec2{ 0.0f, -50.0f }, centre, 44.0f, 12.0f, axes, axis) == ViewGizmoHit::Axis);
			CHECK(axis == ViewAxis::Y);
			CHECK(HitTestViewAxisGizmo(centre + glm::vec2{ 0.0f, 50.0f }, centre, 44.0f, 12.0f, axes, axis) == ViewGizmoHit::Axis);
			CHECK(axis == ViewAxis::Z);

			// The disc orbits, and just outside it nothing does -- which is what lets a click
			// beside the gizmo pick the entity behind it.
			CHECK(HitTestViewAxisGizmo(centre + glm::vec2{ 25.0f, 25.0f }, centre, 44.0f, 12.0f, axes, axis) == ViewGizmoHit::Orbit);
			CHECK(HitTestViewAxisGizmo(centre + glm::vec2{ 0.0f, 30.0f }, centre, 44.0f, 12.0f, axes, axis) == ViewGizmoHit::Orbit);
			CHECK(HitTestViewAxisGizmo(centre + glm::vec2{ 200.0f, 0.0f }, centre, 44.0f, 12.0f, axes, axis) == ViewGizmoHit::None);

			// The label's rim is where the orbit gives way to the click: the same point one
			// pixel either side of it answers differently.
			CHECK(HitTestViewAxisGizmo(centre + glm::vec2{ 0.0f, 31.0f }, centre, 44.0f, 12.0f, axes, axis) == ViewGizmoHit::Orbit);
			CHECK(HitTestViewAxisGizmo(centre + glm::vec2{ 0.0f, 33.0f }, centre, 44.0f, 12.0f, axes, axis) == ViewGizmoHit::Axis);
		}

		SUBCASE("an axis click asks for the view from that axis")
		{
			float yaw = 0.0f;
			float pitch = 0.0f;

			// X is the right-hand view: the camera stands on +X and looks along -X, which is
			// a yaw of 90 and no pitch.
			ViewForAxis(ViewAxis::X, 200.0f, yaw, pitch);
			CHECK(yaw == doctest::Approx(90.0f));
			CHECK(pitch == doctest::Approx(0.0f));

			// Z is the front view, looking along -Z.
			ViewForAxis(ViewAxis::Z, 200.0f, yaw, pitch);
			CHECK(yaw == doctest::Approx(0.0f));
			CHECK(pitch == doctest::Approx(0.0f));

			// The top view keeps the yaw the user turned to, and stops at the pitch limit
			// because a camera with no roll cannot look straight down.
			ViewForAxis(ViewAxis::Y, 200.0f, yaw, pitch);
			CHECK(yaw == doctest::Approx(200.0f));
			CHECK(pitch == doctest::Approx(-89.0f));

			// A yaw outside a turn comes back into [0, 360).
			ViewForAxis(ViewAxis::X, -90.0f, yaw, pitch);
			CHECK(yaw == doctest::Approx(90.0f));
		}

		SUBCASE("the hit region is the widget the user sees, wherever the image sits")
		{
			// The viewport image is not at the window's origin: it sits beside the
			// hierarchy and above the dock. These are the numbers of a 1264x784 editor at
			// the default layout, which is the case that used to break -- a cursor was
			// measured against the disc's centre in image coordinates while the widget was
			// drawn at that centre plus the image origin, so the hit region trailed the
			// widget up and to the left and nothing on the gizmo ever did anything.
			constexpr float Radius = 44.0f;
			constexpr float LabelRadius = 12.0f;
			constexpr float Margin = 20.0f;
			const glm::vec2 origin{ 258.0f, 110.0f };
			const glm::vec2 imageSize{ 744.0f, 423.0f };
			const ViewAxisScreen axes = ProjectViewAxes(45.0f, -30.0f);

			// Where DrawOrientationGizmo puts the widget.
			const glm::vec2 drawn = ViewAxisGizmoCentre(imageSize, Radius, Margin) + origin;

			ViewAxis axis = ViewAxis::X;

			// The middle of the disc, and every point of it inside the radius, orbits.
			CHECK(HitTestViewAxisGizmoAtScreen(drawn, origin, imageSize, axes, Radius, LabelRadius, Margin, axis) == ViewGizmoHit::Orbit);
			const glm::vec2 inside = drawn + glm::vec2{ 30.0f, -20.0f };
			CHECK(glm::length(inside - drawn) < Radius);
			CHECK(HitTestViewAxisGizmoAtScreen(inside, origin, imageSize, axes, Radius, LabelRadius, Margin, axis) == ViewGizmoHit::Orbit);

			// Each end hits its own axis, in screen coordinates as well.
			for (int index = 0; index < 3; ++index)
			{
				const ViewAxis wanted = static_cast<ViewAxis>(index);
				const glm::vec2 end = ViewAxisEnd(drawn, Radius, axes, wanted);
				const ViewGizmoHit hit = HitTestViewAxisGizmoAtScreen(end, origin, imageSize, axes, Radius, LabelRadius, Margin, axis);
				CHECK(hit == ViewGizmoHit::Axis);
				CHECK(axis == wanted);
			}

			// And the point the old code tested -- the centre without the image origin --
			// is empty viewport, which is the bug in one line.
			CHECK(HitTestViewAxisGizmoAtScreen(ViewAxisGizmoCentre(imageSize, Radius, Margin), origin, imageSize, axes, Radius, LabelRadius,
					  Margin, axis) == ViewGizmoHit::None);

			// An image at the origin behaves the same way, so the fix is the mapping and
			// not a fudge for one layout.
			const glm::vec2 zero{ 0.0f, 0.0f };
			CHECK(HitTestViewAxisGizmoAtScreen(ViewAxisGizmoCentre(imageSize, Radius, Margin), zero, imageSize, axes, Radius, LabelRadius,
					  Margin, axis) == ViewGizmoHit::Orbit);
		}
	}

	TEST_CASE("Editor: the viewport takes the wheel only while the pointer is over it")
	{
		// Section 10.1.1 step 4: hovered or focused, and not while a text field elsewhere is
		// typing. The wheel and the mouse buttons are stricter, because ImGui hands them to
		// the focused window from anywhere in the application.
		{
			const ViewportInputGate over = RouteViewportInput(true, false, false);
			CHECK(over.Camera);
			CHECK(over.Wheel);
			CHECK(over.Pointer);
		}
		{
			const ViewportInputGate focused = RouteViewportInput(false, true, false);
			CHECK_MESSAGE(focused.Camera, "a clicked-in viewport keeps the keys it was given");
			CHECK_MESSAGE(!focused.Wheel, "but it does not zoom while the pointer scrolls another panel");
			CHECK_MESSAGE(!focused.Pointer, "and it does not orbit while the pointer drags one");
		}
		{
			const ViewportInputGate away = RouteViewportInput(false, false, false);
			CHECK(!away.Camera);
			CHECK(!away.Wheel);
			CHECK(!away.Pointer);
		}
		{
			// A text field in another panel takes the keys, and with them the viewport's
			// input: it is not the viewport's own field, so the panel under the cursor loses
			// both halves.
			const ViewportInputGate typing = RouteViewportInput(true, false, true);
			CHECK(!typing.Camera);
			CHECK(!typing.Wheel);
			CHECK(!typing.Pointer);
		}
		{
			// Unless the viewport is the one with the focus, which is when the field being
			// typed into is its own business.
			const ViewportInputGate ownField = RouteViewportInput(true, true, true);
			CHECK(ownField.Camera);
			CHECK(ownField.Wheel);
			CHECK(ownField.Pointer);
		}
	}
}
