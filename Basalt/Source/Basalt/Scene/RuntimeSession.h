// The play session: docs/design/09-Scripting.md section 9.3.1's owner of a
// running game, and the object docs/design/18-Glossary.md calls the
// RuntimeSession.
//
// It owns one running Scene and the one ScriptEngine that owns that scene's
// scripts, for the whole session. The editor owns a session while it plays and
// while it runs script tests; BasaltRuntime owns one for the game. The VM outlives
// a scene load, so a `Scene.Load` swaps the scene under the session rather than
// replacing the session (§5.8.1).
//
// Everything here is main-thread only, like everything in Scene/ and Scripting/.

#pragma once

#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Core/Time.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Physics/PhysicsSystem.h"
#include "Basalt/Scene/RuntimeContext.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptEval.h"
#include "Basalt/Scripting/ScriptSessionSettings.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <memory>
#include <string_view>
#include <vector>

namespace Basalt::Scripting
{
	class ScriptEngine;
}

namespace Basalt
{
	// What a session hands its scene and its VM: section 5.1.2's RuntimeContext, plus
	// the settings its own session is created with.
	struct RuntimeSessionOptions
	{
		AssetManagerBase* Assets = nullptr;
		AudioEngine* Audio = nullptr;
		const ProjectSettings* Settings = nullptr;
		// The project's `Settings.Physics`, read into the engine's typed struct
		// (§7.9) by the caller that owns the project. Handed to the scene through
		// RuntimeContext::Physics so a running simulation uses the project's gravity,
		// fixed rate, layer names and collision matrix. Default-built when unset.
		PhysicsSettings Physics = {};
		// Section 9.3.1's `ScriptSessionSettings`. A play-in-editor session sets
		// `EditorSession`; a script test run sets `TestMode` and the file's
		// `Deterministic` and seed (§9.8.2 step 1).
		Scripting::ScriptSessionSettings Scripts;
		// 08-Audio.md section 8.8's third caller: a game whose project says
		// `Audio.MuteWhenUnfocused` goes quiet when its window loses focus. The
		// runtime sets this out of `game.json`; a session that is not a shipped
		// game -- a play session in the editor, a script test -- leaves it off,
		// because the window such a session shares with the user is the one they
		// are working in.
		bool MuteAudioWhenUnfocused = false;
	};

	class RuntimeSession
	{
	public:
		explicit RuntimeSession(RuntimeSessionOptions options = {});
		// Stops the running scene and ends the session, so a session that is dropped
		// mid-run still tears its scripts down.
		~RuntimeSession();

		RuntimeSession(const RuntimeSession&) = delete;
		RuntimeSession& operator=(const RuntimeSession&) = delete;
		RuntimeSession(RuntimeSession&&) = delete;
		RuntimeSession& operator=(RuntimeSession&&) = delete;

		// Begins the session's VM and starts `scene` with the options' context
		// (§5.7.4), which is where the scene's script instances and their `OnCreate`
		// come from. Fails with InvalidState when the session already runs a scene.
		//
		// A scene that reports a failure of its own does not end the session: the error
		// is returned and the scene that partly started keeps running, because a play
		// session is expected to be watchable even when one body could not be created
		// (10-Editor.md section 10.5.2 step 7). `Stop` still tears it down.
		[[nodiscard]] Result<void> Start(Ref<Scene> scene);

		// §5.7.5 and §9.3.6 in that order: the scene stops with its scripts alive, then
		// the VM goes. A session with nothing running ignores the call.
		void Stop();

		// True while the session runs a scene, which is the same as while its VM is
		// up: the two have the same lifetime.
		[[nodiscard]] bool IsRunning() const { return m_Scene != nullptr; }

		// One frame, §5.8.1: the scene's runtime update, then a `Scene.Load` request the
		// frame recorded, performed with the same session so the VM survives it. Does
		// nothing when no scene is running.
		void Update(Timestep ts);

