// AudioSourceInstance, docs/design/08-Audio.md section 8.1.2 and 8.3.

#include "Basalt/Audio/AudioSourceInstance.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/AudioClip.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Core/Log.h"

#include <algorithm>

// miniaudio.h is a C header whose inline helpers use C-style casts.
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#endif
#include <miniaudio.h>
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace Basalt
{
	namespace
	{
		constexpr const char* Tag = "Audio";
	}

	AudioSourceInstance::AudioSourceInstance(
		AudioEngine& engine, AssetManagerBase& assets, const AudioSourceComponent& component, const std::string& entityName)
		: m_Engine(engine),
		  m_Assets(assets),
		  m_Component(component),
		  m_EntityName(entityName)
	{
		m_Engine.RegisterSource(this);
		// Init the sound from the component (08 section 8.3.2). A source that starts
		// paused (or on an inactive entity) inits its sound but does not start it.
		(void)InitSound(component);
	}

	AudioSourceInstance::~AudioSourceInstance()
	{
		m_Engine.UnregisterSource(this);
		UninitSound();
	}

	Result<void> AudioSourceInstance::InitSound(const AudioSourceComponent& component)
	{
		UninitSound();

		m_Component = component;
		m_Group = component.Group;
		m_ClipHandle = component.Clip;

		bool streamed = false;
		if (!ResolveClip(component, m_ClipPath, streamed))
		{
			// No playable clip: the instance is silent and Play() warns once per
			// instance (08 section 8.3.2 step 2). The warning is Play()'s, not
			// InitSound's: a source that is never played never complains.
			m_ClipPath.clear();
			m_NoPlayableClip = true;
			return {};
		}
		m_NoPlayableClip = false;

		// Step 1: the flags. A streamed clip streams (and never decodes); the engine's
		// import-time decision (AudioClip::GetMode) wins.
		ma_uint32 flags = streamed ? MA_SOUND_FLAG_STREAM : MA_SOUND_FLAG_DECODE;

		// Step 2: init the sound into the component's group. A failure here leaves the
		// source silent (08 section 8.8).
		ma_sound_group* group = m_Engine.GetNativeGroup(component.Group);
		m_Sound = std::make_unique<ma_sound>();
		const ma_result result =
			ma_sound_init_from_file(m_Engine.GetNativeEngine(), m_ClipPath.c_str(), flags, group, nullptr, m_Sound.get());
		if (result != MA_SUCCESS)
		{
			BS_CORE_WARN_TAG(Tag, "Audio source could not load {}: {}", m_ClipPath, ma_result_description(result));
			m_Sound.reset();
			return MakeError(ErrorCode::AudioInitFailed, "could not load {}", m_ClipPath);
		}
		m_SoundInitialized = true;

		// Steps 3-6: apply every field.
		ma_sound_set_volume(m_Sound.get(), std::clamp(component.Volume, 0.0f, 1.0f));
		ma_sound_set_pitch(m_Sound.get(), std::clamp(component.Pitch, 0.1f, 4.0f));
		ma_sound_set_looping(m_Sound.get(), component.Loop ? MA_TRUE : MA_FALSE);
		if (component.Spatial)
		{
			ma_sound_set_spatialization_enabled(m_Sound.get(), MA_TRUE);
			ma_sound_set_min_distance(m_Sound.get(), component.MinDistance);
			ma_sound_set_max_distance(m_Sound.get(), EnforceMaxDistance(component));
			ma_sound_set_rolloff(m_Sound.get(), component.Rolloff);
		}
		else
		{
			ma_sound_set_spatialization_enabled(m_Sound.get(), MA_FALSE);
		}

		// Step 5's three settings apply to every source, spatial or not: an inverse
		// falloff, no doppler shift, and absolute positioning (08 section 8.3.2).
		ma_sound_set_attenuation_model(m_Sound.get(), ma_attenuation_model_inverse);
		ma_sound_set_doppler_factor(m_Sound.get(), 0.0f);
		ma_sound_set_positioning(m_Sound.get(), ma_positioning_absolute);

		// Step 7: a source with PlayOnStart starts now unless paused by any reason.
		if (component.PlayOnStart && !m_Paused && !m_PausedByEngine && !m_PausedByInactive)
		{
			ma_sound_start(m_Sound.get());
		}
		return {};
	}

	float AudioSourceInstance::EnforceMaxDistance(const AudioSourceComponent& component)
	{
		// 08 section 8.3.2's table: a MaxDistance at or below the MinDistance would
		// make the inverse-falloff band empty, so it becomes MinDistance + 0.01 and
		// the instance says so once.
		if (component.MaxDistance > component.MinDistance)
		{
			return component.MaxDistance;
		}
		if (!m_WarnedDistances)
		{
			m_WarnedDistances = true;
			BS_CORE_WARN_TAG(Tag, "AudioSource on '{}' has MaxDistance <= MinDistance; using MinDistance + 0.01 m", m_EntityName);
		}
		return component.MinDistance + 0.01f;
	}

	void AudioSourceInstance::UninitSound()
	{
		if (m_SoundInitialized)
		{
			ma_sound_uninit(m_Sound.get());
			m_SoundInitialized = false;
		}
		m_Sound.reset();
	}

	bool AudioSourceInstance::ResolveClip(const AudioSourceComponent& component, std::string& outPath, bool& outStreamed) const
	{
		// The silent clip's own path is empty; treat it and an invalid handle as silent.
		if (!component.Clip.IsValid())
		{
			return false;
		}
		// The built-in silent clip resolves to an empty VFS path.
		if (component.Clip == AssetHandle(BuiltinAssets::AudioSilent))
		{
			return false;
		}
		const Ref<AudioClip> clip = m_Assets.GetAsset<AudioClip>(component.Clip);
		if (clip == nullptr)
		{
			return false;
		}
		// A clip in error state plays nothing (08 section 8.4 step 1).
		if (clip->HasFlag(AssetFlags::Error))
		{
			return false;
		}
		if (clip->GetVfsPath().empty())
		{
			return false;
		}
		outPath = clip->GetVfsPath();
		outStreamed = clip->GetMode() == AudioClip::LoadMode::Stream;
		return true;
	}

	void AudioSourceInstance::ApplyField(const AudioSourceComponent& component, AudioSourceChange change)
	{
		if (!m_SoundInitialized)
		{
			return;
		}
		switch (change)
		{
			case AudioSourceChange::Volume:
				ma_sound_set_volume(m_Sound.get(), std::clamp(component.Volume, 0.0f, 1.0f));
				break;
			case AudioSourceChange::Pitch:
				ma_sound_set_pitch(m_Sound.get(), std::clamp(component.Pitch, 0.1f, 4.0f));
				break;
			case AudioSourceChange::Loop:
				ma_sound_set_looping(m_Sound.get(), component.Loop ? MA_TRUE : MA_FALSE);
				break;
			case AudioSourceChange::Spatial:
				if (component.Spatial)
				{
					ma_sound_set_spatialization_enabled(m_Sound.get(), MA_TRUE);
					ma_sound_set_min_distance(m_Sound.get(), component.MinDistance);
					ma_sound_set_max_distance(m_Sound.get(), EnforceMaxDistance(component));
					ma_sound_set_rolloff(m_Sound.get(), component.Rolloff);
				}
				else
				{
					ma_sound_set_spatialization_enabled(m_Sound.get(), MA_FALSE);
				}
				break;
			case AudioSourceChange::MinDistance:
				ma_sound_set_min_distance(m_Sound.get(), component.MinDistance);
				// A narrower MinDistance can push MaxDistance under it; re-apply the
				// pair together so the band never empties (08 section 8.3.2's table).
				ma_sound_set_max_distance(m_Sound.get(), EnforceMaxDistance(component));
				break;
			case AudioSourceChange::MaxDistance:
				ma_sound_set_max_distance(m_Sound.get(), EnforceMaxDistance(component));
				break;
			case AudioSourceChange::Rolloff:
				ma_sound_set_rolloff(m_Sound.get(), component.Rolloff);
				break;
			case AudioSourceChange::Group:
				// A group change re-inits the sound into the new group, preserving the
				// playback position (08 section 8.3.2).
				break;
			case AudioSourceChange::Clip:
				// Handled by ApplyComponent before reaching here.
				break;
			case AudioSourceChange::None:
				break;
		}
	}

	void AudioSourceInstance::ApplyComponent(const AudioSourceComponent& component, AudioSourceChange change)
	{
		// Clip or Group: re-init the sound (08 section 8.3.2 steps 6-7).
		if ((static_cast<uint32_t>(change) &
				(static_cast<uint32_t>(AudioSourceChange::Clip) | static_cast<uint32_t>(AudioSourceChange::Group))) != 0)
		{
			const float position = GetPlaybackPosition();
			const bool wasPlaying = IsPlaying();
			(void)InitSound(component);
			if (position > 0.0f)
			{
				Seek(position);
				if (wasPlaying)
				{
					ma_sound_start(m_Sound.get());
				}
			}
			return;
		}
		m_Component = component;
		m_Group = component.Group;
		ApplyField(component, change);
	}

	void AudioSourceInstance::Play()
	{
		if (!m_SoundInitialized)
		{
			// 08 section 8.3.2 step 2: the warning lives here, once per instance, so
			// a source nobody plays never logs and a source played twice logs once.
			if (m_NoPlayableClip && !m_NoClipWarned)
			{
				m_NoClipWarned = true;
				BS_CORE_WARN_TAG(Tag, "AudioSource on '{}' has no playable clip", m_EntityName);
			}
			return;
		}
		// A sound only starts when no pause reason is active (08 section 8.6).
		m_Paused = false;
		if (!m_PausedByEngine && !m_PausedByInactive)
		{
			// Restart from the beginning.
			ma_sound_seek_to_second(m_Sound.get(), 0.0f);
			ma_sound_start(m_Sound.get());
		}
	}

	void AudioSourceInstance::Stop()
	{
		if (!m_SoundInitialized)
		{
			return;
		}
		// Stop clears the cursor (08 section 8.3.1).
		ma_sound_stop(m_Sound.get());
		m_Paused = false;
	}

	void AudioSourceInstance::Pause()
	{
		if (!m_SoundInitialized)
		{
			return;
		}
		m_Paused = true;
		if (ma_sound_is_playing(m_Sound.get()))
		{
			// Stop keeps the cursor (08 section 8.3.1's Pause).
			ma_sound_stop(m_Sound.get());
		}
	}

	void AudioSourceInstance::Resume()
	{
		if (!m_SoundInitialized)
		{
			return;
		}
		m_Paused = false;
		if (!m_PausedByEngine && !m_PausedByInactive)
		{
			ma_sound_start(m_Sound.get());
		}
	}

	bool AudioSourceInstance::IsPlaying() const
	{
		return m_SoundInitialized && ma_sound_is_playing(m_Sound.get()) == MA_TRUE;
	}

	bool AudioSourceInstance::IsPaused() const
	{
		// Paused by any reason, and not currently playing.
		return !IsPlaying() && (m_Paused || m_PausedByEngine || m_PausedByInactive);
	}

	void AudioSourceInstance::Seek(float seconds)
	{
		if (!m_SoundInitialized)
		{
			return;
		}
		// Section 8.3.2's Seek: a position outside the clip is clamped, not an error.
		const float length = GetLength();
		ma_sound_seek_to_second(m_Sound.get(), std::clamp(seconds, 0.0f, length));
	}

	float AudioSourceInstance::GetPlaybackPosition() const
	{
		if (!m_SoundInitialized)
		{
			return 0.0f;
		}
		ma_uint64 cursor = 0;
		ma_uint64 length = 0;
		ma_sound_get_cursor_in_pcm_frames(m_Sound.get(), &cursor);
		ma_sound_get_length_in_pcm_frames(m_Sound.get(), &length);
		// The cursor and length are in the sound's sample rate; the engine's decode
		// rate is the spec's sample rate.
		const uint32_t rate = m_Engine.GetSpecificationSampleRate();
		return rate > 0 ? static_cast<float>(cursor) / static_cast<float>(rate) : 0.0f;
	}

	float AudioSourceInstance::GetLength() const
	{
		if (!m_SoundInitialized)
		{
			return 0.0f;
		}
		ma_uint64 length = 0;
		ma_sound_get_length_in_pcm_frames(m_Sound.get(), &length);
		const uint32_t rate = m_Engine.GetSpecificationSampleRate();
		return rate > 0 ? static_cast<float>(length) / static_cast<float>(rate) : 0.0f;
	}

	void AudioSourceInstance::SetWorldTransform(const glm::vec3& position, const glm::vec3& forward)
	{
		if (!m_SoundInitialized)
		{
			return;
		}
		m_WorldPosition = position;
		m_WorldForward = forward;
		// Only meaningful for a spatial sound; 2D sources ignore it.
		ma_sound_set_position(m_Sound.get(), position.x, position.y, position.z);
		// 08 section 8.4 step 2: the direction goes with the position, or miniaudio
		// keeps the last one and a turning source points the wrong way.
		ma_sound_set_direction(m_Sound.get(), forward.x, forward.y, forward.z);
	}

	void AudioSourceInstance::SetEnginePaused(bool paused)
	{
		m_PausedByEngine = paused;
		if (!m_SoundInitialized)
		{
			return;
		}
		if (paused)
		{
			if (ma_sound_is_playing(m_Sound.get()))
			{
				ma_sound_stop(m_Sound.get());
			}
		}
		else if (!m_Paused && !m_PausedByInactive)
		{
			ma_sound_start(m_Sound.get());
		}
	}

	void AudioSourceInstance::SetEntityActive(bool active)
	{
		if (active)
		{
			if (m_PausedByInactive)
			{
				m_PausedByInactive = false;
				if (!m_Paused && !m_PausedByEngine && m_PlayingBeforeInactive && m_SoundInitialized)
				{
					ma_sound_start(m_Sound.get());
				}
			}
		}
		else
		{
			if (!m_PausedByInactive && m_SoundInitialized && ma_sound_is_playing(m_Sound.get()))
			{
				m_PlayingBeforeInactive = true;
				ma_sound_stop(m_Sound.get());
			}
			m_PausedByInactive = true;
		}
	}
} // namespace Basalt
