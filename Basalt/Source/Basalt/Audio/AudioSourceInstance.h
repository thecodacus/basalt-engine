// AudioSourceInstance, docs/design/08-Audio.md section 8.1.2 and 8.3.
//
// One per entity with an AudioSourceComponent, owned by the running Scene. It
// wraps a miniaudio ma_sound, applies the component's fields, and tracks the
// three independent pause reasons (script, engine PauseAll, inactive entity) so
// they compose the way 8.3.2 and 8.6 require. Every method is main-thread only.
//
// The instance does not own the engine (the engine outlives every source) and
// does not own the clip (the asset manager does); it holds the resolved clip's
// VFS path and load mode so it can (re)init its sound.

#pragma once

#include "Basalt/Audio/AudioEngine.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Scene/Components.h"

#include <glm/glm.hpp>

#include <memory>

struct ma_sound;

namespace Basalt
{
	class AssetManagerBase;

	// Which field of AudioSourceComponent changed (08 section 8.3.2). One bit per
	// row; the component's OnChanged hook passes the changed field's bit to
	// ApplyComponent.
	enum class AudioSourceChange : uint32_t
	{
		None = 0,
		Clip = 1u << 0,
		Volume = 1u << 1,
		Pitch = 1u << 2,
		Loop = 1u << 3,
		Spatial = 1u << 4,
		MinDistance = 1u << 5,
		MaxDistance = 1u << 6,
		Rolloff = 1u << 7,
		Group = 1u << 8,
	};

	class AudioSourceInstance
	{
	public:
		// Constructed on the main thread: registers with the engine and inits the
		// sound from the component. `assets` resolves the component's clip handle and
		// `entityName` names the source in the one warnings it can log (08 section
		// 8.3.2 step 2's "AudioSource on '<name>' has no playable clip").
		AudioSourceInstance(
			AudioEngine& engine, AssetManagerBase& assets, const AudioSourceComponent& component, const std::string& entityName);
		~AudioSourceInstance();

		AudioSourceInstance(const AudioSourceInstance&) = delete;
		AudioSourceInstance& operator=(const AudioSourceInstance&) = delete;

		// 08 section 8.1.2.
		void Play();
		void Stop();
		void Pause();
		void Resume();
		[[nodiscard]] bool IsPlaying() const;
		[[nodiscard]] bool IsPaused() const;
		void Seek(float seconds);
		[[nodiscard]] float GetPlaybackPosition() const;
		[[nodiscard]] float GetLength() const;

		// Applies the changed fields of a component edit (08 section 8.3.2).
		void ApplyComponent(const AudioSourceComponent& component, AudioSourceChange change);

		// 08 section 8.4 step 2. World space.
		void SetWorldTransform(const glm::vec3& position, const glm::vec3& forward);

		// Used by AudioEngine::PauseAll (08 section 8.6).
		void SetEnginePaused(bool paused);

		// Used when the entity becomes inactive/active (05 section 5.7.3).
		void SetEntityActive(bool active);

		// The component the instance was last built from, for the scene's bookkeeping.
		[[nodiscard]] const AudioSourceComponent& GetComponent() const { return m_Component; }

		// The entity's name, for the instance's warnings.
		[[nodiscard]] const std::string& GetEntityName() const { return m_EntityName; }

		// The world transform the scene last wrote (08 section 8.4 step 2). The sound
		// holds the same values; the copies exist so a test can see what the scene
		// wrote without asking miniaudio back.
		[[nodiscard]] const glm::vec3& GetWorldPosition() const { return m_WorldPosition; }
		[[nodiscard]] const glm::vec3& GetWorldForward() const { return m_WorldForward; }

	private:
		// (Re)creates m_Sound from the component (08 section 8.3.2).
		[[nodiscard]] Result<void> InitSound(const AudioSourceComponent& component);
		// Releases m_Sound if it was initialised.
		void UninitSound();
		// Resolves the component's clip to a playable VFS path and load mode, or
		// returns false for the silent case (no clip, the error clip, or an empty
		// path) (08 section 8.3.2 step 2).
		[[nodiscard]] bool ResolveClip(const AudioSourceComponent& component, std::string& outPath, bool& outStreamed) const;
		// Applies one field to the live sound (08 section 8.3.2's table).
		void ApplyField(const AudioSourceComponent& component, AudioSourceChange change);
		// The table's MaxDistance rule (08 section 8.3.2): a value at or below the
		// MinDistance becomes MinDistance + 0.01, warned about once per instance.
		float EnforceMaxDistance(const AudioSourceComponent& component);

		AudioEngine& m_Engine;
		AssetManagerBase& m_Assets;
		// miniaudio's ma_sound is a value type the caller owns and inits in place.
		// Allocated by InitSound, released by UninitSound: the header names no
		// miniaudio value (02-RepoAndBuild.md section 2.2.6).
		std::unique_ptr<ma_sound> m_Sound;
		bool m_SoundInitialized = false;
		// The three pause reasons compose: a sound plays only when none is set.
		bool m_Paused = false;           // paused by script/API
		bool m_PausedByEngine = false;   // paused by PauseAll
		bool m_PausedByInactive = false; // paused because the entity went inactive
		bool m_PlayingBeforeInactive = false;
		// The component's clip handle and the resolved path/mode InitSound used.
		AssetHandle m_ClipHandle;
		std::string m_ClipPath;
		AudioGroup m_Group = AudioGroup::SFX;
		AudioSourceComponent m_Component;
		// The entity's name, for the warnings below.
		std::string m_EntityName;
		// The last world transform SetWorldTransform received.
		glm::vec3 m_WorldPosition = glm::vec3(0.0f);
		glm::vec3 m_WorldForward = glm::vec3(0.0f, 0.0f, -1.0f);
		// True when the component resolved to no playable clip (08 section 8.3.2
		// step 2); Play() warns once per instance in that case.
		bool m_NoPlayableClip = false;
		bool m_NoClipWarned = false;
		// True once the instance has warned that MaxDistance sat at or below
		// MinDistance (08 section 8.3.2's table).
		bool m_WarnedDistances = false;
	};
} // namespace Basalt
