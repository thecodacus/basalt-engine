// The audio engine, docs/design/08-Audio.md section 8.1.
//
// AudioEngine owns miniaudio's resource manager, engine and the two sound groups
// (Music, SFX), the one-shot voice pool, and the VFS bridge every clip reads
// through. Application owns one by value; each running Scene owns its
// AudioSourceInstances. Every method is main-thread only (asserted), and when the
// engine is disabled -- initialization failed completely -- every operation is a
// no-op that returns its empty value (08 section 8.8).
//
// miniaudio appears only in the private members, behind the EngineAudioVfs bridge
// and the pinned 0.11.26 headers; no public type here names a ma_ type.

#pragma once

#include "Basalt/Asset/AudioClip.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Scene/Components.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

// miniaudio's engine, sound and sound-group handles, as the opaque pointers the
// public signatures need. The full types, the VFS bridge and the resource
// manager all live in AudioEngine.cpp behind AudioEngineNative: miniaudio is a
// private dependency of Basalt (02-RepoAndBuild.md section 2.2.6), so nothing it
// names may reach a target that links Basalt but not miniaudio.
struct ma_engine;
struct ma_sound;
using ma_sound_group = ma_sound;

namespace Basalt
{
	struct EngineAudioVfs;
	class VirtualFileSystem;
	// The miniaudio state behind AudioEngine::m_Native, defined in AudioEngine.cpp.
	struct AudioEngineNative;

	// 08 section 8.1.2: everything Initialize takes. Every field is clamped to the
	// range the table gives, with one Warn per clamped value.
	struct AudioEngineSpecification
	{
		// true: no device is opened and Update pulls frames in simulated time.
		bool Headless = false;
		// Non-owning; null means Application::Get().GetVirtualFileSystem().
		VirtualFileSystem* FileSystem = nullptr;
		// [22050, 192000] Hz.
		uint32_t SampleRate = 48000;
		// Fixed at 2 in 1.0; any other value is clamped to 2 with a Warn.
		uint32_t Channels = 2;
		// [8, 256] one-shot voices.
		uint32_t MaxOneShotVoices = 64;
		// Each in [0, 1].
		float MasterVolume = 1.0f;
		float MusicVolume = 1.0f;
		float SFXVolume = 1.0f;
	};

	// 08 section 8.1.2: the arguments of PlayOneShot.
	struct OneShotParams
	{
		// Set: spatial at this world position; empty: 2D.
		std::optional<glm::vec3> Position;
		// [0, 2].
		float Volume = 1.0f;
		// [0.1, 4].
		float Pitch = 1.0f;
		AudioGroup Group = AudioGroup::SFX;
		// [0.01, 10000] m; spatial only.
		float MinDistance = 1.0f;
		// [MinDistance, 100000] m; spatial only.
		float MaxDistance = 50.0f;
	};

	// 08 section 8.1.2: a value handle to a one-shot voice. Slot UINT32_MAX is
	// invalid; Serial detects a handle whose voice has since been reused.
	struct VoiceHandle
	{
		uint32_t Slot = UINT32_MAX;
		uint64_t Serial = 0;

		[[nodiscard]] bool IsValid() const { return Slot != UINT32_MAX; }
	};

	class AudioEngine
	{
	public:
		AudioEngine();
		~AudioEngine();

		AudioEngine(const AudioEngine&) = delete;
		AudioEngine& operator=(const AudioEngine&) = delete;

		// 08 section 8.1.3. A completely failed initialization is not fatal: it
		// returns AudioInitFailed and leaves the engine disabled, where every
		// operation is a no-op (08 section 8.8).
		[[nodiscard]] Result<void> Initialize(const AudioEngineSpecification& specification);

		// 08 section 8.1.4. Idempotent.
		void Shutdown();

		[[nodiscard]] bool IsInitialized() const { return m_Initialized; }
		// false when headless or after the no-device fallback.
		[[nodiscard]] bool HasDevice() const { return m_HasDevice; }

