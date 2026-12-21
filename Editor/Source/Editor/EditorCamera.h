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

		// Section 10.3.13's three-quarter view: the angle the F key frames a selection
		// at, so the user sees two faces of it rather than the one it already faced.
		static constexpr float PerspectiveYaw = 45.0f;
		static constexpr float PerspectivePitch = -30.0f;

		// Section 10.3.13's behaviour, under the conditions of section 10.1.1 step 4.
		void OnUpdate(Timestep delta, const ViewportInput& input);

		// Section 10.3.13: the 0.2 s focus animation. A box with no extent gets a
		// one-metre box around its centre, which is what an entity without bounds
		// focuses as. The orientation does not change, so `viewport.focus` frames a
		// subject from the angle the user was already looking from.
		void Focus(const Basalt::AABB& bounds);

		// The same box at the three-quarter view of `PerspectiveYaw`/`PerspectivePitch`,
		// which is what the F key asks for (section 10.3.12).
		void FocusAt(const Basalt::AABB& bounds);

		// The default pose of section 10.3.13, animated: what the F key does when
		// nothing is selected, and where a view that has been turned every which way
		// comes back to.
		void ResetView();

		// Moves to a pose over `FocusDuration`, easing out, the short way round in yaw.
		// Any input ends it, as it ends a focus animation.
		void MoveTo(glm::vec3 focalPoint, float pitchDegrees, float yawDegrees, float focalDistance);

		// Turns the view about the focal point by a mouse drag in pixels, which is what
		// the orientation gizmo's disc does (section 10.3.1). Immediate, like every other
		// direct manipulation, and it ends a running transition.
		void OrbitBy(float deltaXPixels, float deltaYPixels);

		// Sets the state directly, clamped, and cancels a running transition.
		void SetPose(glm::vec3 position, float pitchDegrees, float yawDegrees, float focalDistance);

		// Completes a running transition immediately: the pose snaps to the target.
		// The RPC viewport commands call it, so an agent's screenshot is framed at
		// once -- a headless editor has no viewport panel to tick the camera, and a
		// transition that never advances would never finish.
		void FinishTransition();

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

		// True while a focus or view transition is running.
		[[nodiscard]] bool IsAnimating() const { return m_Elapsed < FocusDuration; }
		// True while the right mouse button is held, which is what hides the cursor.
		[[nodiscard]] bool IsFlying() const { return m_Flying; }

		// The view extent the last OnUpdate saw, which the viewport panel sets with
		// SetViewportSize.
		[[nodiscard]] uint32_t GetViewportWidth() const { return m_ViewportWidth; }
		[[nodiscard]] uint32_t GetViewportHeight() const { return m_ViewportHeight; }

	private:
		// One pose the camera can be at, and the whole of a transition's two ends.
		struct ViewPose
		{
			glm::vec3 FocalPoint = DefaultPosition;
			float Pitch = DefaultPitch;
			float Yaw = DefaultYaw;
			float FocalDistance = DefaultFocalDistance;
		};

		// Wraps yaw into [0, 360) and clamps pitch, distance and the settings.
		void Normalize();
		// Puts the position where the current focal point and distance say it belongs.
		void ApplyOrbit();
		// Starts a transition to a pose: where it is now becomes the start, and the
		// animation runs for `FocusDuration`.
		void StartTransition(const ViewPose& target);
		// The pose a camera at `position` with this orientation looks at from its focal
		// distance; the default pose is stored as one because a transition needs it.
		[[nodiscard]] static ViewPose PoseFor(glm::vec3 position, float pitchDegrees, float yawDegrees, float focalDistance);
		// The distance section 10.3.13's formula frames a box at.
		[[nodiscard]] float FocusDistanceFor(const Basalt::AABB& bounds) const;

		EditorCameraSettings m_Settings;

		glm::vec3 m_Position = DefaultPosition;
		float m_Pitch = DefaultPitch;
		float m_Yaw = DefaultYaw;
		float m_FocalDistance = DefaultFocalDistance;
		uint32_t m_ViewportWidth = DefaultViewportWidth;
		uint32_t m_ViewportHeight = DefaultViewportHeight;

		// The focal point an orbit rotates around, stored before the orientation changes.
		glm::vec3 m_OrbitFocalPoint = DefaultPosition;

		// The running transition: the pose it started from, the one it moves to, and how
		// long it has been running. An elapsed time of `FocusDuration` or more means no
		// transition, which is what every caller already tests.
		ViewPose m_TransitionStart;
		ViewPose m_TransitionTarget;
		float m_Elapsed = FocusDuration;

		bool m_Flying = false;
	};
} // namespace Basalt::Editor
