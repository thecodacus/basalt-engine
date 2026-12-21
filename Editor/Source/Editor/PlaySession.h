// The play-session types of docs/design/10-Editor.md section 10.1.2: the
// editor's state, the scene a caller means, and the options a play session
// starts with. The state machine itself is section 10.5 and lives in
// EditorLayer; these three are what its fields and its calls are typed with, so
// a panel and an RPC handler spell them the same way.

#pragma once

#include "Basalt/Core/Base.h"

#include <cstdint>
#include <string_view>

namespace Basalt::Editor
{
	// Section 10.1.2's `PlayState`.
	enum class PlayState : uint8_t
	{
		// Not running: the edit scene is the only scene.
		Edit,
		// Running: the runtime scene is simulated every frame.
		Playing,
		// Running but not advancing, except for the frames `StepPlay` queued.
		Paused,
	};

	// The exact enumerator name of a play state: engine.info, editor.getState and
	// play.getState all report it, so it is spelled in one place.
	inline constexpr std::string_view PlayStateToString(const PlayState state)
	{
		switch (state)
		{
			case PlayState::Playing:
				return "Playing";
			case PlayState::Paused:
				return "Paused";
			case PlayState::Edit:
				break;
		}
		return "Edit";
	}

	// Which scene a caller means, for `EditorContext::GetScene` (section 10.1.2).
	enum class SceneContext : uint8_t
	{
		Edit,
		Play,
	};

	// Section 10.1.2's `PlaySessionOptions`.
	struct PlaySessionOptions
	{
		// `dt = FixedDeltaTime` every frame, so N frames always simulate N fixed
		// steps; the PRNG seeds from Settings.Test.Seed.
		bool Deterministic = false;
		// Render with the editor camera rather than the scene's primary camera
		// (section 10.3.1).
		bool Simulate = false;
		// Enter Paused straight after the scene has started.
		bool StartPaused = false;
		// Section 9.8.2 step 1: the session runs a script test, so its VM binds the
		// `Test` module and counts script-API coverage. The session a play button starts
		// never sets this.
		bool TestMode = false;
	};
} // namespace Basalt::Editor
