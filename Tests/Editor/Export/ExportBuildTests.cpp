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

namespace
{
	// A runtime directory holding the `BasaltRuntime` this build produced, which is
	// what section 12.1.1's search would have found had the dist or release preset
	// been built. A hard link where the file system allows one, so a 70 MB Debug
	// binary is not copied for every run.
	bool StageRuntime(const std::filesystem::path& runtimeDirectory)
	{
#ifdef _WIN32
		const std::filesystem::path source = PlatformUtils::GetExecutableDirectory() / FileSystem::FromUtf8("BasaltRuntime.exe");
#else
		const std::filesystem::path source = PlatformUtils::GetExecutableDirectory() / FileSystem::FromUtf8("BasaltRuntime");
#endif

		std::filesystem::create_directories(runtimeDirectory);
		const std::filesystem::path target = runtimeDirectory / source.filename();
		std::error_code error;
		std::filesystem::create_hard_link(source, target, error);
		if (!error) return true;
		error.clear();
		std::filesystem::create_symlink(source, target, error);
		if (!error) return true;
		error.clear();
		std::filesystem::copy_file(source, target, std::filesystem::copy_options::skip_existing, error);
		return !error;
	}

	// Runs one whole export and waits for it, which is what both cases in this
	// file need and what the editor's job does one step per frame. The cook and
	// the run of the packaged game take seconds, so this polls rather than spins.
	// The result is copied out: the Exporter dies when this returns.
	// Returns false with `failure` set when the pipeline refused to run.
	bool RunExport(EditorLayer& layer, const ExportOptions& options, ExportResult& result, std::string& failure)
	{
		Exporter exporter{ layer.GetContext(), layer };
		if (!exporter.StartBuild(options))
		{
			failure = exporter.GetBuildFailure()->Message;
			return false;
		}

		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes{ 5 };
		while (exporter.IsBuilding() && std::chrono::steady_clock::now() < deadline)
		{
			exporter.TickBuild();
			std::this_thread::sleep_for(std::chrono::milliseconds{ 5 });
		}
		if (exporter.IsBuilding())
		{
			failure = "the export never finished";
			return false;
		}

		if (const Error* buildFailure = exporter.GetBuildFailure())
		{
			failure = buildFailure->Message;
			return false;
		}
		result = exporter.GetBuildResult();
		return true;
	}

	// Section 12.1.1's `runtime.json`: the version check reads this, and only the
	// engine version out of it.
	void WriteRuntimeManifest(const std::filesystem::path& runtimeDirectory)
	{
		std::ofstream manifest(runtimeDirectory / "runtime.json");
		manifest << std::format("{{ \"EngineVersion\": \"{}\", \"Platform\": \"{}\", \"Config\": \"Release\" }}\n", EngineVersionString,
			PlatformUtils::GetPlatformName());
	}
} // namespace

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
		if (!StageRuntime(runtime))
		{
			// Without the executable there is nothing to package a game into, and
			// E010 is the honest answer rather than a green test.
			FAIL_CHECK("could not stage BasaltRuntime into " << FileSystem::ToUtf8(runtime));
		}
		WriteRuntimeManifest(runtime);

		const std::filesystem::path output = fixture.GetTempDirectory() / "Build";

		ExportOptions buildOptions;
		buildOptions.OutputDirectory = output;
		buildOptions.RuntimeDirectory = runtime;
		buildOptions.SmokeTestFrames = 300;
		// The FeatureTest project validates with warnings only (W002 and friends);
		// an E-code here would stop the pipeline before anything is written.
		ExportResult result;
		std::string failure;
		REQUIRE_MESSAGE(RunExport(fixture.GetEditorLayer(), buildOptions, result, failure), failure);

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
			if (!StageRuntime(runtime)) FAIL_CHECK("could not stage BasaltRuntime into " << FileSystem::ToUtf8(runtime));
			WriteRuntimeManifest(runtime);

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
			const bool exported = RunExport(fixture.GetEditorLayer(), buildOptions, result, failure);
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
