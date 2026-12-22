#include "Editor/Export/GameManifest.h"

#include "Basalt/Core/Assert.h"
#include "Basalt/FileSystem/PakArchive.h"
#include "Editor/Project/Project.h"

#include <cctype>

namespace Basalt
{
	namespace
	{
		// The documented defaults of 12-Export.md section 12.4, which are the
		// same as the ones of 10-Editor.md section 10.2.2.
		const char* kDefaultSettings = R"JSON({
			"Input": { "Actions": [] },
			"Physics": {
				"Gravity": [0, -9.81, 0],
				"FixedRate": 60,
				"MaxFixedStepsPerFrame": 5,
				"Layers": ["Default", "Static"],
				"Collisions": {},
				"MaxBodies": 65536,
				"MaxBodyPairs": 65536,
				"MaxContactConstraints": 10240,
				"TempAllocatorMB": 16,
				"WorkerThreads": -1
			},
			"Rendering": { "Quality": "Medium", "VSync": true, "RenderScale": 1.0, "MaxShadowedPointLights": 4 },
			"Audio": {
				"MasterVolume": 1.0,
				"MusicVolume": 1.0,
				"SFXVolume": 1.0,
				"SampleRate": 48000,
				"MaxOneShotVoices": 64,
				"MuteWhenUnfocused": true
			},
			"Scripting": {
				"SoftMemoryLimitMB": 512,
				"HardMemoryLimitMB": 1024,
				"EditorTimeBudgetMs": 2000,
				"RuntimeTimeBudgetMs": 10000
			}
		})JSON";

		// The sections the manifest copies; `Test` and `Export` are the
		// editor's and stay out of it (12-Export.md section 12.4).
		const char* kSectionNames[] = { "Window", "Input", "Physics", "Rendering", "Audio", "Scripting" };

		// Deep-copies `overrides` onto `base`. Objects merge, everything else
		// replaces, so an array the project rewrote never keeps elements of the
		// default behind it.
		void MergeOver(Json::Document& base, const Json::Document& overrides)
		{
			if (!overrides.is_object())
			{
				base = overrides;
				return;
			}
			if (!base.is_object()) base = Json::Document::object();
			for (const auto& [key, value] : overrides.items())
			{
				if (base.contains(key) && base[key].is_object() && value.is_object())
					MergeOver(base[key], value);
				else
					base[key] = value;
			}
		}

		// The `Settings.Window.Title` default is the project name, which is only
		// known here (12-Export.md section 12.4, the `Window` row).
		Json::Document DefaultWindow(std::string_view projectName)
		{
			Json::Document window = Json::Document::object();
			window["Title"] = std::string(projectName);
			window["Width"] = 1280;
			window["Height"] = 720;
			window["Fullscreen"] = false;
			window["Resizable"] = true;
			return window;
		}

		Json::Document AssetsRelativePath(const std::function<std::string(AssetHandle)>& scenePath, AssetHandle handle)
		{
			// The path of a build scene that no longer exists is the exporter's
			// problem to report (E003), not the manifest writer's to guess at.
			BS_CORE_ASSERT(scenePath != nullptr, "BuildGameManifest needs a scene path resolver");
			return Json::Document(scenePath(handle));
		}
	} // namespace

	std::string DefaultBundleIdentifier(std::string_view company, std::string_view name)
	{
		// One slug of the reverse-DNS identifier: lowercased, everything outside
		// [a-z0-9] dropped.
		const auto slug = [](std::string_view part)
		{
			std::string result;
			for (const char character : part)
			{
				const char lowered = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
				if ((lowered >= 'a' && lowered <= 'z') || (lowered >= '0' && lowered <= '9')) result.push_back(lowered);
			}
			return result;
		};
		const std::string companySlug = slug(company);
		const std::string nameSlug = slug(name);

		std::string identifier = "com";
		// A project with no company gets `com.<name>` rather than `com.. <name>`.
		if (!companySlug.empty()) identifier += "." + companySlug;
		if (!nameSlug.empty()) identifier += "." + nameSlug;
		return identifier;
	}

	Result<Json::Document> BuildGameManifest(
		const Editor::ProjectFile& file, const std::function<std::string(AssetHandle)>& scenePath, std::string_view engineVersion)
	{
		if (file.StartupScene == AssetHandle(0)) return MakeError(ErrorCode::ValidationFailed, "the project has no startup scene");
		if (file.BuildScenes.empty()) return MakeError(ErrorCode::ValidationFailed, "the project has no build scene");

		Json::Document document = Json::Document::object();
		document["Format"] = "GameManifest";
		document["Version"] = 1;
		document["Name"] = file.Name;
		document["Company"] = file.Company;
		document["GameVersion"] = file.GameVersion;
		document["Identifier"] = file.BundleIdentifier.empty() ? DefaultBundleIdentifier(file.Company, file.Name) : file.BundleIdentifier;
		document["EngineVersion"] = std::string(engineVersion);
		document["PakFormatVersion"] = PakFormatVersion;

		const uint64_t seed = ReadSettingsInteger(file, { "Test", "Seed" });
		document["SmokeTestSeed"] = seed == 0 ? 1 : seed;

		document["StartupScene"] = AssetsRelativePath(scenePath, file.StartupScene);

		Json::Document buildScenes = Json::Document::array();
		for (const AssetHandle handle : file.BuildScenes)
			buildScenes.push_back(AssetsRelativePath(scenePath, handle));
		document["BuildScenes"] = std::move(buildScenes);

		Json::Document paks = Json::Document::array();
		paks.push_back("Basalt.pak");
		paks.push_back(file.Name + ".pak");
		document["Paks"] = std::move(paks);

		// The sections follow the order of 12-Export.md section 12.4.
		const Result<Json::Document> defaults = Json::Parse(kDefaultSettings, "game manifest defaults");
		if (defaults.IsError()) return Result<Json::Document>(defaults.GetError());

		for (const char* name : kSectionNames)
		{
			const std::string section = name;
			Json::Document merged = section == "Window" ? DefaultWindow(file.Name) : defaults.GetValue()[section];
			if (file.Settings.contains(section)) MergeOver(merged, file.Settings[section]);
			document[section] = std::move(merged);
		}

		return document;
	}
} // namespace Basalt
