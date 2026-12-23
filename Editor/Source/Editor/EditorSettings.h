#pragma once

// The editor's own settings, docs/design/10-Editor.md section 10.7.1:
// `.basalt/EditorSettings.json`, per project and per machine, gitignored with
// the rest of `.basalt/`. They are the editor's preferences, not the project's:
// two machines open the same project with different font sizes and grids.

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Reflection/EnumTraits.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "EditorCamera.h"

#include <filesystem>
#include <string>

namespace Basalt
{
	enum class GizmoMode : uint8_t
	{
		None,
		Translate,
		Rotate,
		Scale,
	};
	BS_REFLECT_ENUM(GizmoMode, "None", "Translate", "Rotate", "Scale")

	// Section 10.1.2's `Gizmo` and section 10.3.1's snap fields.
	struct GizmoState
	{
		GizmoMode Mode = GizmoMode::Translate;
		bool LocalSpace = false;
		bool SnapEnabled = false;
		// Metres, degrees, and a factor.
		float TranslateSnap = 0.5f;
		float RotateSnap = 15.0f;
		float ScaleSnap = 0.1f;
	};

	// Section 20-EditorUX.md 20.8.3's two ways the edit view can take its exposure.
	// The renderer's own `ExposureMode` is Auto/Manual and says what a frame does with
	// its own `PostProcess`; this says what the *edit view* does with that. Locked is
	// implemented as Manual with the numbers the scene was metered at, so the scene's
	// component is never written (20.8.3: the lock is a view, not an edit).
	enum class ViewExposureMode : uint8_t
	{
		Auto = 0,
		Locked = 1,
	};
	BS_REFLECT_ENUM(ViewExposureMode, "Auto", "Locked")

	// Section 10.7.1's file. Every field's default is the table's, and `Clamp` puts
	// a value read from a hand-edited file back inside its range.
	struct EditorSettings
	{
		static constexpr const char* Format = "EditorSettings";
		static constexpr uint32_t FormatVersion = 1;

		// 10-24.
		int FontSize = 15;
		// Seconds between autosaves; 0 disables them, otherwise 30-3600.
		int AutosaveIntervalSeconds = 120;
		bool ClearConsoleOnPlay = true;
		// A command line with `{file}` and `{line}`; empty is the OS default.
		std::string ExternalScriptEditor;

		// Section 10.3's View menu.
		bool ShowGrid = true;
		bool ShowIcons = true;
		// Section 10.3's "Show Colliders" / 6.12.4's viewport toggle: draws every
		// collider's wireframe, not only the selected entities'. Read by
		// EditorDebugDraw::Collect each frame.
		bool ShowColliders = false;
		// Section 10.3.1's play-mode gate. The editor's own visualisation -- the grid,
		// the entity icons, the selection outline, section 6.12.4's collider wireframes
		// and light ranges, the transform gizmo and the stats overlay -- is not something
		// the exported game draws, so a running session hides all of it and the viewport
		// shows the game. True puts it back for the times someone wants to see a collider
		// wireframe over a running game.
		bool ShowEditorOverlaysInPlay = false;

		GizmoState Gizmo;

		// The section 20.8.3 subset section 10.7.1 persists.
		struct ViewportSubset
		{
			ViewExposureMode Exposure = ViewExposureMode::Auto;
			// Section 20.8.3's EV offset while Locked, in stops, -5 to +5.
			float ExposureEvOffset = 0.0f;
		} Viewport;

		// The section 10.3.13 subset section 10.7.1 persists.
		struct CameraSubset
		{
			float FlySpeed = 5.0f;
			float BoostMultiplier = 3.0f;
			float LookSensitivity = 0.15f;
			float OrbitSensitivity = 0.3f;
			float FieldOfView = 60.0f;
		} Camera;

		// Puts every field inside its range and keeps the far plane above the near
		// plane of the camera it is applied to.
		void Clamp();

		// Section 10.7.1's document: `Format`, `Version` and every field.
		[[nodiscard]] Json::Document ToJson() const;

		// Fills the struct from a document, validating `Format` and `Version` and
		// clamping what it reads. Fails with ValidationFailed for a foreign or newer
		// file and TypeMismatch for a field of the wrong JSON type.
		[[nodiscard]] static Result<EditorSettings> FromJson(const Json::Document& document);
	};

	// Reads `<project>/.basalt/EditorSettings.json`. A missing file is the defaults,
	// not an error. An invalid one is renamed to `EditorSettings.json.bad`, logged as
	// a warning and answered with the defaults, exactly as section 10.7.1 says.
	[[nodiscard]] Result<EditorSettings> LoadEditorSettings(const std::filesystem::path& projectDirectory);

	// Writes the file, creating `.basalt/` when it is not there. Fails with IoError
	// when the directory or the file cannot be written.
	[[nodiscard]] Result<void> SaveEditorSettings(const std::filesystem::path& projectDirectory, const EditorSettings& settings);
} // namespace Basalt
