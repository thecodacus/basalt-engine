// The audio engine: docs/design/08-Audio.md section 8.1.

#include "Basalt/Audio/AudioEngine.h"

#include "Basalt/Audio/AudioSourceInstance.h"
#include "Basalt/Audio/EngineAudioVfs.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"

// miniaudio.h is a C header whose inline helpers use C-style casts; the
// diagnostic is scoped to the include, as in AudioProbe.cpp.
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#endif
#include <miniaudio.h>
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <format>
#include <memory>

namespace Basalt
{
	// The miniaudio state, out of the public header: EngineAudioVfs.h includes
	// miniaudio.h, and 02-RepoAndBuild.md section 2.2.6 keeps that dependency
	// private to Basalt. Destruction order is declaration order, so the VFS bridge
	// outlives the resource manager exactly as the old members did.
	struct AudioEngineNative
	{
		EngineAudioVfs Vfs;
		ma_resource_manager ResourceManager = {};
		ma_engine Engine = {};
		ma_sound_group MusicGroup = {};
		ma_sound_group SFXGroup = {};
	};

	namespace
	{
		// The tag every audio log line carries (08 section 8.1.3 step 1).
		constexpr const char* Tag = "Audio";

		// Clamps a value to [low, high], logging one Warn when it moves (08 section
		// 8.1.3 step 1).
		float ClampTo(float value, float low, float high, const char* name)
		{
			const float clamped = std::clamp(value, low, high);
			if (clamped != value)
			{
				BS_CORE_WARN_TAG(Tag, "{} clamped from {} to {}", name, value, clamped);
			}
			return clamped;
		}

		uint32_t ClampTo(uint32_t value, uint32_t low, uint32_t high, const char* name)
		{
			const uint32_t clamped = std::clamp(value, low, high);
			if (clamped != value)
			{
				BS_CORE_WARN_TAG(Tag, "{} clamped from {} to {}", name, value, clamped);
			}
			return clamped;
		}
	} // namespace

	AudioEngine::AudioEngine() = default;

	AudioEngine::~AudioEngine()
	{
		Shutdown();
	}

