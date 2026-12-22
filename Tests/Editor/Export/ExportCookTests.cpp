// 04-AssetSystem.md section 4.6.3's promise, tested the way it will be relied on:
// two exports of the same project produce the same bytes, so a pak can be hashed,
// cached and diffed.
//
// The rule is what makes the derived-data cache and the CI check of a shipped pak
// possible at all, and it is a property of the *inputs* as much as of the writer:
// a blob whose bytes depend on map iteration order or on a timestamp would pass
// every other test here and fail this one.

#include "Basalt/FileSystem/FileSystem.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Export/Exporter.h"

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
		const std::filesystem::path enginePak = first.GetValue().EnginePakPath;
		REQUIRE_MESSAGE(std::filesystem::exists(gamePak), "the game pak was not written");
		REQUIRE_MESSAGE(std::filesystem::exists(enginePak), "Basalt.pak was not written");
		REQUIRE_MESSAGE(std::filesystem::file_size(enginePak) > 0, "Basalt.pak is empty");

		const std::string sizes = std::format(
			"game pak {} bytes, Basalt.pak {} bytes", std::filesystem::file_size(gamePak), std::filesystem::file_size(enginePak));
		CAPTURE(sizes);

		const std::string firstGame = HashOf(gamePak);
		const std::string firstEngine = HashOf(enginePak);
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
	}
}
