// AudioEngine, docs/design/08-Audio.md section 8.1. The two named cases are
// 13-Testing.md section 13.3's "Audio: headless init" and "Audio: volume and
// groups".
//
// Every case runs headless (no audio device), so the engine pulls frames in
// simulated time and a test can assert on the mix it hears. The VFS bridges
// miniaudio to Tests/Data, and a RuntimeAssetManager resolves the clip handle to
// an AudioClip the way the editor's importer would.

#include "Basalt/Audio/AudioEngine.h"

#include "Basalt/Asset/AudioClip.h"
#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Audio/AudioSourceInstance.h"
#include "Basalt/Audio/EngineAudioVfs.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Time.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/FileSystem/PakArchive.h"
#include "Basalt/FileSystem/PakWriter.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/RuntimeSession.h"
#include "Basalt/Scene/Scene.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <vector>

using namespace Basalt;

#ifndef BS_TEST_DATA_DIR
#error "BasaltTests must be compiled with BS_TEST_DATA_DIR"
#endif

namespace
{
	// A RuntimeAssetManager that can register a clip under a chosen handle, the
	// same shape PrepassTests' TestAssetManager uses.
	class TestAssetManager final : public RuntimeAssetManager
	{
	public:
		using RuntimeAssetManager::RuntimeAssetManager;

		AssetHandle RegisterClip(
			const Ref<AudioClip>& clip, const std::string& path, AssetHandle handle, AssetFlags flags = AssetFlags::None)
		{
			AssetMetadata metadata;
			metadata.Handle = handle;
			metadata.Type = AssetType::AudioClip;
			metadata.Path = path;
			RegisterAsset(clip, metadata, flags);
			return handle;
		}
	};

	// Mounts Tests/Data as the "assets" scheme and returns the file system. The
	// sine clip then lives at assets://Audio/Sine440_1s.wav.
	bool MountTestData(VirtualFileSystem& fileSystem)
	{
		return fileSystem.MountDirectory("assets", std::filesystem::path(BS_TEST_DATA_DIR), false).IsOk();
	}

	// Builds a clip asset for a mounted file and registers it under `handle`.
	Ref<AudioClip> RegisterSineClip(TestAssetManager& assets, AssetHandle handle)
	{
		auto clip = std::make_shared<AudioClip>();
		clip->SetData("assets://Audio/Sine440_1s.wav", AudioClip::LoadMode::Decompress, 1.0f, 1, 44100);
		assets.RegisterClip(clip, "assets://Audio/Sine440_1s.wav", handle);
		return clip;
	}

	// The headless specification the tests share: no device, the test VFS, a
	// deterministic sample rate.
	AudioEngineSpecification HeadlessSpec(VirtualFileSystem& fileSystem)
	{
		AudioEngineSpecification spec;
		spec.Headless = true;
		spec.FileSystem = &fileSystem;
		spec.SampleRate = 48000;
		return spec;
	}
	// Reads a mounted file into memory, the way an importer would when it cooks a
	// pak. A `std::istreambuf_iterator` is what one writes by instinct and what
	// GCC's -Wnull-dereference reports against, so the loop says so.
	bool ReadWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& out)
	{
		std::FILE* const file = std::fopen(Basalt::FileSystem::ToUtf8(path).c_str(), "rb");
		if (file == nullptr)
		{
			return false;
		}
		std::uint8_t buffer[8192];
		for (;;)
		{
			const std::size_t got = std::fread(buffer, 1, sizeof(buffer), file);
			out.insert(out.end(), buffer, buffer + got);
			if (got < sizeof(buffer))
			{
				break;
			}
		}
		const bool ok = std::ferror(file) == 0;
		std::fclose(file);
		return ok;
	}

	// The root-mean-square of an interleaved stereo f32 mix.
	float MixRms(const std::span<const float> mix)
	{
		if (mix.empty())
		{
			return 0.0f;
		}
		double sum = 0.0;
		for (const float sample : mix)
		{
			sum += static_cast<double>(sample) * static_cast<double>(sample);
		}
		return static_cast<float>(std::sqrt(sum / static_cast<double>(mix.size())));
	}
} // namespace