	Result<void> AudioEngine::Initialize(const AudioEngineSpecification& specification)
	{
		if (m_Initialized)
		{
			return {};
		}

		// The native state lives for the whole initialized engine; the failure paths
		// below tear it back down before returning (08 section 8.8).
		m_Native = std::make_unique<AudioEngineNative>();

		// Step 1: clamp the specification, one Warn per clamped value.
		m_Specification = specification;
		m_Specification.SampleRate = ClampTo(m_Specification.SampleRate, 22050, 192000, "SampleRate");
		// Channels is fixed at 2 in 1.0 (08 section 8.1.2).
		if (m_Specification.Channels != 2)
		{
			BS_CORE_WARN_TAG(Tag, "Channels clamped from {} to 2 (1.0 is stereo only)", m_Specification.Channels);
			m_Specification.Channels = 2;
		}
		m_Specification.MaxOneShotVoices = ClampTo(m_Specification.MaxOneShotVoices, 8, 256, "MaxOneShotVoices");
		m_Specification.MasterVolume = ClampTo(m_Specification.MasterVolume, 0.0f, 1.0f, "MasterVolume");
		m_Specification.MusicVolume = ClampTo(m_Specification.MusicVolume, 0.0f, 1.0f, "MusicVolume");
		m_Specification.SFXVolume = ClampTo(m_Specification.SFXVolume, 0.0f, 1.0f, "SFXVolume");

		// Step 2: the VFS bridge. The caller owns the virtual file system (the editor
		// context, the runtime application) and hands it in; 08 section 8.1.2's
		// "Application's VFS" default lands when Application owns one. Without a VFS
		// the engine still comes up -- headless initialisation and the group-volume
		// path do not read a file -- but no clip can load.
		if (m_Specification.FileSystem != nullptr)
		{
			m_Native->Vfs.Initialize(*m_Specification.FileSystem);
		}

		// Step 3: the resource manager. Every read goes through the VFS, decoded to
		// f32 at the engine's sample rate so a sound resamples once, at decode time.
		ma_resource_manager_config resourceConfig = ma_resource_manager_config_init();
		resourceConfig.pVFS = &m_Native->Vfs.Callbacks;
		resourceConfig.decodedFormat = ma_format_f32;
		resourceConfig.decodedChannels = 0; // keep the source channel count
		resourceConfig.decodedSampleRate = m_Specification.SampleRate;
		resourceConfig.jobThreadCount = 1;
		ma_result result = ma_resource_manager_init(&resourceConfig, &m_Native->ResourceManager);
		if (result != MA_SUCCESS)
		{
			m_Native->Vfs.Shutdown();
			m_Native.reset();
			return MakeError(ErrorCode::AudioInitFailed, "resource manager: {}", ma_result_description(result));
		}

		// Step 4: the engine. Headless opens no device; a missing sound card is not
		// fatal, so a failed device init retries with noDevice.
		auto initEngine = [&](bool noDevice) -> ma_result
		{
			ma_engine_config config = ma_engine_config_init();
			config.pResourceManager = &m_Native->ResourceManager;
			config.channels = m_Specification.Channels;
			config.sampleRate = m_Specification.SampleRate;
			config.listenerCount = 1;
			config.noDevice = noDevice ? MA_TRUE : MA_FALSE;
			config.periodSizeInMilliseconds = 10;
			return ma_engine_init(&config, &m_Native->Engine);
		};

		result = initEngine(m_Specification.Headless);
		m_HasDevice = !m_Specification.Headless;
		if (result != MA_SUCCESS && !m_Specification.Headless)
		{
			// No audio device: run silently rather than fail (08 section 8.8).
			BS_CORE_WARN_TAG(Tag, "No audio device available ({}); audio runs silently", ma_result_description(result));
			m_HasDevice = false;
			result = initEngine(true);
		}
		if (result != MA_SUCCESS)
		{
			// Even the no-device retry failed. This is not fatal: the caller logs and
			// continues with a disabled engine (08 section 8.1.3 step 4).
			ma_resource_manager_uninit(&m_Native->ResourceManager);
			m_Native->Vfs.Shutdown();
			m_Native.reset();
			return MakeError(ErrorCode::AudioInitFailed, "engine: {}", ma_result_description(result));
		}

		// Step 5: the two groups, both attached to the engine endpoint.
		ma_sound_group_init(&m_Native->Engine, 0, nullptr, &m_Native->MusicGroup);
		ma_sound_group_init(&m_Native->Engine, 0, nullptr, &m_Native->SFXGroup);

		// Step 6: the volumes.
		ma_engine_set_volume(&m_Native->Engine, m_Specification.MasterVolume);
		ma_sound_group_set_volume(&m_Native->MusicGroup, m_Specification.MusicVolume);
		ma_sound_group_set_volume(&m_Native->SFXGroup, m_Specification.SFXVolume);

		// Step 7: the listener defaults -- the origin facing -Z, +Y up.
		ma_engine_listener_set_position(&m_Native->Engine, 0, 0, 0, 0);
		ma_engine_listener_set_direction(&m_Native->Engine, 0, 0, -1, 0);
		ma_engine_listener_set_world_up(&m_Native->Engine, 0, 0, 1, 0);

		// Step 8: the voice pool. Voices are not initialised until used.
		m_Voices.resize(m_Specification.MaxOneShotVoices);
		m_NextSerial = 1;

		m_Initialized = true;
		BS_CORE_INFO_TAG(Tag, "Audio initialised: {}, {} Hz", m_HasDevice ? "device" : "no device", m_Specification.SampleRate);
		return {};
	}

