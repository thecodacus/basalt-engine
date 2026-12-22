// 12-Export.md section 12.2's pipeline end to end, on the project every other
// feature test uses: a real cook, a real package and a real run of the packaged
// game, which is the only check that the pieces fit together.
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

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <thread>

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
		// Section 12.1.1's `runtime.json`: the version check reads this, and only the
		// engine version out of it.
		{
			std::ofstream manifest(runtime / "runtime.json");
			manifest << std::format("{{ \"EngineVersion\": \"{}\", \"Platform\": \"{}\", \"Config\": \"Release\" }}\n", EngineVersionString,
				PlatformUtils::GetPlatformName());
		}

		const std::filesystem::path output = fixture.GetTempDirectory() / "Build";

		Exporter exporter{ fixture.GetEditorLayer().GetContext(), fixture.GetEditorLayer() };
		ExportOptions buildOptions;
		buildOptions.OutputDirectory = output;
		buildOptions.RuntimeDirectory = runtime;
		buildOptions.SmokeTestFrames = 300;
		// The FeatureTest project validates with warnings only (W002 and friends);
		// an E-code here would stop the pipeline before anything is written.
		const bool started = exporter.StartBuild(buildOptions);
		const std::string startFailure = started ? std::string{} : exporter.GetBuildFailure()->Message;
		REQUIRE_MESSAGE(started, startFailure);

		// The job's cadence: the editor calls the export step once a frame, and the
		// cook plus the 300-frame run take seconds, so this polls rather than spins.
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes{ 5 };
		while (exporter.IsBuilding() && std::chrono::steady_clock::now() < deadline)
		{
			exporter.TickBuild();
			std::this_thread::sleep_for(std::chrono::milliseconds{ 5 });
		}
		REQUIRE_FALSE_MESSAGE(exporter.IsBuilding(), "the export never finished");

		const Error* failure = exporter.GetBuildFailure();
		const std::string failureMessage = failure == nullptr ? std::string{} : failure->Message;
		CHECK_MESSAGE(failure == nullptr, failureMessage);

		const ExportResult& result = exporter.GetBuildResult();
		CHECK(result.PackagePath == output / FileSystem::FromUtf8("FeatureTest"));
		CHECK_MESSAGE(std::filesystem::exists(result.ExecutablePath), "the package has no executable");
		CHECK_MESSAGE(std::filesystem::exists(result.PackagePath / "FeatureTest.pak"), "the game pak did not make it in");
		CHECK_MESSAGE(std::filesystem::exists(result.PackagePath / "Basalt.pak"), "the engine pak did not make it in");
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
}