TEST_SUITE("Unit")
{
	// 13-Testing.md "Audio: headless init".
	TEST_CASE("Audio: headless init")
	{
		VirtualFileSystem fileSystem;
		REQUIRE(MountTestData(fileSystem));

		AudioEngine engine;
		{
			const Result<void> result = engine.Initialize(HeadlessSpec(fileSystem));
			REQUIRE(result.IsOk());
			CHECK(engine.IsInitialized());
			// Headless opens no device (08 section 8.1.3 step 4).
			CHECK_FALSE(engine.HasDevice());
		}

		// Idempotent shutdown: a second Shutdown is a no-op (08 section 8.1.4).
		engine.Shutdown();
		CHECK_FALSE(engine.IsInitialized());
		engine.Shutdown();
		CHECK_FALSE(engine.IsInitialized());
	}

	// 13-Testing.md "Audio: volume and groups".
	TEST_CASE("Audio: volume and groups")
	{
		VirtualFileSystem fileSystem;
		REQUIRE(MountTestData(fileSystem));

		TestAssetManager assets(nullptr);
		// A valid handle for the sine clip; the exact value is irrelevant to the
		// engine, which resolves it through the asset manager.
		const AssetHandle sineHandle(0x000000000000A001ULL);
		RegisterSineClip(assets, sineHandle);

		AudioEngine engine;
		REQUIRE(engine.Initialize(HeadlessSpec(fileSystem)).IsOk());

		// The three groups exist and default to 1.0 (08 section 8.1.3 step 5-6).
		CHECK(engine.GetGroupVolume(AudioGroup::Master) == doctest::Approx(1.0f));
		CHECK(engine.GetGroupVolume(AudioGroup::Music) == doctest::Approx(1.0f));
		CHECK(engine.GetGroupVolume(AudioGroup::SFX) == doctest::Approx(1.0f));

		// Clamped to [0, 1] with a Warn when out of range (08 section 8.6).
		engine.SetGroupVolume(AudioGroup::SFX, 0.5f);
		CHECK(engine.GetGroupVolume(AudioGroup::SFX) == doctest::Approx(0.5f));
		engine.SetGroupVolume(AudioGroup::SFX, 2.0f);
		CHECK(engine.GetGroupVolume(AudioGroup::SFX) == doctest::Approx(1.0f));
		engine.SetGroupVolume(AudioGroup::SFX, -1.0f);
		CHECK(engine.GetGroupVolume(AudioGroup::SFX) == doctest::Approx(0.0f));
		engine.SetGroupVolume(AudioGroup::SFX, 1.0f);

		// A playing SFX source: the sine clip in the SFX group, spatial off so the
		// listener distance does not attenuate it. The sine is periodic, so the RMS of
		// a 0.1 s window is stable across updates and scales with the group volume.
		{
			AudioSourceComponent component;
			component.Clip = sineHandle;
			component.Group = AudioGroup::SFX;
			component.Spatial = false;
			component.Volume = 1.0f;
			component.PlayOnStart = true;

			AudioSourceInstance source(engine, assets, component, "VolumeGroups");
			CHECK(source.IsPlaying());

			// Full volume: the mix is audible (RMS > 0).
			engine.Update(0.1f);
			const float fullRms = MixRms(engine.GetLastHeadlessMix());
			CHECK(fullRms > 0.0f);

			// SFX at 0.5: the RMS is half the full-volume RMS within 1% (08 section 8.6
			// and 8.11's "volume and groups").
			engine.SetGroupVolume(AudioGroup::SFX, 0.5f);
			engine.Update(0.1f);
			const float halfRms = MixRms(engine.GetLastHeadlessMix());
			CHECK(halfRms == doctest::Approx(fullRms * 0.5f).epsilon(0.01f));

			// Master at 0 silences everything (08 section 8.6).
			engine.SetGroupVolume(AudioGroup::Master, 0.0f);
			engine.Update(0.1f);
			CHECK(MixRms(engine.GetLastHeadlessMix()) == doctest::Approx(0.0f).epsilon(0.001f));
		}

		// A Music-group source is independent of the SFX group's volume. Restore the
		// master first so the Music source is audible.
		{
			engine.SetGroupVolume(AudioGroup::Master, 1.0f);
			engine.SetGroupVolume(AudioGroup::SFX, 1.0f);
			AudioSourceComponent musicComponent;
			musicComponent.Clip = sineHandle;
			musicComponent.Group = AudioGroup::Music;
			musicComponent.Spatial = false;
			musicComponent.PlayOnStart = true;
			AudioSourceInstance musicSource(engine, assets, musicComponent, "MusicGroup");
			CHECK(musicSource.IsPlaying());

			// The Music source is audible on its own.
			engine.Update(0.1f);
			CHECK(MixRms(engine.GetLastHeadlessMix()) > 0.0f);

			// Lowering SFX to 0 does not silence the Music source.
			engine.SetGroupVolume(AudioGroup::SFX, 0.0f);
			engine.Update(0.1f);
			CHECK(MixRms(engine.GetLastHeadlessMix()) > 0.0f);
			CHECK(musicSource.IsPlaying());
		}

		// The sources are destroyed here, before the engine shuts down (08 section
		// 8.1.4 step 3: every source must already be destroyed).
		engine.Shutdown();
	}

	// 13-Testing.md "Audio: play produces signal".
	TEST_CASE("Audio: play produces signal")
	{
		VirtualFileSystem fileSystem;
		REQUIRE(MountTestData(fileSystem));

		TestAssetManager assets(nullptr);
		const AssetHandle sineHandle(0x000000000000A002ULL);
		RegisterSineClip(assets, sineHandle);

		AudioEngine engine;
		REQUIRE(engine.Initialize(HeadlessSpec(fileSystem)).IsOk());

		AudioSourceComponent component;
		component.Clip = sineHandle;
		component.Spatial = false;
		component.Volume = 1.0f;
		component.PlayOnStart = true;

		{
			AudioSourceInstance source(engine, assets, component, "SignalSource");
			CHECK(source.IsPlaying());

			// 0.1 s at 48 kHz is 4800 frames, stereo interleaved (08 section 8.4 step 3).
			engine.Update(0.1f);
			CHECK(engine.GetLastHeadlessMix().size() == 9600u);
			// The sine is amplitude 0.5, so its RMS sits near 0.5 / sqrt(2).
			CHECK(MixRms(engine.GetLastHeadlessMix()) > 0.1f);

			// Stopped: the next window is silence.
			source.Stop();
			engine.Update(0.1f);
			CHECK(MixRms(engine.GetLastHeadlessMix()) == doctest::Approx(0.0f).epsilon(0.001f));
		}

		engine.Shutdown();
	}

	// 13-Testing.md "Audio: pause/resume".
	TEST_CASE("Audio: pause/resume")
	{
		VirtualFileSystem fileSystem;
		REQUIRE(MountTestData(fileSystem));

		TestAssetManager assets(nullptr);
		const AssetHandle sineHandle(0x000000000000A003ULL);
		RegisterSineClip(assets, sineHandle);

		AudioEngine engine;
		REQUIRE(engine.Initialize(HeadlessSpec(fileSystem)).IsOk());

		AudioSourceComponent component;
		component.Clip = sineHandle;
		component.Spatial = false;
		component.PlayOnStart = true;

		{
			AudioSourceInstance source(engine, assets, component, "PauseSource");
			engine.Update(0.05f);
			const float played = source.GetPlaybackPosition();
			CHECK(played > 0.01f);

			// Paused: the cursor does not move while the engine keeps pulling frames.
			source.Pause();
			CHECK_FALSE(source.IsPlaying());
			CHECK(source.IsPaused());
			engine.Update(0.1f);
			engine.Update(0.1f);
			engine.Update(0.1f);
			CHECK(source.GetPlaybackPosition() == doctest::Approx(played).epsilon(0.0001f));

			// Resumed: playback continues from the paused position, not from zero.
			source.Resume();
			CHECK(source.IsPlaying());
			engine.Update(0.05f);
			const float resumed = source.GetPlaybackPosition();
			CHECK(resumed > played);
			CHECK(resumed == doctest::Approx(played + 0.05f).epsilon(0.2f));
		}

		engine.Shutdown();
	}

	// 13-Testing.md "Audio: focus loss mutes a session whose game asks for it".
	TEST_CASE("Audio: focus loss mutes a session whose game asks for it")
	{
		VirtualFileSystem fileSystem;
		REQUIRE(MountTestData(fileSystem));

		TestAssetManager assets(nullptr);
		const AssetHandle sineHandle(0x000000000000A00AULL);
		RegisterSineClip(assets, sineHandle);

		AudioEngine engine;
		REQUIRE(engine.Initialize(HeadlessSpec(fileSystem)).IsOk());

		AudioSourceComponent component;
		component.Clip = sineHandle;
		component.Spatial = false;
		component.PlayOnStart = true;

		RuntimeSessionOptions asked;
		asked.Audio = &engine;
		asked.MuteAudioWhenUnfocused = true;

		{
			AudioSourceInstance source(engine, assets, component, "FocusSource");
			engine.Update(0.05f);
			const float beforeMute = MixRms(engine.GetLastHeadlessMix());
			CHECK(beforeMute > 0.1f);
			const float positionBeforeMute = source.GetPlaybackPosition();

			// 08 section 8.8's third caller: a game that asked for it goes quiet when
			// its window is not focused.
			RuntimeSession session(asked);
			CHECK_FALSE(session.IsAudioMutedByFocus());
			session.SetWindowFocused(false);
			CHECK(session.IsAudioMutedByFocus());

			engine.Update(0.05f);
			// What has to hold is that the game went quiet, not that the buffer is
			// bit-exact silence: a pull that overlaps the moment of the pause still
			// carries a tail of what was playing, and how long that tail is belongs to
			// miniaudio. Two orders of magnitude down is the game being silent, and a
			// source left running would be nowhere near it.
			CHECK_MESSAGE(MixRms(engine.GetLastHeadlessMix()) < beforeMute * 0.01f, "muting left the game audible");
			CHECK_MESSAGE(source.GetPlaybackPosition() == doctest::Approx(positionBeforeMute).epsilon(0.0001f),
				"a muted source is paused, not stopped: it did not restart");

			// A second loss while already held down changes nothing, so the session
			// stays the one reason the game is silent.
			session.SetWindowFocused(false);
			engine.Update(0.05f);
			CHECK(MixRms(engine.GetLastHeadlessMix()) < beforeMute * 0.01f);

			// Focus back: the sound returns from where it left off.
			session.SetWindowFocused(true);
			CHECK_FALSE(session.IsAudioMutedByFocus());
			engine.Update(0.05f);
			CHECK(MixRms(engine.GetLastHeadlessMix()) > 0.1f);
			CHECK(source.GetPlaybackPosition() > positionBeforeMute);

			// A focus the session never took resumes nothing, which matters because a
			// script can pause the same source for its own reason.
			session.SetWindowFocused(true);
			CHECK_FALSE(session.IsAudioMutedByFocus());
		}

		// A session that was not asked to mute leaves the game alone: an editor's play
		// session and a script test share the window the user is working in.
		{
			RuntimeSessionOptions notAsked;
			notAsked.Audio = &engine;
			RuntimeSession session(notAsked);
			AudioSourceInstance source(engine, assets, component, "UnaskedSource");
			session.SetWindowFocused(false);
			CHECK_FALSE(session.IsAudioMutedByFocus());
			engine.Update(0.05f);
			CHECK(MixRms(engine.GetLastHeadlessMix()) > 0.1f);
		}

		// A session with no audio engine still tracks the focus, and does not crash:
		// the rule is the session's, the engine is only what it acts on.
		{
			RuntimeSessionOptions withoutEngine;
			withoutEngine.MuteAudioWhenUnfocused = true;
			RuntimeSession session(withoutEngine);
			session.SetWindowFocused(false);
			CHECK(session.IsAudioMutedByFocus());
			session.SetWindowFocused(true);
			CHECK_FALSE(session.IsAudioMutedByFocus());
		}

		engine.Shutdown();
	}

	// 13-Testing.md "Audio: spatial attenuation".
	TEST_CASE("Audio: spatial attenuation")
	{
		VirtualFileSystem fileSystem;
		REQUIRE(MountTestData(fileSystem));

		TestAssetManager assets(nullptr);
		const AssetHandle sineHandle(0x000000000000A004ULL);
		RegisterSineClip(assets, sineHandle);

		AudioEngine engine;
		REQUIRE(engine.Initialize(HeadlessSpec(fileSystem)).IsOk());

		// The listener keeps its default: the origin facing -Z (08 section 8.3.2).
		AudioSourceComponent component;
		component.Clip = sineHandle;
		component.Spatial = true;
		component.MinDistance = 1.0f;
		component.MaxDistance = 50.0f;
		component.Rolloff = 1.0f;

		{
			// The near source: two metres out, inverse falloff over a 1-50 m band.
			AudioSourceInstance nearSource(engine, assets, component, "NearSource");
			nearSource.SetWorldTransform(glm::vec3(2.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
			nearSource.Play();
			engine.Update(0.1f);
			const float nearRms = MixRms(engine.GetLastHeadlessMix());
			CHECK(nearRms > 0.0f);
			nearSource.Stop();

			// The far source, alone: twenty metres out on the same settings.
			AudioSourceInstance farSource(engine, assets, component, "FarSource");
			farSource.SetWorldTransform(glm::vec3(20.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
			farSource.Play();
			engine.Update(0.1f);
			CHECK_MESSAGE(nearRms > MixRms(engine.GetLastHeadlessMix()), "20 m is not quieter than 2 m");
		}

		engine.Shutdown();
	}

	// 13-Testing.md "Audio: formats": every supported container, in both load modes.
	TEST_CASE("Audio: formats")
	{
		VirtualFileSystem fileSystem;
		REQUIRE(MountTestData(fileSystem));

		TestAssetManager assets(nullptr);
		AudioEngine engine;
		REQUIRE(engine.Initialize(HeadlessSpec(fileSystem)).IsOk());

		uint64_t handleValue = 0x000000000000A010ULL;
		for (const char* const extension : { "wav", "flac", "mp3", "ogg" })
		{
			for (const AudioClip::LoadMode mode : { AudioClip::LoadMode::Decompress, AudioClip::LoadMode::Stream })
			{
				const std::string path = std::format("assets://Audio/Sine440_1s.{}", extension);
				auto clip = std::make_shared<AudioClip>();
				clip->SetData(path, mode, 1.0f, 1, 44100);
				const AssetHandle handle(handleValue++);
				assets.RegisterClip(clip, path, handle);

				AudioSourceComponent component;
				component.Clip = handle;
				component.Spatial = false;
				component.PlayOnStart = true;

				const std::string label = std::string(extension) + (mode == AudioClip::LoadMode::Stream ? " stream" : " decode");
				{
					AudioSourceInstance source(engine, assets, component, "FormatSource");
					engine.Update(0.1f);
					CHECK_MESSAGE(MixRms(engine.GetLastHeadlessMix()) > 0.0f, (label + " does not decode"));
				}
			}
		}

		engine.Shutdown();
	}

	// 13-Testing.md "Audio: missing clip": a silent instance that complains once.
	TEST_CASE("Audio: missing clip")
	{
		VirtualFileSystem fileSystem;
		REQUIRE(MountTestData(fileSystem));

		TestAssetManager assets(nullptr);

		// The environment records the engine's log so the case can count warnings.
		Basalt::Testing::TestEnvironment environment;

		AudioEngine engine;
		REQUIRE(engine.Initialize(HeadlessSpec(fileSystem)).IsOk());

		AudioSourceComponent component;
		component.Spatial = false;
		component.PlayOnStart = true;

		{
			// Clip stays invalid: the instance is silent and never starts.
			AudioSourceInstance source(engine, assets, component, "CliplessSource");
			CHECK_FALSE(source.IsPlaying());
			source.Play();
			source.Play();

			engine.Update(0.1f);
			CHECK(MixRms(engine.GetLastHeadlessMix()) == doctest::Approx(0.0f).epsilon(0.001f));
		}

		std::size_t warnings = 0;
		for (const Basalt::LogRecord& record : environment.GetLogRecords(Basalt::LogLevel::Warn))
		{
			if (record.Message.find("CliplessSource") != std::string::npos)
			{
				++warnings;
			}
		}
		CHECK_MESSAGE(warnings == 1, (std::string("two Play() calls logged ") + std::to_string(warnings) + " warnings, not one"));

		engine.Shutdown();
	}

	// The scene wiring of 08-Audio.md section 8.4: the running scene owns the
	// sources, moves them with their entities and destroys them with the run.
	TEST_CASE("Audio: the scene owns and updates sources")
	{
		VirtualFileSystem fileSystem;
		REQUIRE(MountTestData(fileSystem));

		TestAssetManager assets(nullptr);
		const AssetHandle sineHandle(0x000000000000A005ULL);
		RegisterSineClip(assets, sineHandle);

		AudioEngine engine;
		REQUIRE(engine.Initialize(HeadlessSpec(fileSystem)).IsOk());

		Scene scene("AudioScene");
		// CreateEntity always adds the Transform (05-ECS-Scene.md section 5.7.1).
		Entity emitter = scene.CreateEntity("Emitter");
		{
			AudioSourceComponent& component = emitter.AddComponent<AudioSourceComponent>();
			component.Clip = sineHandle;
			component.Spatial = true;
			component.PlayOnStart = true;
		}
		Entity listener = scene.CreateEntity("Listener");
		listener.AddComponent<AudioListenerComponent>();

		RuntimeContext context;
		context.Audio = &engine;
		context.Assets = &assets;
		REQUIRE(scene.OnRuntimeStart(context).IsOk());

		AudioSourceInstance* source = scene.GetAudioSource(emitter);
		REQUIRE(source != nullptr);
		CHECK_MESSAGE(source->IsPlaying(), "PlayOnStart did not start the source");

		// A frame with the emitter moved: the source follows its entity, position
		// and forward together (08 section 8.4 step 2).
		emitter.GetComponent<TransformComponent>().Translation = glm::vec3(5.0f, 0.0f, 0.0f);
		scene.OnUpdateRuntime(Timestep(0.05f));
		CHECK(source->GetWorldPosition().x == doctest::Approx(5.0f));
		CHECK(source->GetWorldPosition().y == doctest::Approx(0.0f));
		CHECK(source->GetWorldPosition().z == doctest::Approx(0.0f));

		// Turned a quarter turn about +Y, the forward follows with it (08 section
		// 8.4 step 2): -Z becomes -X.
		emitter.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		scene.OnUpdateRuntime(Timestep(0.05f));
		CHECK(source->GetWorldForward().x == doctest::Approx(-1.0f));
		CHECK(source->GetWorldForward().y == doctest::Approx(0.0f));
		CHECK(source->GetWorldForward().z == doctest::Approx(0.0f));

		// Stopping the run destroys every source (08 section 8.1.4 step 3).
		scene.OnRuntimeStop();
		CHECK(scene.GetAudioSource(emitter) == nullptr);

		engine.Shutdown();
	}

	// The warn-once rules of 08-Audio.md sections 8.3.2 and 8.5: a broken one-shot
	// clip and an empty distance band each complain once, not every call.
	TEST_CASE("Audio: unplayable clips warn once per handle")
	{
		VirtualFileSystem fileSystem;
		REQUIRE(MountTestData(fileSystem));

		TestAssetManager assets(nullptr);
		// A clip in the error state plays nothing either (08 section 8.3.1).
		auto broken = std::make_shared<AudioClip>();
		broken->SetData("assets://Audio/Sine440_1s.wav", AudioClip::LoadMode::Decompress, 1.0f, 1, 44100);
		const AssetHandle brokenHandle(0x000000000000A006ULL);
		assets.RegisterClip(broken, "assets://Audio/Sine440_1s.wav", brokenHandle, AssetFlags::Error);

		Basalt::Testing::TestEnvironment environment;

		AudioEngine engine;
		REQUIRE(engine.Initialize(HeadlessSpec(fileSystem)).IsOk());

		// One-shots: the null clip warns once and the broken clip warns once.
		CHECK_FALSE(engine.PlayOneShot(nullptr, {}).IsValid());
		CHECK_FALSE(engine.PlayOneShot(nullptr, {}).IsValid());
		CHECK_FALSE(engine.PlayOneShot(assets.GetAsset<AudioClip>(brokenHandle), {}).IsValid());
		CHECK_FALSE(engine.PlayOneShot(assets.GetAsset<AudioClip>(brokenHandle), {}).IsValid());

		// Distances: a MaxDistance at or below the MinDistance warns once per
		// instance, at init and on every later edit alike.
		const AssetHandle sineHandle(0x000000000000A007ULL);
		RegisterSineClip(assets, sineHandle);
		AudioSourceComponent component;
		component.Clip = sineHandle;
		component.Spatial = true;
		component.MinDistance = 2.0f;
		component.MaxDistance = 1.0f;
		{
			AudioSourceInstance source(engine, assets, component, "NarrowBand");
			source.ApplyComponent(component, AudioSourceChange::MaxDistance);
			source.ApplyComponent(component, AudioSourceChange::MaxDistance);
		}

		std::size_t oneShotWarnings = 0;
		std::size_t bandWarnings = 0;
		for (const Basalt::LogRecord& record : environment.GetLogRecords(Basalt::LogLevel::Warn))
		{
			if (record.Message.find("PlayOneShot:") != std::string::npos)
			{
				++oneShotWarnings;
			}
			if (record.Message.find("NarrowBand") != std::string::npos)
			{
				++bandWarnings;
			}
		}
		CHECK_MESSAGE(
			oneShotWarnings == 2, (std::string("four bad one-shots logged ") + std::to_string(oneShotWarnings) + " warnings, not two"));
		CHECK_MESSAGE(
			bandWarnings == 1, (std::string("three edits to one source logged ") + std::to_string(bandWarnings) + " warnings, not one"));

		engine.Shutdown();
	}

	// 13-Testing.md "Audio: one-shot stealing": a full pool steals the oldest
	// serial, and a stale handle is a no-op (08-Audio.md section 8.5).
	TEST_CASE("Audio: one-shot stealing")
	{
		VirtualFileSystem fileSystem;
		REQUIRE(MountTestData(fileSystem));

		TestAssetManager assets(nullptr);
		const AssetHandle sineHandle(0x000000000000A008ULL);
		RegisterSineClip(assets, sineHandle);
		// A different clip, so the mix proves which voice is still in the slot.
		auto noiseClip = std::make_shared<AudioClip>();
		noiseClip->SetData("assets://Audio/Noise_10s.ogg", AudioClip::LoadMode::Decompress, 10.0f, 2, 48000);
		const AssetHandle noiseHandle(0x000000000000A009ULL);
		assets.RegisterClip(noiseClip, "assets://Audio/Noise_10s.ogg", noiseHandle);

		AudioEngineSpecification spec = HeadlessSpec(fileSystem);
		spec.MaxOneShotVoices = 8;
		AudioEngine engine;
		REQUIRE(engine.Initialize(spec).IsOk());

		const Ref<AudioClip> sine = assets.GetAsset<AudioClip>(sineHandle);
		const Ref<AudioClip> noise = assets.GetAsset<AudioClip>(noiseHandle);

		// The eight one-shots fill the pool, slot by slot.
		std::vector<VoiceHandle> handles;
		for (uint32_t slot = 0; slot < 8; ++slot)
		{
			const VoiceHandle handle = engine.PlayOneShot(sine, {});
			CHECK_MESSAGE(handle.IsValid(), "the one-shot did not start");
			CHECK(handle.Slot == slot);
			handles.push_back(handle);
		}

		// The ninth steals the slot of the oldest serial: slot zero.
		const VoiceHandle ninth = engine.PlayOneShot(noise, {});
		CHECK(ninth.IsValid());
		CHECK_MESSAGE(ninth.Slot == 0, "the ninth one-shot did not take the oldest slot");

		// Only the stolen slot plays now; the stale handle for it is a no-op and
		// the voice keeps playing, while the real handle silences it.
		for (std::size_t i = 1; i < handles.size(); ++i)
		{
			engine.StopOneShot(handles[i]);
		}
		engine.Update(0.1f);
		CHECK(MixRms(engine.GetLastHeadlessMix()) > 0.0f);

		engine.StopOneShot(handles[0]);
		engine.Update(0.1f);
		CHECK_MESSAGE(MixRms(engine.GetLastHeadlessMix()) > 0.0f, "the stale handle stopped the stolen voice");

		engine.StopOneShot(ninth);
		engine.Update(0.1f);
		CHECK(MixRms(engine.GetLastHeadlessMix()) == doctest::Approx(0.0f).epsilon(0.001f));

		engine.Shutdown();
	}

	TEST_CASE("Audio: stream error warns once per stream")
	{
		Basalt::Testing::TestEnvironment environment;

		// A reader that fails mid-stream: what a disappearing pak or disk answers
		// after the clip has started (08 section 8.8's stream-error row).
		struct FailingReader : Basalt::IFileReader
		{
			Basalt::Result<size_t> Read(std::span<uint8_t> destination) override
			{
				return Basalt::MakeError(Basalt::ErrorCode::IoError, "the disk went away");
			}
			Basalt::Result<void> Seek(int64_t offset, Basalt::SeekOrigin origin) override { return {}; }
			uint64_t Tell() const override { return 0; }
			uint64_t GetSize() const override { return 0; }
		};

		Basalt::AudioVfsStream stream(std::make_unique<FailingReader>(), "assets://Audio/broken.ogg");
		std::uint8_t storage[16];
		const std::span<uint8_t> buffer(storage);

		CHECK(stream.Read(buffer).IsError());
		CHECK_MESSAGE(stream.Read(buffer).IsError(), "the stream keeps failing");

		std::size_t warns = 0;
		for (const Basalt::LogRecord& record : environment.GetLogRecords(Basalt::LogLevel::Warn))
		{
			if (record.Message.find("Audio stream error on 'assets://Audio/broken.ogg'") != std::string::npos)
			{
				++warns;
			}
		}
		CHECK_MESSAGE(warns == 1, "the stream error warns once, with the path");
	}

	// 13-Testing.md "Audio: pak VFS": a clip that arrives from a pak rather than
	// from a directory. Section 4.6.3 stores audio uncompressed, and this is the
	// case that proves the streaming path survives the trip through the archive.
	TEST_CASE("Audio: pak VFS")
	{
		Basalt::Testing::TestEnvironment env;

		std::vector<uint8_t> wav;
		REQUIRE_MESSAGE(
			ReadWholeFile(std::filesystem::path(BS_TEST_DATA_DIR) / "Audio" / "Sine440_1s.wav", wav), "the sine clip is readable");
		REQUIRE_MESSAGE(wav.size() > 0, "and is not empty");

		Basalt::PakInput input;
		input.Handle = 0x000000000000B001ULL;
		input.Type = static_cast<uint32_t>(Basalt::AssetType::AudioClip);
		input.Path = "Audio/Sine440_1s.wav";
		input.Blob = wav;
		// Stored, not compressed: 04 section 4.6.3.
		input.Store = true;

		const std::filesystem::path pakPath = env.GetTempDirectory() / "AudioPak.pak";
		REQUIRE_MESSAGE(Basalt::PakWriter::Write(pakPath, std::span<const Basalt::PakInput>(&input, 1)).IsOk(), "the pak writes");

		// The pak is mounted as the same scheme the directory mount uses, so nothing
		// downstream can tell where the bytes came from -- that is the point.
		const auto opened = Basalt::PakArchive::Open(pakPath);
		REQUIRE_MESSAGE(opened.IsOk(), "the pak opens");

		Basalt::VirtualFileSystem fileSystem;
		REQUIRE_MESSAGE(fileSystem.MountPak("assets", opened.GetValue()).IsOk(), "the pak mounts as assets://");

		// Read it back through the mount before playing it, so a case that passes
		// because the bytes were never the pak's is impossible: the archive has to
		// serve the identical file.
		const auto roundTripped = fileSystem.ReadBytes("assets://Audio/Sine440_1s.wav");
		REQUIRE_MESSAGE(roundTripped.IsOk(), "the mounted pak serves the clip");
		const bool identical = std::equal(roundTripped.GetValue().begin(), roundTripped.GetValue().end(), wav.begin(), wav.end());
		CHECK_MESSAGE(identical, "the pak serves different bytes than the file it was packed from");

		TestAssetManager assets(nullptr);
		AudioEngine engine;
		REQUIRE(engine.Initialize(HeadlessSpec(fileSystem)).IsOk());

		const std::string path = "assets://Audio/Sine440_1s.wav";
		auto clip = std::make_shared<AudioClip>();
		clip->SetData(path, AudioClip::LoadMode::Decompress, 1.0f, 1, 44100);
		const Basalt::AssetHandle handle(0x000000000000B001ULL);
		assets.RegisterClip(clip, path, handle);

		AudioSourceComponent component;
		component.Clip = handle;
		component.Spatial = false;
		component.PlayOnStart = true;

		{
			AudioSourceInstance source(engine, assets, component, "PakSource");
			engine.Update(0.1f);
			CHECK_MESSAGE(MixRms(engine.GetLastHeadlessMix()) > 0.0f, "a clip packed into a pak does not produce signal");
		}

		engine.Shutdown();
	}
}