	void AudioEngine::Shutdown()
	{
		if (!m_Initialized)
		{
			return;
		}

		// Step 1: stop everything.
		StopAll();

		// Step 2: uninit every initialised one-shot voice.
		for (OneShotVoice& voice : m_Voices)
		{
			if (voice.Initialized)
			{
				ma_sound_uninit(voice.Sound.get());
				voice.Initialized = false;
			}
			voice.InUse = false;
			voice.PausedByEngine = false;
		}

		// Step 3: every source must already be destroyed; scenes stop before the
		// application shuts audio down.
		BS_CORE_ASSERT(m_Sources.empty(), "AudioEngine::Shutdown with live audio sources");

		// Steps 4-7: tear miniaudio down in the reverse of the bring-up order.
		ma_sound_group_uninit(&m_Native->SFXGroup);
		ma_sound_group_uninit(&m_Native->MusicGroup);
		ma_engine_uninit(&m_Native->Engine);
		ma_resource_manager_uninit(&m_Native->ResourceManager);
		m_Native->Vfs.Shutdown();

		m_Initialized = false;
		m_HasDevice = false;
		m_Paused = false;
	}

	ma_sound_group* AudioEngine::GroupOrNull(AudioGroup group)
	{
		switch (group)
		{
			case AudioGroup::Master:
				// The sound routes to the engine endpoint, not a group.
				return nullptr;
			case AudioGroup::Music:
				return &m_Native->MusicGroup;
			case AudioGroup::SFX:
				return &m_Native->SFXGroup;
		}
		return nullptr;
	}

	ma_engine* AudioEngine::GetNativeEngine()
	{
		return m_Initialized && m_Native != nullptr ? &m_Native->Engine : nullptr;
	}

	ma_sound_group* AudioEngine::GetNativeGroup(AudioGroup group)
	{
		return m_Initialized ? GroupOrNull(group) : nullptr;
	}

	float AudioEngine::ClampVolume(float value, const char* name) const
	{
		return ClampTo(value, 0.0f, 1.0f, name);
	}

	void AudioEngine::SetGroupVolume(AudioGroup group, float volume)
	{
		if (!m_Initialized)
		{
			return;
		}
		const float clamped = ClampVolume(volume, "group volume");
		switch (group)
		{
			case AudioGroup::Master:
				ma_engine_set_volume(&m_Native->Engine, clamped);
				m_Specification.MasterVolume = clamped;
				break;
			case AudioGroup::Music:
				ma_sound_group_set_volume(&m_Native->MusicGroup, clamped);
				m_Specification.MusicVolume = clamped;
				break;
			case AudioGroup::SFX:
				ma_sound_group_set_volume(&m_Native->SFXGroup, clamped);
				m_Specification.SFXVolume = clamped;
				break;
		}
	}

	float AudioEngine::GetGroupVolume(AudioGroup group) const
	{
		switch (group)
		{
			case AudioGroup::Master:
				return m_Specification.MasterVolume;
			case AudioGroup::Music:
				return m_Specification.MusicVolume;
			case AudioGroup::SFX:
				return m_Specification.SFXVolume;
		}
		return 0.0f;
	}

	void AudioEngine::SetListener(const glm::vec3& position, const glm::vec3& forward, const glm::vec3& up)
	{
		if (!m_Initialized)
		{
			return;
		}
		ma_engine_listener_set_position(&m_Native->Engine, 0, position.x, position.y, position.z);
		ma_engine_listener_set_direction(&m_Native->Engine, 0, forward.x, forward.y, forward.z);
		ma_engine_listener_set_world_up(&m_Native->Engine, 0, up.x, up.y, up.z);
	}

	void AudioEngine::WarnUnplayableOneShotClip(const Ref<AudioClip>& clip)
	{
		// Once per clip handle (08 section 8.5 step 1): an agent firing the same
		// broken clip every frame hears about it once, not sixty times a second.
		if (clip == nullptr)
		{
			if (m_NullOneShotClipWarned)
			{
				return;
			}
			m_NullOneShotClipWarned = true;
			BS_CORE_WARN_TAG(Tag, "PlayOneShot: no clip; the voice was not played");
			return;
		}
		for (const AssetHandle& warned : m_WarnedOneShotClips)
		{
			if (warned == clip->GetHandle())
			{
				return;
			}
		}
		m_WarnedOneShotClips.push_back(clip->GetHandle());
		BS_CORE_WARN_TAG(Tag, "PlayOneShot: clip {} has no playable audio; the voice was not played",
			clip->GetVfsPath().empty() ? std::string("<empty>") : clip->GetVfsPath());
	}

