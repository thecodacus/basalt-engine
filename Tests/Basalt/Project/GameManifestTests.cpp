// The reader half of Docs/design/12-Export.md section 12.4: the manifest an
// exported game reads, and the rule of 10-Editor.md section 10.2.2 that a value
// outside its range is refused rather than clamped.

#include "Basalt/Project/GameManifest.h"

#include <doctest.h>

#include <string>
#include <vector>

using namespace Basalt;

namespace
{
	// The manifest of 12-Export.md section 12.4's example, which is also the shape
	// the exporter writes.
	std::string ExampleManifest()
	{
		return R"JSON({
			"Format": "GameManifest",
			"Version": 1,
			"Name": "Tetris",
			"Company": "DefaultCompany",
			"GameVersion": "1.0.0",
			"Identifier": "com.defaultcompany.tetris",
			"EngineVersion": "1.0.0",
			"PakFormatVersion": 1,
			"SmokeTestSeed": 7,
			"StartupScene": "Scenes/Main.scene",
			"BuildScenes": ["Scenes/Main.scene", "Scenes/GameOver.scene"],
			"Paks": ["Basalt.pak", "Tetris.pak"],
			"Window": { "Title": "Tetris", "Width": 720, "Height": 900, "Fullscreen": false, "Resizable": true },
			"Input": { "Actions": [ { "Name": "MoveLeft", "Bindings": [ { "Type": "Key", "Key": "Left" } ] } ] },
			"Physics": { "FixedRate": 60, "MaxFixedStepsPerFrame": 5, "Gravity": [0, -9.81, 0],
				"Layers": ["Default", "Static", "Blocks"],
				"Collisions": { "Default": ["Default", "Static", "Blocks"] },
				"MaxBodies": 65536, "MaxBodyPairs": 65536, "MaxContactConstraints": 10240,
				"TempAllocatorMB": 16, "WorkerThreads": -1 },
			"Rendering": { "Quality": "Medium", "VSync": true, "RenderScale": 1.0, "MaxShadowedPointLights": 4 },
			"Audio": { "MasterVolume": 1.0, "MusicVolume": 0.8, "SFXVolume": 1.0, "SampleRate": 48000,
				"MaxOneShotVoices": 64, "MuteWhenUnfocused": true },
			"Scripting": { "SoftMemoryLimitMB": 512, "HardMemoryLimitMB": 1024, "EditorTimeBudgetMs": 2000,
				"RuntimeTimeBudgetMs": 10000 }
		})JSON";
	}

	// The example with one top-level key replaced, which is how every case below
	// breaks exactly one rule.
	std::string WithKeyReplaced(std::string_view key, std::string_view replacement)
	{
		std::string manifest = ExampleManifest();
		const std::string needle = std::string("\"") + std::string(key) + "\":";
		const size_t start = manifest.find(needle);
		if (start == std::string::npos) return manifest;
		size_t value = start + needle.size();
		while (value < manifest.size() && (manifest[value] == ' ' || manifest[value] == '\t'))
			++value;
		size_t end = value;
		int depth = 0;
		bool inString = false;
		while (end < manifest.size())
		{
			const char character = manifest[end];
			if (inString)
			{
				if (character == '"') inString = false;
			}
			else if (character == '"')
				inString = true;
			else if (character == '[' || character == '{')
				++depth;
			else if (character == ']' || character == '}')
			{
				if (depth == 0) break;
				--depth;
			}
			else if (character == ',' && depth == 0)
				break;
			++end;
		}
		return manifest.substr(0, value) + std::string(replacement) + manifest.substr(end);
	}
} // namespace

