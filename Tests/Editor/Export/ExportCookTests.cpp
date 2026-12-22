// 04-AssetSystem.md section 4.6.3's promise, tested the way it will be relied on:
// two exports of the same project produce the same bytes, so a pak can be hashed,
// cached and diffed.
//
// The rule is what makes the derived-data cache and the CI check of a shipped pak
// possible at all, and it is a property of the *inputs* as much as of the writer:
// a blob whose bytes depend on map iteration order or on a timestamp would pass
// every other test here and fail this one.

#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/FileSystem/PakArchive.h"
#include "Basalt/Project/GameManifest.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Export/Exporter.h"
#include "Editor/Export/GameManifest.h"
#include "Editor/Project/Project.h"

#include <doctest.h>

#include <algorithm>
#include <format>
#include <string>

using namespace Basalt;
using namespace Basalt::Editor;
using Basalt::Testing::HeadlessEditorFixture;

namespace
{
	std::string HashOf(const std::filesystem::path& path)
	{
		const Result<uint64_t> hash = FileSystem::HashFile(path);
		if (!hash.IsOk()) return {};
		return std::format("{:016x}", hash.GetValue());
	}

	std::vector<std::string> ListingOf(const std::filesystem::path& directory)
	{
		std::vector<std::string> names;
		for (const auto& entry : std::filesystem::directory_iterator(directory))
			if (entry.is_regular_file()) names.push_back(FileSystem::ToUtf8(entry.path().filename()));
		std::sort(names.begin(), names.end());
		return names;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Export: pak is byte identical across runs")
	{
		HeadlessEditorFixture fixture;
		Testing::EditorFixtureOptions options;
		options.Template = Testing::EditorTemplate::FeatureTest;
		fixture.Start(options);
		REQUIRE(fixture.IsRunning());

		// Two runs of the pipeline's cooking half, into two directories, in one
		// editor: the same asset manager, the same importers and the same device
		// produced both, so anything that differs differs because the exporter
		// asked for it in a different order.
		const std::filesystem::path firstDirectory = fixture.GetProjectDirectory() / "Cooked-1";
		const std::filesystem::path secondDirectory = fixture.GetProjectDirectory() / "Cooked-2";

		Exporter exporter{ fixture.GetEditorLayer().GetContext(), fixture.GetEditorLayer() };
		const Result<Exporter::CookedPaks> first = exporter.CookPaks(firstDirectory);
		const std::string firstFailure = first.IsOk() ? std::string{} : first.GetError().Message;
		CAPTURE(firstFailure);
		REQUIRE_MESSAGE(first.IsOk(), "the first export failed");
		CHECK(first.GetValue().AssetCount > 0);

		Exporter again{ fixture.GetEditorLayer().GetContext(), fixture.GetEditorLayer() };
		const Result<Exporter::CookedPaks> second = again.CookPaks(secondDirectory);
		REQUIRE_MESSAGE(second.IsOk(), "the second export failed");

		// A comparison of two empty hashes is not a comparison, so both paks have
		// to exist and be non-empty before either hash means anything.
		const std::filesystem::path gamePak = first.GetValue().GamePakPath;
		const std::filesystem::path enginePakPath = first.GetValue().EnginePakPath;
		REQUIRE_MESSAGE(std::filesystem::exists(gamePak), "the game pak was not written");
		REQUIRE_MESSAGE(std::filesystem::exists(enginePakPath), "Basalt.pak was not written");
		REQUIRE_MESSAGE(std::filesystem::file_size(enginePakPath) > 0, "Basalt.pak is empty");

		const std::string sizes = std::format(
			"game pak {} bytes, Basalt.pak {} bytes", std::filesystem::file_size(gamePak), std::filesystem::file_size(enginePakPath));
		CAPTURE(sizes);

		const std::string firstGame = HashOf(gamePak);
		const std::string firstEngine = HashOf(enginePakPath);
		CHECK_MESSAGE(!firstGame.empty(), "the game pak could not be hashed");
		CHECK_MESSAGE(!firstEngine.empty(), "Basalt.pak could not be hashed");
		CHECK(firstGame == HashOf(second.GetValue().GamePakPath));
		CHECK(firstEngine == HashOf(second.GetValue().EnginePakPath));
		CHECK(first.GetValue().GamePakSize == second.GetValue().GamePakSize);
		CHECK(first.GetValue().EnginePakSize == second.GetValue().EnginePakSize);

		// The pak is the game's: it is named after the project, and Basalt.pak
		// sits beside it (12-Export.md section 12.3.1).
		const std::vector<std::string> listing = ListingOf(firstDirectory);
		CHECK(std::find(listing.begin(), listing.end(), "FeatureTest.pak") != listing.end());
		CHECK(std::find(listing.begin(), listing.end(), "Basalt.pak") != listing.end());

		// A scene the project never loads through a literal is still packed,
		// because the build scenes are rule 1 of section 4.6.1.
		bool packedScene = false;
		for (const PackedAsset& entry : first.GetValue().Set)
			if (entry.Type == AssetType::Scene && entry.Path == "Scenes/Secondary.scene") packedScene = true;
		CHECK(packedScene);

		// Built-ins are not packed: the runtime creates them in code (section
		// 4.6.1), and a duplicate would only make the pak bigger.
		for (const PackedAsset& entry : first.GetValue().Set)
			CHECK(!entry.Path.starts_with("engine://"));

		// Basalt.pak is read through the `engine://` mount at start-up, and a
		// mount looks a path up with the scheme stripped, so a raw entry that
		// keeps its scheme is one the runtime can never find.
		const Result<Ref<PakArchive>> opened = PakArchive::Open(enginePakPath);
		const std::string openFailure = opened.IsOk() ? std::string{} : opened.GetError().Message;
		CAPTURE(openFailure);
		REQUIRE_MESSAGE(opened.IsOk(), openFailure);
		const Ref<PakArchive>& enginePak = opened.GetValue();
		CHECK(enginePak->FindRawFile("Shaders/ForwardLit_ForwardPS.spirv") != nullptr);
		// The built-in font is baked at start-up from the engine's own source.
		CHECK(enginePak->FindRawFile("Resources/Fonts/Inter-Regular.ttf") != nullptr);
		// The file-backed built-ins are cooked entries, not sources.
		CHECK(enginePak->FindAssetByPath("engine://Fonts/DefaultFont") != nullptr);
		for (const PakEntryInfo& entry : enginePak->GetEntries())
		{
			if (entry.Type != 0) continue;
			CHECK_MESSAGE(!std::string(entry.Path).starts_with("engine://"), entry.Path.c_str());
		}
	}

	TEST_CASE("Export: the game manifest describes the project")
	{
		// The identifier is a slug of the project, not of the file: a project
		// named "Tetris!" from "DefaultCompany" is `com.defaultcompany.tetris`.
		CHECK(DefaultBundleIdentifier("DefaultCompany", "Tetris!") == "com.defaultcompany.tetris");
		CHECK(DefaultBundleIdentifier("", "A b-C") == "com.abc");

		HeadlessEditorFixture fixture;
		Testing::EditorFixtureOptions options;
		options.Template = Testing::EditorTemplate::FeatureTest;
		fixture.Start(options);
		REQUIRE(fixture.IsRunning());

		Project* project = fixture.GetEditorLayer().GetContext().GetActiveProject();
		REQUIRE(project != nullptr);
		const std::filesystem::path directory = fixture.GetProjectDirectory() / "Cooked";

		Exporter exporter{ fixture.GetEditorLayer().GetContext(), fixture.GetEditorLayer() };
		const Result<Exporter::CookedPaks> cooked = exporter.CookPaks(directory);
		const std::string failure = cooked.IsOk() ? std::string{} : cooked.GetError().Message;
		CAPTURE(failure);
		REQUIRE_MESSAGE(cooked.IsOk(), "the export failed");

		const Result<Json::Document> manifest = Json::ParseFile(directory / "game.json");
		REQUIRE_MESSAGE(manifest.IsOk(), "game.json was not written");
		const Json::Document& document = manifest.GetValue();

		CHECK(document["Format"] == "GameManifest");
		CHECK(document["Version"] == 1);
		CHECK(document["Name"] == "FeatureTest");
		CHECK(document["Identifier"] == DefaultBundleIdentifier(project->GetFile().Company, "FeatureTest"));
		CHECK(document["PakFormatVersion"] == 1);
		CHECK(document["EngineVersion"] == EngineVersionString);

		// Mount order: the engine pak first, so a game pak entry can override one
		// of its built-ins (12-Export.md section 12.4, the `Paks` row).
		Json::Document expectedPaks = Json::Document::array();
		expectedPaks.push_back("Basalt.pak");
		expectedPaks.push_back("FeatureTest.pak");
		CHECK(document["Paks"] == expectedPaks);

		// Assets-relative, so the manifest reads the same inside and outside a pak.
		CHECK(document["StartupScene"] == "Scenes/AllFeatures.scene");
		bool secondary = false;
		for (const auto& entry : document["BuildScenes"])
			if (entry.get<std::string>() == "Scenes/Secondary.scene") secondary = true;
		CHECK(secondary);

		CHECK(document.contains("SmokeTestSeed"));

		// A section the project never touched keeps the documented default, and a
		// section it did touch keeps its own value (12-Export.md section 12.4).
		CHECK(document["Window"]["Title"] == "FeatureTest");
		CHECK(document["Window"]["Width"] == 1280);
		CHECK(document["Rendering"]["Quality"] == "Medium");
		CHECK(document["Rendering"]["MaxShadowedPointLights"] == 4);
		// A section the project did set is copied verbatim over the defaults.
		const Json::Document& projectSettings = project->GetFile().Settings;
		if (projectSettings.contains("Rendering") && projectSettings["Rendering"].contains("Quality"))
			CHECK(document["Rendering"]["Quality"] == projectSettings["Rendering"]["Quality"]);

		// The editor's own settings do not travel: the runtime has no tests to run.
		CHECK(!document.contains("Test"));
		CHECK(!document.contains("Export"));

		// What the exporter writes is what the runtime reads: the manifest goes
		// back through 12-Export.md section 12.4's validator unchanged, which is
		// the only check that the two halves agree on a real project.
		const Result<GameManifest> readBack = LoadGameManifest(directory / "game.json");
		const std::string rejection = readBack.IsOk() ? std::string{} : readBack.GetError().Message;
		CAPTURE(rejection);
		REQUIRE_MESSAGE(readBack.IsOk(), "the runtime refused the manifest the exporter wrote");
		const GameManifest& runtimeView = readBack.GetValue();
		CHECK(runtimeView.Name == "FeatureTest");
		CHECK(runtimeView.StartupScene == "Scenes/AllFeatures.scene");
		CHECK(runtimeView.Paks.size() == 2);
		CHECK(runtimeView.Paks[0] == "Basalt.pak");
		CHECK(runtimeView.Window.Title == "FeatureTest");
		CHECK(runtimeView.BuildScenes.size() == project->GetFile().BuildScenes.size());
	}
}
