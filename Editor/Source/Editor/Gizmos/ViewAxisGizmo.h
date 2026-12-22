// The orientation gizmo of the viewport, docs/design/10-Editor.md section 10.3.1.
//
// A tripod of the three world axes in the scene image's top-right corner: it turns
// with the camera, dragging it orbits the view, and clicking one of its ends puts the
// camera on that axis. The geometry is here and nowhere near ImGui or the window, so
// the hit test a mouse position answers is the same one the drawing uses and a test
// can ask it without a GPU (§13.2.1).
//
// Main thread only.

#pragma once

#include "Basalt/Core/Base.h"

#include <glm/glm.hpp>

namespace Basalt::Editor
{
	// The three world axes, in the order the gizmo draws them.
	enum class ViewAxis
	{
		X = 0,
		Y = 1,
		Z = 2,
	};

	// What a cursor is over: one of the axis ends, the disc that dragging orbits, or
	// nothing the gizmo cares about.
	enum class ViewGizmoHit
	{
		None = 0,
		Orbit,
		Axis,
	};

	// The three world axes as they appear on screen for one camera orientation: unit
	// length, +X right and +Y down, which is ImGui's screen space.
	struct ViewAxisScreen
	{
		glm::vec2 X{ 1.0f, 0.0f };
		glm::vec2 Y{ 0.0f, -1.0f };
		glm::vec2 Z{ 0.0f, 1.0f };
	};

	// Section 10.3.13's camera orientation, as the angles the camera stores them: yaw
	// about +Y and then pitch about the camera's own +X, with 0 = looking along -Z.
	[[nodiscard]] ViewAxisScreen ProjectViewAxes(float yawDegrees, float pitchDegrees);

	// Where the gizmo sits inside an image of `imageSize`: `radius + margin` in from the
	// top-right corner, which is the corner section 10.3.1 names. The image's +Y is down,
	// so the vertical side is measured from the top edge and the horizontal one from the
	// right.
	[[nodiscard]] glm::vec2 ViewAxisGizmoCentre(glm::vec2 imageSize, float radius, float margin);

	// The end of one axis: the centre pushed out along it by `radius`.
	[[nodiscard]] glm::vec2 ViewAxisEnd(glm::vec2 centre, float radius, const ViewAxisScreen& axes, ViewAxis axis);

	// What the cursor is over. A cursor within `labelRadius` of an axis end hits that
	// axis -- the nearer end when two are both under it -- one inside the disc hits
	// Orbit, and anything else hits nothing, so a click beside the gizmo still picks
	// the entity behind it.
	[[nodiscard]] ViewGizmoHit HitTestViewAxisGizmo(
		glm::vec2 cursor, glm::vec2 centre, float radius, float labelRadius, const ViewAxisScreen& axes, ViewAxis& axisOut);

	// The same test for a cursor in the coordinates the widget is drawn in. The viewport
	// draws its image inside a panel, so the gizmo's centre is `imageOrigin` plus the
	// corner inset of `imageSize`, and a screen-space cursor has to be measured against
	// that. Keeping the two together is the point of this overload: a caller that has
	// the centre in image space and the cursor in screen space hit-tests a widget that
	// is not the one on screen, and every click on it lands in empty viewport.
	[[nodiscard]] ViewGizmoHit HitTestViewAxisGizmoAtScreen(glm::vec2 cursor, glm::vec2 imageOrigin, glm::vec2 imageSize,
		const ViewAxisScreen& axes, float radius, float labelRadius, float margin, ViewAxis& axisOut);

	// The orientation an axis click asks for: the camera looking at its subject from
	// that axis, so clicking X is the right-hand view, Z the front and Y the top. The
	// two vertical views keep the yaw the user turned to, because "from above" says
	// nothing about which way is north; everything else is exact. `currentYaw` is the
	// camera's yaw now, and the two angles come back clamped to what a pitch allows.
	void ViewForAxis(ViewAxis axis, float currentYawDegrees, float& yawDegrees, float& pitchDegrees);
} // namespace Basalt::Editor
