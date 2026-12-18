// EditorCamera, docs/design/10-Editor.md section 10.3.13.

#include "EditorCamera.h"

#include "Basalt/Asset/Mesh.h"
#include "Basalt/Math/Projection.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>

namespace Basalt::Editor
{
	namespace
	{
		constexpr float DegreesToRadians = 0.017453292519943295f;

		float ClampFloat(float value, float low, float high)
		{
			return std::clamp(value, low, high);
		}

		// Yaw is wrapped into [0, 360) (section 10.3.13).
		float WrapYaw(float yaw)
		{
			float wrapped = std::fmod(yaw, 360.0f);
			if (wrapped < 0.0f) wrapped += 360.0f;
			return wrapped;
		}
	} // namespace

	void EditorCameraSettings::Clamp()
	{
		FlySpeed = ClampFloat(FlySpeed, 0.1f, 200.0f);
		BoostMultiplier = ClampFloat(BoostMultiplier, 1.0f, 10.0f);
		LookSensitivity = ClampFloat(LookSensitivity, 0.01f, 1.0f);
		OrbitSensitivity = ClampFloat(OrbitSensitivity, 0.01f, 2.0f);
		PanFactor = ClampFloat(PanFactor, 0.0001f, 0.1f);
		DollyFactor = ClampFloat(DollyFactor, 0.5f, 0.99f);
		FieldOfView = ClampFloat(FieldOfView, 10.0f, 120.0f);
		NearClip = ClampFloat(NearClip, 0.001f, 10.0f);
		// FarClip stays greater than NearClip, as the table requires.
		FarClip = ClampFloat(std::max(FarClip, NearClip * 1.001f), NearClip, 1000000.0f);
	}

	void EditorCamera::Normalize()
	{
		m_Pitch = ClampFloat(m_Pitch, -MaxPitch, MaxPitch);
		m_Yaw = WrapYaw(m_Yaw);
		m_FocalDistance = ClampFloat(m_FocalDistance, MinFocalDistance, MaxFocalDistance);
		m_Settings.Clamp();
	}

	void EditorCamera::ApplyOrbit()
	{
		// The focal point stays where it was: the position is the stored focal point
		// pulled back along the new forward by the focal distance.
		m_Position = m_OrbitFocalPoint - GetForward() * m_FocalDistance;
	}

	void EditorCamera::SetPose(glm::vec3 position, float pitchDegrees, float yawDegrees, float focalDistance)
	{
		m_Position = position;
		m_Pitch = pitchDegrees;
		m_Yaw = yawDegrees;
		m_FocalDistance = focalDistance;
		// A pose set by hand ends any focus animation.
		m_FocusElapsed = FocusDuration;
		Normalize();
	}

	void EditorCamera::SetViewportSize(uint32_t width, uint32_t height)
	{
		m_ViewportWidth = width;
		m_ViewportHeight = height;
	}

	void EditorCamera::OnUpdate(Timestep delta, const ViewportInput& input)
	{
		const float seconds = delta.GetSeconds();
		m_Flying = input.RightMouse;

		// The focus animation owns the pose while it runs; any input ends it.
		const bool focusing = IsFocusing();
		if (focusing &&
			(input.MouseDelta.x != 0.0f || input.MouseDelta.y != 0.0f || input.WheelNotches != 0.0f || input.RightMouse ||
				input.LeftMouse || input.MiddleMouse))
		{
			m_FocusElapsed = FocusDuration;
		}

		if (input.RightMouse)
		{
			// Fly: the mouse turns the view and the keys move.
			m_Yaw += -input.MouseDelta.x * m_Settings.LookSensitivity;
			m_Pitch += -input.MouseDelta.y * m_Settings.LookSensitivity;

			const float speed = m_Settings.FlySpeed * (input.Shift ? m_Settings.BoostMultiplier : 1.0f) * seconds;
			const glm::vec3 forward = GetForward();
			const glm::vec3 right = GetRight();
			glm::vec3 movement{ 0.0f };
			if (input.Forward) movement += forward;
			if (input.Backward) movement -= forward;
			if (input.StrafeRight) movement += right;
			if (input.StrafeLeft) movement -= right;
			if (input.MoveUp) movement += glm::vec3(0.0f, 1.0f, 0.0f);
			if (input.MoveDown) movement -= glm::vec3(0.0f, 1.0f, 0.0f);

			const float length = glm::length(movement);
			if (length > 0.0f) m_Position += movement / length * speed;

			// The wheel changes the fly speed while flying.
			if (input.WheelNotches > 0.0f) m_Settings.FlySpeed *= std::pow(1.25f, input.WheelNotches);
			if (input.WheelNotches < 0.0f) m_Settings.FlySpeed *= std::pow(0.8f, -input.WheelNotches);
			m_Settings.FlySpeed = ClampFloat(m_Settings.FlySpeed, 0.1f, 200.0f);
		}
		else if (input.Alt && input.LeftMouse)
		{
			// Orbit: the view turns by the sensitivity per pixel and the position moves
			// so the focal point does not. Dragging right swings the camera to the right
			// of the subject and dragging down lifts it above it.
			const glm::vec3 focal = GetFocalPoint();
			m_Yaw += input.MouseDelta.x * m_Settings.OrbitSensitivity;
			m_Pitch -= input.MouseDelta.y * m_Settings.OrbitSensitivity;
			// The position has to be recomputed with the *new* orientation but the *old*
			// focal point, which is what ApplyOrbit does after the caller stored it.
			m_OrbitFocalPoint = focal;
			ApplyOrbit();
		}
		else if (input.MiddleMouse)
		{
			// Pan: the position and the focal point travel together along the camera's
			// right and up, scaled by the focal distance so the pan feels the same at
			// every distance. The content follows the cursor.
			const float scale = m_Settings.PanFactor * m_FocalDistance;
			const glm::vec3 offset = (-GetRight() * input.MouseDelta.x + GetUp() * input.MouseDelta.y) * scale;
			m_Position += offset;
		}

		if (!input.RightMouse && input.WheelNotches != 0.0f)
		{
			// Dolly: towards the target multiplies the distance by DollyFactor, away
			// divides by it, and the position moves so the focal point stays fixed.
			const glm::vec3 focal = GetFocalPoint();
			if (input.WheelNotches > 0.0f)
			{
				m_FocalDistance *= std::pow(m_Settings.DollyFactor, input.WheelNotches);
			}
			else
			{
				m_FocalDistance /= std::pow(m_Settings.DollyFactor, -input.WheelNotches);
			}
			m_FocalDistance = ClampFloat(m_FocalDistance, MinFocalDistance, MaxFocalDistance);
			m_Position = focal - GetForward() * m_FocalDistance;
		}

		if (IsFocusing())
		{
			// Ease-out over the section 10.3.13 duration, keeping the orientation.
			m_FocusElapsed += seconds;
			const float t = ClampFloat(m_FocusElapsed / FocusDuration, 0.0f, 1.0f);
			const float eased = 1.0f - std::pow(1.0f - t, 3.0f);
			m_Position = glm::mix(m_FocusStart, m_FocusTargetPosition, eased);
			m_FocalDistance = glm::mix(m_FocusStartDistance, m_FocusTargetDistance, eased);
		}

		Normalize();
	}