		// 08 section 8.6. Clamped to [0, 1].
		void SetGroupVolume(AudioGroup group, float volume);
		[[nodiscard]] float GetGroupVolume(AudioGroup group) const;

		// 08 section 8.4 step 1. World space.
		void SetListener(const glm::vec3& position, const glm::vec3& forward, const glm::vec3& up);

		// 08 section 8.5. An invalid handle on failure.
		[[nodiscard]] VoiceHandle PlayOneShot(const Ref<AudioClip>& clip, const OneShotParams& params);
		void StopOneShot(VoiceHandle handle);

		// 08 section 8.6.
		void StopAll();
		void PauseAll(bool paused);

		// 08 section 8.4 step 3. The scaled frame delta, in seconds.
		void Update(float deltaTime);

		// Headless only (asserted). Interleaved stereo f32; returns the frames read.
		uint32_t ReadFrames(float* output, uint32_t frameCount);
		// Headless only (asserted): the frames pulled by the last Update.
		[[nodiscard]] std::span<const float> GetLastHeadlessMix() const { return m_HeadlessMix; }

		// The native handles, for AudioSourceInstance only (08 section 8.1.2).
		[[nodiscard]] ma_engine* GetNativeEngine();
		[[nodiscard]] ma_sound_group* GetNativeGroup(AudioGroup group);

		// The non-owning registry PauseAll/StopAll walk (08 section 8.1.2).
		void RegisterSource(class AudioSourceInstance* source);
		void UnregisterSource(class AudioSourceInstance* source);

		// The engine's sample rate, so a source can turn a cursor in PCM frames into
		// seconds without naming a ma_ type.
		[[nodiscard]] uint32_t GetSpecificationSampleRate() const { return m_Specification.SampleRate; }

	private:
		// 08 section 8.5 step 1's warning, once per clip handle.
		void WarnUnplayableOneShotClip(const Ref<AudioClip>& clip);
		// One slot of the one-shot pool (08 section 8.1.2's OneShotVoice).
		struct OneShotVoice
		{
			// miniaudio's ma_sound, allocated when the slot is used and released when
			// it is freed, so the header names no miniaudio value (02-RepoAndBuild.md
			// section 2.2.6 keeps miniaudio private to Basalt).
			std::unique_ptr<ma_sound> Sound;
			// ma_sound_init succeeded and ma_sound_uninit has not been called.
			bool Initialized = false;
			bool InUse = false;
			// The m_NextSerial value this voice started with.
			uint64_t Serial = 0;
			// Started while the engine was paused (08 section 8.5 step 5).
			bool PausedByEngine = false;
		};

		// The group's ma_sound_group*, or nullptr for Master (the sound routes to
		// the engine endpoint).
		[[nodiscard]] ma_sound_group* GroupOrNull(AudioGroup group);
		// Clamps one specification field to [low, high] with a Warn when it moves.
		[[nodiscard]] float ClampVolume(float value, const char* name) const;

		AudioEngineSpecification m_Specification;
		// The miniaudio state, created by Initialize and torn down by Shutdown;
		// nullptr while the engine is disabled (08 section 8.8).
		std::unique_ptr<AudioEngineNative> m_Native;
		std::vector<OneShotVoice> m_Voices;
		std::vector<class AudioSourceInstance*> m_Sources;
		uint64_t m_NextSerial = 1;
		// The clip handles PlayOneShot has already warned about (08 section 8.5
		// step 1's warn-once), plus the null-clip case.
		std::vector<AssetHandle> m_WarnedOneShotClips;
		// The clip handles whose one-shot decode already logged its Error (08 section
		// 8.5 step 3).
		std::vector<AssetHandle> m_FailedOneShotClips;
		bool m_NullOneShotClipWarned = false;
		// The headless scratch buffer, reused across Update calls.
		std::vector<float> m_HeadlessMix;
		bool m_Initialized = false;
		bool m_HasDevice = false;
		bool m_Paused = false;
	};
} // namespace Basalt