TEST_SUITE("Project")
{
	TEST_CASE("Project: the game manifest reads back what was written")
	{
		const Result<GameManifest> parsed = ParseGameManifest(ExampleManifest(), "game.json");
		const std::string failure = parsed.IsOk() ? std::string{} : parsed.GetError().Message;
		REQUIRE_MESSAGE(parsed.IsOk(), failure);
		const GameManifest& manifest = parsed.GetValue();

		CHECK(manifest.Name == "Tetris");
		CHECK(manifest.Company == "DefaultCompany");
		CHECK(manifest.GameVersion == "1.0.0");
		CHECK(manifest.Identifier == "com.defaultcompany.tetris");
		CHECK(manifest.EngineVersion == "1.0.0");
		CHECK(manifest.PakFormatVersion == 1);
		CHECK(manifest.SmokeTestSeed == 7);
		CHECK(manifest.StartupScene == "Scenes/Main.scene");
		REQUIRE(manifest.BuildScenes.size() == 2);
		CHECK(manifest.BuildScenes[1] == "Scenes/GameOver.scene");
		// Mount order matters: the engine pak first, so a game pak can override it.
		REQUIRE(manifest.Paks.size() == 2);
		CHECK(manifest.Paks[0] == "Basalt.pak");
		CHECK(manifest.Paks[1] == "Tetris.pak");

		CHECK(manifest.Window.Title == "Tetris");
		CHECK(manifest.Window.Width == 720);
		CHECK(manifest.Window.Height == 900);
		CHECK_FALSE(manifest.Window.Fullscreen);
		CHECK(manifest.Window.Resizable);

		CHECK(manifest.Physics.FixedRate == 60);
		CHECK(manifest.Physics.MaxFixedStepsPerFrame == 5);
		CHECK(manifest.Physics.Gravity == glm::vec3(0.0f, -9.81f, 0.0f));
		REQUIRE(manifest.Physics.Layers.size() == 3);
		CHECK(manifest.Physics.Layers[2] == "Blocks");
		CHECK(manifest.Physics.Collisions.contains("Default"));
		CHECK(manifest.Physics.TempAllocatorMB == 16);
		CHECK(manifest.Physics.WorkerThreads == -1);

		CHECK(manifest.Rendering.Quality == "Medium");
		CHECK(manifest.Rendering.VSync);
		CHECK(manifest.Rendering.RenderScale == doctest::Approx(1.0f));
		CHECK(manifest.Rendering.MaxShadowedPointLights == 4);

		CHECK(manifest.Audio.MasterVolume == doctest::Approx(1.0f));
		CHECK(manifest.Audio.MusicVolume == doctest::Approx(0.8f));
		CHECK(manifest.Audio.SampleRate == 48000);
		CHECK(manifest.Audio.MuteWhenUnfocused);

		CHECK(manifest.Scripting.SoftMemoryLimitMB == 512);
		CHECK(manifest.Scripting.HardMemoryLimitMB == 1024);
		CHECK(manifest.Scripting.RuntimeTimeBudgetMs == 10000);

		// `Input.Actions` travels verbatim: decoding it is the input subsystem's
		// job, not the manifest reader's.
		CHECK(manifest.Input["Actions"].size() == 1);
	}

	TEST_CASE("Project: a manifest without the optional sections keeps its defaults")
	{
		std::string manifest = R"JSON({
			"Format": "GameManifest",
			"Version": 1,
			"Name": "Minimal",
			"Identifier": "com.minimal.minimal",
			"StartupScene": "Scenes/Main.scene",
			"BuildScenes": ["Scenes/Main.scene"],
			"Paks": ["Basalt.pak", "Minimal.pak"]
		})JSON";

		const Result<GameManifest> parsed = ParseGameManifest(manifest, "game.json");
		const std::string failure = parsed.IsOk() ? std::string{} : parsed.GetError().Message;
		CAPTURE(failure);
		REQUIRE_MESSAGE(parsed.IsOk(), failure);
		const GameManifest& defaults = parsed.GetValue();

		CHECK(defaults.Identifier == "com.minimal.minimal");
		CHECK(defaults.SmokeTestSeed == 1);
		// The window title defaults to the project name (12-Export.md section 12.4).
		CHECK(defaults.Window.Title == "Minimal");
		CHECK(defaults.Window.Width == 1280);
		CHECK(defaults.Rendering.Quality == "Medium");
		CHECK(defaults.Physics.FixedRate == 60);
		CHECK(defaults.Audio.SampleRate == 48000);
		CHECK(defaults.Scripting.SoftMemoryLimitMB == 512);
	}

	TEST_CASE("Project: the manifest's rendering preset is the enum a renderer takes")
	{
		// 12-Export.md section 12.4 copies the project's `Settings.Rendering` verbatim into
		// `game.json`, and `GameLayer` builds its SceneRenderer with `Preset()` -- so the
		// name the project's Project Settings panel picked is the preset the packed game
		// draws with, and this is the one place a string becomes an enum.
		GameRenderingSettings settings;
		CHECK_MESSAGE(settings.Preset() == FrameQuality::Medium, "the section's default");

		settings.Quality = "Low";
		CHECK_MESSAGE(settings.Preset() == FrameQuality::Low, "the first preset");
		settings.Quality = "High";
		CHECK_MESSAGE(settings.Preset() == FrameQuality::High, "the third");
		settings.Quality = "Ultra";
		CHECK_MESSAGE(settings.Preset() == FrameQuality::Ultra, "and the last");

		// The loader refuses a name that is not one of the four above, so this only happens
		// to a manifest built by hand -- which still gets a preset in range rather than a
		// cast of an unknown string.
		settings.Quality = "Cinematic";
		CHECK_MESSAGE(settings.Preset() == FrameQuality::Medium, "a name no preset carries is the default");
		settings.Quality.clear();
		CHECK_MESSAGE(settings.Preset() == FrameQuality::Medium, "and so is none at all");
	}

	TEST_CASE("Project: the game manifest refuses what it cannot use")
	{
		struct Case
		{
			std::string Key;
			std::string Replacement;
			std::string ExpectedFragment;
		};
		const std::vector<Case> cases = {
			{ "Format",                 "\"Scene\"",                               "'Format'"                           },
			{ "Version",                "2",									   "'Version'"                          },
			{ "Name",                   "\"\"",									"'Name'"                             },
			{ "Identifier",             "\"\"",									"'Identifier'"                       },
			{ "StartupScene",           "\"\"",                                    "'StartupScene'"                     },
			{ "BuildScenes",            "[]",									  "'BuildScenes'"                      },
			{ "Paks",                   "\"Basalt.pak\"",                          "'Paks'"                             },
			{ "Width",                  "100",									 "'Window.Width'"                     },
			{ "Height",                 "100000",								  "'Window.Height'"                    },
			{ "Resizable",              "\"yes\"",                                 "'Window.Resizable'"                 },
			{ "FixedRate",              "10",									  "'Physics.FixedRate'"                },
			{ "Gravity",                "[0, -9.81]",                              "'Physics.Gravity'"                  },
			{ "Layers",                 "[\"Default\"]",                           "'Physics.Layers'"                   },
			{ "Layers",                 "[\"Default\", \"Static\", \"bad name\"]", "'Physics.Layers'"                   },
			{ "WorkerThreads",          "0",									   "'Physics.WorkerThreads'"            },
			{ "Quality",                "\"Cinematic\"",                           "'Rendering.Quality'"                },
			{ "RenderScale",            "3.0",									 "'Rendering.RenderScale'"            },
			{ "MaxShadowedPointLights", "9",                                       "'Rendering.MaxShadowedPointLights'" },
			{ "SampleRate",             "8000",									"'Audio.SampleRate'"                 },
			{ "MasterVolume",           "2.0",									 "'Audio.MasterVolume'"               },
			{ "SoftMemoryLimitMB",      "8",                                       "'Scripting.SoftMemoryLimitMB'"      },
			{ "RuntimeTimeBudgetMs",    "5",                                       "'Scripting.RuntimeTimeBudgetMs'"    },
		};

		for (const Case& testCase : cases)
		{
			const std::string manifest = WithKeyReplaced(testCase.Key, testCase.Replacement);
			CAPTURE(testCase.Key);
			const Result<GameManifest> parsed = ParseGameManifest(manifest, "game.json");
			// A manifest the reader cannot use is a fatal startup error for the
			// game, so it must never be silently repaired.
			CHECK_MESSAGE(parsed.IsError(), "a manifest the runtime cannot use was accepted");
			if (parsed.IsError())
			{
				const std::string detail = parsed.GetError().Message;
				CHECK_MESSAGE(detail.find(testCase.ExpectedFragment) != std::string::npos, detail);
			}
		}
	}
}