	void EditorCamera::Focus(const Basalt::AABB& bounds)
	{
		const glm::vec3 centre = (bounds.Min + bounds.Max) * 0.5f;
		const glm::vec3 extent = bounds.Max - bounds.Min;
		// A box with no extent gets a one-metre box around its centre, which is what an
		// entity without bounds focuses as (section 10.3.13).
		const glm::vec3 size = glm::max(extent, glm::vec3(1.0f));
		const float radius = glm::length(size) * 0.5f;

		const float halfFov = m_Settings.FieldOfView * 0.5f * DegreesToRadians;
		const float distance = std::max(radius, 0.5f) / std::sin(halfFov) * 1.2f;

		m_FocusStart = m_Position;
		m_FocusStartDistance = m_FocalDistance;
		m_FocusTargetDistance = ClampFloat(distance, MinFocalDistance, MaxFocalDistance);
		// The orientation does not change, so the target position is the focal point
		// pulled back along the current forward.
		m_FocusTargetPosition = centre - GetForward() * m_FocusTargetDistance;
		m_FocusElapsed = 0.0f;
	}

	glm::quat EditorCamera::GetRotation() const
	{
		// Yaw about +Y, then pitch about the camera's own +X, and never a roll.
		const glm::quat yawRotation = glm::angleAxis(m_Yaw * DegreesToRadians, glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::quat pitchRotation = glm::angleAxis(m_Pitch * DegreesToRadians, glm::vec3(1.0f, 0.0f, 0.0f));
		return yawRotation * pitchRotation;
	}

	glm::vec3 EditorCamera::GetForward() const
	{
		// -Z by the rotation: yaw 0 looks along -Z and yaw grows to the left.
		return GetRotation() * glm::vec3(0.0f, 0.0f, -1.0f);
	}

	glm::vec3 EditorCamera::GetRight() const
	{
		return GetRotation() * glm::vec3(1.0f, 0.0f, 0.0f);
	}

	glm::vec3 EditorCamera::GetUp() const
	{
		return GetRotation() * glm::vec3(0.0f, 1.0f, 0.0f);
	}

	glm::vec3 EditorCamera::GetFocalPoint() const
	{
		return m_Position + GetForward() * m_FocalDistance;
	}

	glm::mat4 EditorCamera::GetViewMatrix() const
	{
		const glm::mat4 world = glm::translate(glm::mat4(1.0f), m_Position) * glm::mat4_cast(GetRotation());
		return glm::inverse(world);
	}

	glm::mat4 EditorCamera::GetProjectionMatrix() const
	{
		const float aspect = m_ViewportHeight == 0 ? 1.0f : static_cast<float>(m_ViewportWidth) / static_cast<float>(m_ViewportHeight);
		return Math::PerspectiveReversedZ(m_Settings.FieldOfView * DegreesToRadians, aspect, m_Settings.NearClip, m_Settings.FarClip);
	}

	glm::mat4 EditorCamera::GetGizmoProjection() const
	{
		const float aspect = m_ViewportHeight == 0 ? 1.0f : static_cast<float>(m_ViewportWidth) / static_cast<float>(m_ViewportHeight);
		// The zero-to-one variant, not glm::perspective: ImGuizmo unprojects the mouse
		// at clip depths 0 and 1 and treats the first as the near plane, so a -1..1
		// projection would put the drag plane halfway to the far plane.
		return glm::perspectiveRH_ZO(m_Settings.FieldOfView * DegreesToRadians, aspect, m_Settings.NearClip, m_Settings.FarClip);
	}
} // namespace Basalt::Editor
