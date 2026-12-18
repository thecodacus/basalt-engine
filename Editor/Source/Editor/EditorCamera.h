// EditorCamera, docs/design/10-Editor.md section 10.3.13: the free camera of the
// Viewport in Edit and Simulate. Main thread only, and it has no roll.
//
// The camera owns no input of its own: the Viewport panel turns mouse and key state
// into one ViewportInput snapshot and hands it to OnUpdate, which is why this file
// knows nothing about key codes, the cursor or the window. Hiding and locking the
// cursor while flying is the Viewport panel's job, because only it owns the window.

#pragma once

#include "Basalt/Asset/Mesh.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Time.h"

#include <glm/glm.hpp>

namespace Basalt::Editor
{
	// Section 10.3.13's `EditorCameraSettings`, persisted as `EditorSettings.Camera`
	// (section 10.7.1). The ranges are the table's; `Clamp` applies them, which is what
	// the settings panel does after it loads a file.
	struct EditorCameraSettings
	{
		// Metres per second.
		float FlySpeed = 5.0f;
		// Applied while Shift is held.
		float BoostMultiplier = 3.0f;
		// Degrees per pixel of look.
		float LookSensitivity = 0.15f;
		// Degrees per pixel of orbit.
		float OrbitSensitivity = 0.3f;
		// Metres per pixel per metre of focal distance.
		float PanFactor = 0.0015f;
		// Distance multiplier per wheel notch towards the target.
		float DollyFactor = 0.9f;
		// Degrees, vertical.
		float FieldOfView = 60.0f;
		float NearClip = 0.05f;
		float FarClip = 5000.0f;

		// Clamps every field to its range and keeps FarClip above NearClip.
		void Clamp();
	};

	// One frame of viewport input (section 10.3.13). The viewport panel fills it;
	// deltas are in viewport pixels and the wheel counts notches, positive away from
	// the user.
	struct ViewportInput
	{
		glm::vec2 MouseDelta{ 0.0f, 0.0f };
		float WheelNotches = 0.0f;

		// Held right now.
		bool LeftMouse = false;
		bool RightMouse = false;
		bool MiddleMouse = false;
		bool Alt = false;
		bool Shift = false;

		// The fly keys: W/S along forward, A/D along right, E/Q along world up.
		bool Forward = false;
		bool Backward = false;
		bool StrafeLeft = false;
		bool StrafeRight = false;
		bool MoveUp = false;
		bool MoveDown = false;
	};

	class EditorCamera
	{
	public:
		// The pose of a scene opened for the first time (section 10.3.13).
		static constexpr glm::vec3 DefaultPosition{ 0.0f, 3.0f, 10.0f };
		static constexpr float DefaultPitch = -15.0f;
		static constexpr float DefaultYaw = 0.0f;
		static constexpr float DefaultFocalDistance = 10.0f;
		static constexpr uint32_t DefaultViewportWidth = 1280;
		static constexpr uint32_t DefaultViewportHeight = 720;

		// Section 10.3.13's limits.
		static constexpr float MaxPitch = 89.0f;
		static constexpr float MinFocalDistance = 0.05f;
		static constexpr float MaxFocalDistance = 100000.0f;
		static constexpr float FocusDuration = 0.2f;

		// Section 10.3.13's behaviour, under the conditions of section 10.1.1 step 4.
		void OnUpdate(Timestep delta, const ViewportInput& input);

		// Section 10.3.13: the 0.2 s focus animation. A box with no extent gets a
		// one-metre box around its centre, which is what an entity without bounds
		// focuses as.
		void Focus(const Basalt::AABB& bounds);

		// Sets the state directly, clamped, and cancels a running focus animation.
		void SetPose(glm::vec3 position, float pitchDegrees, float yawDegrees, float focalDistance);

		void SetViewportSize(uint32_t width, uint32_t height);
		void SetSettings(const EditorCameraSettings& settings)
		{
			m_Settings = settings;
			m_Settings.Clamp();
		}
		[[nodiscard]] const EditorCameraSettings& GetSettings() const { return m_Settings; }

		// The inverse of the camera's world transform, and the reversed-Z perspective
		// of 06-Renderer.md section 6.1.2.
		[[nodiscard]] glm::mat4 GetViewMatrix() const;
		[[nodiscard]] glm::mat4 GetProjectionMatrix() const;

		// The projection a gizmo library draws with: the same field of view, aspect,
		// near and far, but the conventional 0-1 depth range (10-Editor.md
		// section 10.3.1). The renderer's reversed-Z matrix never reaches it, so the
		// gizmo does not depend on the renderer's depth convention, and the range is
		// the one ImGuizmo unprojects against.
		[[nodiscard]] glm::mat4 GetGizmoProjection() const;

		[[nodiscard]] glm::vec3 GetPosition() const { return m_Position; }
		[[nodiscard]] glm::quat GetRotation() const;
		[[nodiscard]] float GetPitch() const { return m_Pitch; }
		[[nodiscard]] float GetYaw() const { return m_Yaw; }
		[[nodiscard]] float GetFocalDistance() const { return m_FocalDistance; }
		// position + forward x FocalDistance.
		[[nodiscard]] glm::vec3 GetFocalPoint() const;
		[[nodiscard]] glm::vec3 GetForward() const;
		[[nodiscard]] glm::vec3 GetRight() const;
		[[nodiscard]] glm::vec3 GetUp() const;

		// True while a focus animation is running.
		[[nodiscard]] bool IsFocusing() const { return m_FocusElapsed < FocusDuration; }
		// True while the right mouse button is held, which is what hides the cursor.
		[[nodiscard]] bool IsFlying() const { return m_Flying; }

		// The view extent the last OnUpdate saw, which the viewport panel sets with
		// SetViewportSize.
		[[nodiscard]] uint32_t GetViewportWidth() const { return m_ViewportWidth; }
		[[nodiscard]] uint32_t GetViewportHeight() const { return m_ViewportHeight; }

	private:
		// Wraps yaw into [0, 360) and clamps pitch, distance and the settings.
		void Normalize();
		// Puts the position where the current focal point and distance say it belongs.
		void ApplyOrbit();

		EditorCameraSettings m_Settings;

		glm::vec3 m_Position = DefaultPosition;
		float m_Pitch = DefaultPitch;
		float m_Yaw = DefaultYaw;
		float m_FocalDistance = DefaultFocalDistance;
		uint32_t m_ViewportWidth = DefaultViewportWidth;
		uint32_t m_ViewportHeight = DefaultViewportHeight;

		// The focal point an orbit rotates around, stored before the orientation changes.
		glm::vec3 m_OrbitFocalPoint = DefaultPosition;

		// The focus animation: where it started, where it moves to, and how long it has
		// been running.
		glm::vec3 m_FocusStart = DefaultPosition;
		glm::vec3 m_FocusTargetPosition = DefaultPosition;
		float m_FocusStartDistance = DefaultFocalDistance;
		float m_FocusTargetDistance = DefaultFocalDistance;
		float m_FocusElapsed = FocusDuration;

		bool m_Flying = false;
	};
} // namespace Basalt::Editor