	VoiceHandle AudioEngine::PlayOneShot(const Ref<AudioClip>& clip, const OneShotParams& params)
	{
		// Step 1: a disabled engine, a null clip or a clip in error plays nothing,
		// warned about once per clip handle (08 section 8.5 step 1).
		if (!m_Initialized || clip == nullptr || clip->HasFlag(AssetFlags::Error) || clip->GetVfsPath().empty())
		{
			WarnUnplayableOneShotClip(clip);
			return VoiceHandle{};
		}

		// Step 2: pick a free slot, or steal the oldest one-shot.
		std::size_t slotIndex = m_Voices.size();
		std::size_t oldest = 0;
		for (std::size_t i = 0; i < m_Voices.size(); ++i)
		{
			if (!m_Voices[i].InUse)
			{
				slotIndex = i;
				break;
			}
			if (m_Voices[i].Serial < m_Voices[oldest].Serial)
			{
				oldest = i;
			}
		}
		if (slotIndex == m_Voices.size())
		{
			// The pool is full: steal the oldest (08 section 8.5 step 2, no log).
			slotIndex = oldest;
			OneShotVoice& stolen = m_Voices[slotIndex];
			if (stolen.Initialized)
			{
				ma_sound_stop(stolen.Sound.get());
				ma_sound_uninit(stolen.Sound.get());
				stolen.Initialized = false;
			}
		}

		OneShotVoice& voice = m_Voices[slotIndex];

		// Step 3: decode the clip. One-shots always decode; the resource manager
		// shares the decoded data with other sounds of the same clip. A decode that
		// fails leaves the slot free and errors once per clip (08 section 8.5 step 3).
		voice.Sound = std::make_unique<ma_sound>();
		const ma_result result = ma_sound_init_from_file(
			&m_Native->Engine, clip->GetVfsPath().c_str(), MA_SOUND_FLAG_DECODE, GroupOrNull(params.Group), nullptr, voice.Sound.get());
		if (result != MA_SUCCESS)
		{
			for (const AssetHandle& failed : m_FailedOneShotClips)
			{
				if (failed == clip->GetHandle())
				{
					return VoiceHandle{};
				}
			}
			m_FailedOneShotClips.push_back(clip->GetHandle());
			BS_CORE_ERROR_TAG(Tag, "PlayOneShot: failed to load clip {}: {}", clip->GetVfsPath(), ma_result_description(result));
			voice.Sound.reset();
			return VoiceHandle{};
		}

		// Step 4: volume, pitch and spatialisation.
		ma_sound_set_volume(voice.Sound.get(), ClampTo(params.Volume, 0.0f, 2.0f, "one-shot Volume"));
		ma_sound_set_pitch(voice.Sound.get(), ClampTo(params.Pitch, 0.1f, 4.0f, "one-shot Pitch"));
		if (params.Position.has_value())
		{
			ma_sound_set_spatialization_enabled(voice.Sound.get(), MA_TRUE);
			ma_sound_set_position(voice.Sound.get(), params.Position->x, params.Position->y, params.Position->z);
			ma_sound_set_min_distance(voice.Sound.get(), params.MinDistance);
			ma_sound_set_max_distance(voice.Sound.get(), params.MaxDistance);
			ma_sound_set_attenuation_model(voice.Sound.get(), ma_attenuation_model_inverse);
			ma_sound_set_doppler_factor(voice.Sound.get(), 0.0f);
		}
		else
		{
			ma_sound_set_spatialization_enabled(voice.Sound.get(), MA_FALSE);
		}

		// Step 5: start, or queue paused if the engine is paused.
		if (m_Paused)
		{
			voice.PausedByEngine = true;
		}
		else
		{
			ma_sound_start(voice.Sound.get());
		}
		voice.InUse = true;
		voice.Initialized = true;
		voice.Serial = m_NextSerial++;

		// Step 6: the handle.
		return VoiceHandle{ static_cast<uint32_t>(slotIndex), voice.Serial };
	}

