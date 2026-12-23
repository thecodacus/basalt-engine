// The play session of docs/design/09-Scripting.md section 9.3.1.
//
// The scene keeps its own runtime stages (§5.8); what the session adds is the two
// things a scene cannot own: the VM, which has to outlive a scene load, and the
// order the two are started and stopped in.

#include "Basalt/Scene/RuntimeSession.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/SceneAsset.h"
#include "Basalt/Audio/AudioEngine.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Scripting/ScriptEngine.h"

namespace Basalt
{
	RuntimeSession::RuntimeSession(RuntimeSessionOptions options) : m_Options(std::move(options))
	{
	}

	RuntimeSession::~RuntimeSession()
	{
		Stop();
	}

	RuntimeContext RuntimeSession::MakeContext()
	{
		RuntimeContext context;
		context.Assets = m_Options.Assets;
		context.Audio = m_Options.Audio;
		context.Settings = m_Options.Settings;
		context.Physics = &m_Options.Physics;
		context.Scripts = m_Engine.get();
		// Section 5.8.2: the session and the scene agree on determinism, so the scene's
		// fixed step and the VM's PRNG seeding come from one flag.
		context.Deterministic = m_Options.Scripts.Deterministic;
		return context;
	}

	Result<void> RuntimeSession::Start(Ref<Scene> scene)
	{
		if (scene == nullptr) return MakeError(ErrorCode::InvalidArgument, "a play session needs a scene");
		if (m_Scene != nullptr) return MakeError(ErrorCode::InvalidState, "the session already runs a scene");

		// Section 9.3.1: one engine for the whole session. It is created once and
		// kept, so a session that is stopped and started again hands its scenes the
		// same engine, begun before the scene so that `OnCreate` of the scene's first
		// instance can already call the API.
		if (m_Engine == nullptr) m_Engine = std::make_unique<Scripting::ScriptEngine>();
		if (Result<void> begun = m_Engine->BeginSession(m_Options.Scripts); !begun.IsOk())
		{
			m_Engine.reset();
			return begun;
		}

		// Section 9.6.11's `Audio` module plays on this engine; a session built with
		// no engine simply has no audio.
		m_Engine->SetAudioEngine(m_Options.Audio);

		m_Scene = std::move(scene);
		if (Result<void> started = m_Scene->OnRuntimeStart(MakeContext()); !started.IsOk())
		{
			// The scene may have run part of its start. Section 10.5.2 step 7 plays a
			// scene that reports a failure of its own anyway -- a game that faults one
			// body is still a game worth looking at -- so the session keeps what did
			// start, reports the failure to the caller, and `Stop` tears down whatever
			// the scene managed to build.
			return started;
		}
		return {};
	}

	void RuntimeSession::Stop()
	{
		// The scene stops first, because its scripts are queried while it stops
		// (§5.7.5), and the VM only after that: §9.3.6's `OnSceneStop` has nowhere to
		// run without one.
		if (m_Scene != nullptr) m_Scene->OnRuntimeStop();
		m_Scene = nullptr;
		// The engine is only ended, not dropped: its address is what the stopped
		// scene's context still holds, and `GetScripts` keeps working so a caller can
		// see that the session is over.
		if (m_Engine != nullptr) m_Engine->EndSession();
	}

	void RuntimeSession::SetWindowFocused(bool focused)
	{
		if (!m_Options.MuteAudioWhenUnfocused) return;

		if (focused)
		{
			// A focus this session never took resumes nothing, and a session with no
			// audio engine has nothing to resume anyway.
			if (!m_MutedByFocus) return;
			m_MutedByFocus = false;
			if (m_Options.Audio != nullptr) m_Options.Audio->PauseAll(false);
			return;
		}

		if (m_MutedByFocus) return;
		m_MutedByFocus = true;
		if (m_Options.Audio != nullptr) m_Options.Audio->PauseAll(true);
	}

	Scripting::ScriptEngine& RuntimeSession::GetScripts()
	{
		BS_CORE_ASSERT(m_Engine != nullptr, "RuntimeSession::GetScripts outside a session");
		return *m_Engine;
	}

	uint32_t RuntimeSession::GetFaultedScriptCount() const
	{
		if (m_Engine == nullptr) return 0;
		return static_cast<uint32_t>(m_Engine->GetFaultedEntities().size());
	}

	uint64_t RuntimeSession::GetScriptMemoryBytes() const
	{
		if (m_Engine == nullptr) return 0;
		return static_cast<uint64_t>(m_Engine->GetMemoryStats().Used);
	}

	Result<void> RuntimeSession::ReloadScript(const AssetHandle script, const std::string_view source, const std::string_view chunkName,
		const std::vector<ScriptPropertyDesc>& properties)
	{
		// Created on the first `Start` and never before it, so a session that is not
		// running has no class to patch -- and making one here would be a VM for a
		// scene nobody is running.
		if (m_Engine == nullptr) return {};
		return m_Engine->ReloadClass(script, source, chunkName, properties);
	}

	Result<Json::Document> RuntimeSession::Evaluate(const std::string_view code, Scripting::ScriptEvalFailure* failure)
	{
		if (m_Engine == nullptr) return MakeError(ErrorCode::InvalidState, "there is no running session");
		return m_Engine->Evaluate(code, failure);
	}

	void RuntimeSession::Update(Timestep ts)
	{
		if (m_Scene == nullptr) return;

		m_Scene->OnUpdateRuntime(ts);

		// Section 5.8.1's "Scene loads" runs here, after the frame: a request recorded
		// during `OnUpdate` or `OnLateUpdate` is answered before the next frame's, so a
		// script that loads a scene never simulates a frame of the scene it replaced.
		PerformPendingSceneLoad();
	}

	void RuntimeSession::PerformPendingSceneLoad()
	{
		if (m_Scene == nullptr || m_Engine == nullptr) return;

		const UUID requested = m_Scene->ConsumePendingSceneLoad();
		if (requested == UUID(0)) return;

		Ref<SceneAsset> asset = m_Options.Assets != nullptr ? m_Options.Assets->GetAsset<SceneAsset>(requested) : nullptr;
		if (asset == nullptr)
		{
			// The scene has already dropped the request, so nothing is left to retry.
			BS_CORE_WARN_TAG("Scene", "scene load of {} could not be resolved; the session keeps the current scene", requested.ToString());
			return;
		}

		Ref<Scene> loaded = std::make_shared<Scene>();
		if (Result<void> parsed = SceneSerializer::Deserialize(asset->GetDocument(), *loaded); !parsed.IsOk())
		{
			BS_CORE_WARN_TAG("Scene", "scene load of {} failed: {}", requested.ToString(), parsed.GetError().Message);
			return;
		}

		// Section 5.8.1's order: the old scene stops with the scripts alive, the new one
		// starts with the same engine, and the session's reference is replaced last.
		m_Scene->OnRuntimeStop();
		m_Scene = std::move(loaded);
		if (Result<void> started = m_Scene->OnRuntimeStart(MakeContext()); !started.IsOk())
		{
			BS_CORE_WARN_TAG("Scene", "scene load of {} started with errors: {}", requested.ToString(), started.GetError().Message);
		}
	}
} // namespace Basalt
