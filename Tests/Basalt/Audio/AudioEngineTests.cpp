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
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Scene/Components.h"

#include <doctest.h>

#include <cmath>
#include <filesystem>
#include <format>
#include <memory>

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

		AssetHandle RegisterClip(const Ref<AudioClip>& clip, const std::string& path, AssetHandle handle)
		{
			AssetMetadata metadata;
			metadata.Handle = handle;
			metadata.Type = AssetType::AudioClip;
			metadata.Path = path;
			RegisterAsset(clip, metadata);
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

			AudioSourceInstance source(engine, assets, component);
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
			AudioSourceInstance musicSource(engine, assets, musicComponent);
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
}