	void AudioEngine::StopOneShot(VoiceHandle handle)
	{
		if (!m_Initialized || !handle.IsValid())
		{
			return;
		}
		if (handle.Slot >= m_Voices.size())
		{
			return;
		}
		OneShotVoice& voice = m_Voices[handle.Slot];
		// A stale handle (the slot was reused) is a no-op (08 section 8.5).
		if (voice.Serial != handle.Serial)
		{
			return;
		}
		if (voice.Initialized)
		{
			ma_sound_stop(voice.Sound.get());
			ma_sound_uninit(voice.Sound.get());
			voice.Initialized = false;
		}
		voice.InUse = false;
		voice.PausedByEngine = false;
	}

	void AudioEngine::StopAll()
	{
		if (!m_Initialized)
		{
			return;
		}
		// Stop and uninit all one-shots.
		for (OneShotVoice& voice : m_Voices)
		{
			if (voice.Initialized)
			{
				ma_sound_stop(voice.Sound.get());
				ma_sound_uninit(voice.Sound.get());
				voice.Initialized = false;
			}
			voice.InUse = false;
			voice.PausedByEngine = false;
		}
		// Stop every registered source.
		for (AudioSourceInstance* source : m_Sources)
		{
			source->Stop();
		}
	}

	void AudioEngine::PauseAll(bool paused)
	{
		if (!m_Initialized)
		{
			return;
		}
		m_Paused = paused;
		if (paused)
		{
			// Stop (keeps the cursor) every one-shot in use and every playing source.
			for (OneShotVoice& voice : m_Voices)
			{
				if (voice.InUse && voice.Initialized && !voice.PausedByEngine)
				{
					ma_sound_stop(voice.Sound.get());
					voice.PausedByEngine = true;
				}
			}
			for (AudioSourceInstance* source : m_Sources)
			{
				source->SetEnginePaused(true);
			}
		}
		else
		{
			// Start everything the engine paused, then clear the flag.
			for (OneShotVoice& voice : m_Voices)
			{
				if (voice.PausedByEngine)
				{
					ma_sound_start(voice.Sound.get());
					voice.PausedByEngine = false;
				}
			}
			for (AudioSourceInstance* source : m_Sources)
			{
				source->SetEnginePaused(false);
			}
		}
	}

	void AudioEngine::Update(float deltaTime)
	{
		if (!m_Initialized)
		{
			return;
		}

		// Step 3's headless half: pull frames in simulated time so a deterministic
		// run hears exactly the frames it simulates (08 section 8.4).
		if (m_Specification.Headless)
		{
			const ma_uint64 frames = static_cast<ma_uint64>(std::lround(deltaTime * static_cast<float>(m_Specification.SampleRate)));
			m_HeadlessMix.resize(static_cast<size_t>(frames) * 2);
			ma_uint64 read = 0;
			if (frames > 0)
			{
				ma_engine_read_pcm_frames(&m_Native->Engine, m_HeadlessMix.data(), frames, &read);
			}
			m_HeadlessMix.resize(static_cast<size_t>(read) * 2);
		}

		// Retire one-shot voices that have reached the end.
		for (OneShotVoice& voice : m_Voices)
		{
			if (voice.InUse && voice.Initialized && ma_sound_at_end(voice.Sound.get()))
			{
				ma_sound_uninit(voice.Sound.get());
				voice.Initialized = false;
				voice.InUse = false;
			}
		}
	}

	uint32_t AudioEngine::ReadFrames(float* output, uint32_t frameCount)
	{
		BS_CORE_ASSERT(m_Specification.Headless, "ReadFrames is headless only");
		if (!m_Initialized || output == nullptr)
		{
			return 0;
		}
		ma_uint64 read = 0;
		ma_engine_read_pcm_frames(&m_Native->Engine, output, frameCount, &read);
		return static_cast<uint32_t>(read);
	}

	void AudioEngine::RegisterSource(AudioSourceInstance* source)
	{
		m_Sources.push_back(source);
	}

	void AudioEngine::UnregisterSource(AudioSourceInstance* source)
	{
		std::erase(m_Sources, source);
	}
} // namespace Basalt