		[[nodiscard]] Scene* GetScene() const { return m_Scene.get(); }
		// The session's own reference, for a caller that checks nothing else holds the
		// running scene.
		[[nodiscard]] const Ref<Scene>& GetSceneRef() const { return m_Scene; }

		// The session's VM. Only valid for as long as the session object: the engine is
		// created on the first `Start` and never moved, so the reference outlives a
		// `Stop` and can be used to see that the session ended.
		[[nodiscard]] Scripting::ScriptEngine& GetScripts();

		// How many of the session's script instances faulted (09-Scripting.md section
		// 9.6). The same answer as `GetScripts().GetFaultedEntities().size()`, for a
		// caller that must not see `ScriptEngine.h`: that header carries sol2, and
		// BasaltRuntime does not have it on its include path. 0 outside a session.
		[[nodiscard]] uint32_t GetFaultedScriptCount() const;

		// How much the VM is holding, in bytes (09-Scripting.md section 9.3.1's
		// `Used`), for the same reason: `ScriptEngine.h` carries sol2, and 10-Editor.md
		// section 10.2.3 keeps those out of the editor, so the session -- which the
		// editor does hold -- is what reports it. 0 outside a session.
		[[nodiscard]] uint64_t GetScriptMemoryBytes() const;

		// 08-Audio.md section 8.8's third caller, after the editor's play-mode
		// Pause/Resume and a script's `Scene.SetPaused`: the window losing focus
		// silences the game when the project asks for it, and regaining it lets the
		// sound back. The rule lives here because the session owns both the audio
		// engine and the running scene; the caller owns the window.
		//
		// A session that was not asked to mute ignores the call, and a focus the
		// session never lost does not resume anything. Only the pause the session
		// applied is lifted: a source a script paused or an entity deactivated stays
		// as it was, because 08 section 8.1.2 keeps those reasons apart.
		void SetWindowFocused(bool focused);

		// True while the session is the one holding the game's sound down.
		[[nodiscard]] bool IsAudioMutedByFocus() const { return m_MutedByFocus; }

		// 09-Scripting.md section 9.4 step 3's hot reload, for the caller that owns the
		// new source and may not see the engine's header: `ScriptEngine.h` carries sol2
		// types, and 10-Editor.md section 10.2.3 keeps those out of the editor, so the
		// session -- which the editor does hold -- is what patches a class in place.
		//
		// A session that has no VM has nothing live to patch, and answers as if the
		// reload had happened; the next scene start loads the source from the asset.
		[[nodiscard]] Result<void> ReloadScript(
			AssetHandle script, std::string_view source, std::string_view chunkName, const std::vector<ScriptPropertyDesc>& properties);

		// The same reason for 11-AgentControl.md section 11.4.15's `lua.eval`: the
		// chunk runs in this session's VM, and 09-Scripting.md section 9.7.3's
		// conversion out of it is the engine's. A session that is not running has no VM
		// to run in, which is an InvalidState rather than a null result -- the caller
		// asked for something to happen.
		[[nodiscard]] Result<Json::Document> Evaluate(std::string_view code, Scripting::ScriptEvalFailure* failure = nullptr);

	private:
		// The context of §5.1.2, refilled from the options for every scene start.
		[[nodiscard]] RuntimeContext MakeContext();

		// §5.8.1's scene loads: stop the old scene, load the new one from its asset and
		// start it with the same engine. A request that cannot be served is logged once
		// and dropped.
		void PerformPendingSceneLoad();

		RuntimeSessionOptions m_Options;
		Ref<Scene> m_Scene;
		// Heap-allocated so that this header does not need the engine, and so that the
		// address a scene's RuntimeContext holds stays the same for the whole session.
		std::unique_ptr<Scripting::ScriptEngine> m_Engine;
		// 08-Audio.md section 8.8: whether this session is the reason the game is
		// silent, so a focus it never took resumes nothing.
		bool m_MutedByFocus = false;
	};
} // namespace Basalt
