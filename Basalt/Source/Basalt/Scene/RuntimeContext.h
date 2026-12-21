// RuntimeContext, docs/design/05-ECS-Scene.md section 5.1.2.
//
// What the play session that owns a running scene (RuntimeSession, 09
// section 9.3) hands to it. A scene does not own the Lua VM, the asset
// manager or the audio engine; it borrows all three for the length of a run,
// so every pointer here is non-owning and must outlive OnRuntimeStop.

#pragma once

namespace Basalt
{
	// NOTE (M4/M11/M12/M14): the four types below belong to the milestones that
	// own them -- AssetManagerBase (04-AssetSystem.md section 4.3), AudioEngine
	// (08-Audio.md section 8.1), ScriptEngine (09-Scripting.md section 9.3) and
	// ProjectSettings (10-Editor.md). They are forward declared so that the
	// context already has the shape the specification gives it, and every
	// pointer stays null until those milestones fill it in.
	class AssetManagerBase;
	class AudioEngine;
	struct PhysicsSettings;
	struct ProjectSettings;

	// ScriptEngine lives in Basalt::Scripting like the rest of section 9.3.
	namespace Scripting
	{
		class ScriptEngine;
	}

	struct RuntimeContext
	{
		AssetManagerBase* Assets = nullptr;
		AudioEngine* Audio = nullptr;
		Scripting::ScriptEngine* Scripts = nullptr;
		const ProjectSettings* Settings = nullptr;
		// The project's `Settings.Physics`, already read into the engine's typed
		// struct (7.9). A scene starts its physics system from this and then applies
		// its own `Settings.Gravity` over it (5.1.2), so a project gravity reaches a
		// running simulation and a scene still overrides it. Null means "engine
		// defaults with the scene's gravity", the shape a scene started without a
		// project runs with.
		const PhysicsSettings* Physics = nullptr;

		// Section 5.8.2: in deterministic mode every frame's DeltaTime is the
		// fixed delta time, so N frames always simulate N fixed steps.
		bool Deterministic = false;
	};
}
