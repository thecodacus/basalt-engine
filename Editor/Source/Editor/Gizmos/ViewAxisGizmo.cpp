// The orientation gizmo of the viewport, Editor/Source/Editor/Gizmos/ViewAxisGizmo.h.

#include "ViewAxisGizmo.h"

#include <algorithm>
#include <cmath>

namespace Basalt::Editor
{
	namespace
	{
		constexpr float DegreesToRadians = 0.017453292519943295f;

		// An axis that points straight at or away from the viewer has no screen direction
		// at all. Pointing it down is where a camera pitched slightly down -- which every
		// editor camera is, the default being -15 degrees -- would have put it, so the gizmo
		// does not flip between two answers as the pitch crosses zero.
		constexpr glm::vec2 DegenerateAxisDirection{ 0.0f, 1.0f };

		// Below this the projection is the degenerate case rather than a short axis.
		constexpr float DegenerateLength = 0.0001f;

		// The pitch limit of section 10.3.13: a camera with no roll cannot look straight up
		// or straight down, so the two vertical views stop just short of it.
		constexpr float VerticalViewPitch = -89.0f;

		// The screen direction of one world axis: its components along the camera's right
		// and up, with the vertical flipped because the screen's +Y is down.
		glm::vec2 ProjectAxis(const glm::vec3& axis, const glm::vec3& right, const glm::vec3& up)
		{
			const glm::vec2 projected{ glm::dot(axis, right), -glm::dot(axis, up) };
			const float length = glm::length(projected);
			if (length < DegenerateLength) return DegenerateAxisDirection;
			return projected / length;
		}
	} // namespace

	ViewAxisScreen ProjectViewAxes(const float yawDegrees, const float pitchDegrees)
	{
		const float yaw = yawDegrees * DegreesToRadians;
		const float pitch = pitchDegrees * DegreesToRadians;

		// The camera's basis, in the order EditorCamera::GetRotation applies it: a yaw
		// about +Y and then a pitch about the camera's own +X, and never a roll.
		const glm::vec3 forward{ -std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch) };
		const glm::vec3 right{ std::cos(yaw), 0.0f, -std::sin(yaw) };
		// With no roll the up is right crossed with forward, which leaves +Y up at a
		// zero pitch and tips it back as the camera looks down.
		const glm::vec3 up{ right.y * forward.z - right.z * forward.y, right.z * forward.x - right.x * forward.z,
			right.x * forward.y - right.y * forward.x };

		ViewAxisScreen axes;
		axes.X = ProjectAxis(glm::vec3(1.0f, 0.0f, 0.0f), right, up);
		axes.Y = ProjectAxis(glm::vec3(0.0f, 1.0f, 0.0f), right, up);
		axes.Z = ProjectAxis(glm::vec3(0.0f, 0.0f, 1.0f), right, up);
		return axes;
	}

	glm::vec2 ViewAxisGizmoCentre(const glm::vec2 imageSize, const float radius, const float margin)
	{
		// The top-right corner: the screen's +Y is down, so "top" is the margin plus the
		// radius, and only the horizontal side is measured from the far edge.
		return glm::vec2{ glm::max(margin, imageSize.x - margin - radius), glm::min(imageSize.y - margin, margin + radius) };
	}

	glm::vec2 ViewAxisEnd(const glm::vec2 centre, const float radius, const ViewAxisScreen& axes, const ViewAxis axis)
	{
		glm::vec2 direction = axes.X;
		switch (axis)
		{
			case ViewAxis::X:
				direction = axes.X;
				break;
			case ViewAxis::Y:
				direction = axes.Y;
				break;
			case ViewAxis::Z:
				direction = axes.Z;
				break;
		}
		return centre + direction * radius;
	}

	ViewGizmoHit HitTestViewAxisGizmo(const glm::vec2 cursor, const glm::vec2 centre, const float radius, const float labelRadius,
		const ViewAxisScreen& axes, ViewAxis& axisOut)
	{
		// The nearer end wins where two labels overlap, which they do at the
		// orientations that put two axes almost on top of each other on screen.
		ViewAxis nearest = ViewAxis::X;
		float nearestDistance = labelRadius;
		bool found = false;
		const ViewAxis every[3] = { ViewAxis::X, ViewAxis::Y, ViewAxis::Z };
		for (const ViewAxis axis : every)
		{
			const float distance = glm::distance(cursor, ViewAxisEnd(centre, radius, axes, axis));
			if (distance > nearestDistance) continue;
			nearestDistance = distance;
			nearest = axis;
			found = true;
		}
		if (found)
		{
			axisOut = nearest;
			return ViewGizmoHit::Axis;
		}

		if (glm::distance(cursor, centre) <= radius) return ViewGizmoHit::Orbit;
		return ViewGizmoHit::None;
	}

	ViewGizmoHit HitTestViewAxisGizmoAtScreen(const glm::vec2 cursor, const glm::vec2 imageOrigin, const glm::vec2 imageSize,
		const ViewAxisScreen& axes, const float radius, const float labelRadius, const float margin, ViewAxis& axisOut)
	{
		// One coordinate space for both: the centre the widget is drawn at, in the same
		// numbers the cursor arrives in.
		const glm::vec2 centre = ViewAxisGizmoCentre(imageSize, radius, margin) + imageOrigin;
		return HitTestViewAxisGizmo(cursor, centre, radius, labelRadius, axes, axisOut);
	}

	void ViewForAxis(const ViewAxis axis, const float currentYawDegrees, float& yawDegrees, float& pitchDegrees)
	{
		// Clicking an axis puts the camera on that axis looking back at the subject: X
		// is the right-hand view and looks along -X, Z the front view along -Z, and the
		// two vertical views are the pitch limit, because a camera with no roll cannot
		// look straight up or down.
		switch (axis)
		{
			case ViewAxis::X:
				yawDegrees = 90.0f;
				pitchDegrees = 0.0f;
				break;
			case ViewAxis::Y:
				// "From above" says nothing about which way is north, so the view keeps
				// the yaw the user had turned to.
				yawDegrees = currentYawDegrees;
				pitchDegrees = VerticalViewPitch;
				break;
			case ViewAxis::Z:
				yawDegrees = 0.0f;
				pitchDegrees = 0.0f;
				break;
		}

		float wrapped = std::fmod(yawDegrees, 360.0f);
		if (wrapped < 0.0f) wrapped += 360.0f;
		yawDegrees = wrapped;
		pitchDegrees = std::clamp(pitchDegrees, -89.0f, 89.0f);
	}
} // namespace Basalt::Editor
