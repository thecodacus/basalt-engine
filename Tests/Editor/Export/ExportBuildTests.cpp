// 12-Export.md section 12.2's pipeline end to end, on the project every other
// feature test uses and on every game in Tests/Projects/Samples: a real cook, a
// real package and a real run of the packaged game, which is the only check that
// the pieces fit together.
//
// This is the [Slow] row of 13-Testing.md's export table. It needs the runtime
// executable the test binaries are built beside, which is why it links that
// executable into a runtime directory of the editor's own version rather than
// depending on a preset somebody built by hand.

#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Common/ExportTestHelpers.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Export/Exporter.h"

#include <doctest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace Basalt;
using namespace Basalt::Editor;

// Its own suite, and not "Editor": doctest's CMake helper turns a suite name into a
// CTest label, and 13-Testing.md lists this row as [Slow] -- a real cook and a real
// 300-frame run of the packaged game, which is twenty seconds no editor test needs to
// pay on every run.
TEST_SUITE("Slow")
{
	TEST_CASE("Export: feature test smoke test passes")
	{
		Basalt::Testing::HeadlessEditorFixture fixture;
		Testing::EditorFixtureOptions options;
		options.Template = Testing::EditorTemplate::FeatureTest;
		fixture.Start(options);
		REQUIRE(fixture.IsRunning());

		const std::filesystem::path runtime = fixture.GetTempDirectory() / "runtime";
		if (!Testing::StageRuntime(runtime))
		{
			// Without the executable there is nothing to package a game into, and
			// E010 is the honest answer rather than a green test.
			FAIL_CHECK("could not stage BasaltRuntime into " << FileSystem::ToUtf8(runtime));
		}
		Testing::WriteRuntimeManifest(runtime);

		const std::filesystem::path output = fixture.GetTempDirectory() / "Build";

		ExportOptions buildOptions;
		buildOptions.OutputDirectory = output;
		buildOptions.RuntimeDirectory = runtime;
		buildOptions.SmokeTestFrames = 300;
		// The FeatureTest project validates with warnings only (W002 and friends);
		// an E-code here would stop the pipeline before anything is written.
		ExportResult result;
		std::string failure;
		REQUIRE_MESSAGE(Testing::RunExport(fixture.GetEditorLayer(), buildOptions, result, failure), failure);

		CHECK(result.PackagePath == output / FileSystem::FromUtf8("FeatureTest"));
		CHECK_MESSAGE(std::filesystem::exists(result.ExecutablePath), "the package has no executable");
		CHECK_MESSAGE(
			std::filesystem::exists(result.PackagePath / FileSystem::FromUtf8("FeatureTest.pak")), "the game pak did not make it in");
		CHECK_MESSAGE(
			std::filesystem::exists(result.PackagePath / FileSystem::FromUtf8("Basalt.pak")), "the engine pak did not make it in");
		CHECK(result.GamePakSize > 0);
		CHECK(result.EnginePakSize > 0);
		CHECK(result.AssetCount > 0);
		// Section 12.6: the run happened, the game ran 300 frames and answered 0.
		CHECK(result.SmokeTest.Ran);
		CHECK_MESSAGE(result.SmokeTest.Passed, result.SmokeTest.Summary);
		CHECK(result.SmokeTest.ExitCode == 0);
		CHECK(result.SmokeTest.Frames == 300);
		CHECK_MESSAGE(!result.SmokeTest.LogTail.empty(), "the run left no log tail to read back");

		// Section 12.2's staging: nothing of it survives a finished export.
		bool stagingLeft = false;
		for (const auto& entry : std::filesystem::directory_iterator(output))
			if (FileSystem::ToUtf8(entry.path().filename()).starts_with(".staging-")) stagingLeft = true;
		CHECK_FALSE_MESSAGE(stagingLeft, "a staging directory survived the export");
	}

	// 13-Testing.md's row for the sample games: every project a player or an agent
	// can copy has to survive the whole pipeline, not only the engine's own
	// feature project. A sample that stops exporting is a sample nobody can learn
	// from, and the only thing that says so is a real export of a real run.
	TEST_CASE("Export: sample games smoke test passes")
	{
		const std::filesystem::path samples = FileSystem::FromUtf8(BS_TEST_DATA_DIR).parent_path() / "Projects" / "Samples";
		REQUIRE_MESSAGE(std::filesystem::exists(samples), "there is no Samples directory at " << FileSystem::ToUtf8(samples));

		std::vector<std::string> names;
		for (const auto& entry : std::filesystem::directory_iterator(samples))
			if (entry.is_directory()) names.push_back(FileSystem::ToUtf8(entry.path().filename()));
		std::sort(names.begin(), names.end());
		// An empty Samples directory would make this case pass without exporting
		// anything, which is the failure mode this row exists to prevent.
		REQUIRE_FALSE_MESSAGE(names.empty(), "no sample games to export");

		for (const std::string& name : names)
		{
			CAPTURE(name);
			Basalt::Testing::HeadlessEditorFixture fixture;
			Testing::EditorFixtureOptions options;
			options.Template = Testing::EditorTemplate::Sample;
			options.SampleName = name;
			fixture.Start(options);
			REQUIRE(fixture.IsRunning());

			const std::filesystem::path runtime = fixture.GetTempDirectory() / "runtime";
			if (!Testing::StageRuntime(runtime)) FAIL_CHECK("could not stage BasaltRuntime into " << FileSystem::ToUtf8(runtime));
			Testing::WriteRuntimeManifest(runtime);

			const std::filesystem::path output = fixture.GetTempDirectory() / "Build";
			ExportOptions buildOptions;
			buildOptions.OutputDirectory = output;
			buildOptions.RuntimeDirectory = runtime;
			// Section 12.6's default would be three hundred frames for a two-line
			// game as well; the sample is small, so a short run keeps the whole
			// table of samples inside a reasonable time and still exercises the
			// same code path.
			buildOptions.SmokeTestFrames = 120;

			ExportResult result;
			std::string failure;
			// One sample failing does not have to hide the others: the loop reports
			// and carries on, and the case still fails.
			const bool exported = Testing::RunExport(fixture.GetEditorLayer(), buildOptions, result, failure);
			CHECK_MESSAGE(exported, name << ": " << failure);
			if (!exported) continue;

			CHECK(result.PackagePath == output / FileSystem::FromUtf8(name));
			CHECK_MESSAGE(std::filesystem::exists(result.ExecutablePath), "the package has no executable");
			CHECK(result.AssetCount > 0);
			CHECK(result.SmokeTest.Ran);
			CHECK_MESSAGE(result.SmokeTest.Passed, result.SmokeTest.Summary);
			CHECK(result.SmokeTest.ExitCode == 0);
			CHECK(result.SmokeTest.Frames == 120);
		}
	}
}
