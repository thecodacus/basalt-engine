// The `export.build` half of docs/design/11-AgentControl.md section 11.4.20, driven
// through a real headless editor: the command answers a job id, and `job.wait` on it
// answers the section's `ExportResult`.
//
// The run asks for no smoke test frames, so the packaged game is never started and a
// stand-in runtime binary is enough -- this case is about the command's contract, and
// 12-Export.md section 12.6's rules are checked where the run itself is checked.
//
// These cases are in no doctest suite, as every case the `Rpc:*` coverage gate of
// 13-Testing.md section 13.6.3 selects is: 13.3 records why, and the gate runs them.

#include "Basalt/Core/UUID.h"
#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Common/TestEnvironment.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/Rpc/RpcError.h"

#include <doctest.h>

#include <filesystem>
#include <format>
#include <fstream>
#include <string>

using namespace Basalt;
using Basalt::Testing::HeadlessEditorFixture;

TEST_CASE("Rpc: export.build exports the project as a job")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	const std::filesystem::path output = fixture.GetProjectDirectory() / "Exported";
	const std::filesystem::path runtime = fixture.GetProjectDirectory() / "RuntimeDir";
	std::filesystem::create_directories(runtime);
	{
		std::ofstream binary(runtime / "BasaltRuntime");
		binary << "#!/bin/sh\nexit 0\n";
		std::ofstream manifest(runtime / "runtime.json");
		manifest << std::format("{{ \"EngineVersion\": \"{}\" }}\n", EngineVersionString);
	}

	Json::Document params = Json::Document::object();
	params["OutputDir"] = FileSystem::ToUtf8(output);
	params["RuntimeDirectory"] = FileSystem::ToUtf8(runtime);
	// No frames means no packaged game to run, so this stays a fast test.
	params["SmokeTestFrames"] = 0;

	const auto started = fixture.Call("export.build", &params);
	REQUIRE(started.Status == 200);
	const Json::Document begun = started.ResultJson();
	REQUIRE_MESSAGE(begun.contains("JobID"), "export.build did not answer a JobID");
	const std::string jobId = begun["JobID"].get<std::string>();
	CHECK_MESSAGE(UUID::FromString(jobId).IsOk(), "the JobID is not a UUID");

	// Section 11.4.20's error path. `Busy` needs two exports that overlap, and an
	// export of a template project finishes inside the frame after it starts, so what
	// is checked here is the refusal the schema gives: a parameter the section does not
	// define is refused before the handler runs.
	Json::Document invalid = Json::Document::object();
	invalid["SmokeTestFrames"] = 300;
	invalid["Platform"] = "Windows";
	const auto refused = fixture.Call("export.build", &invalid);
	CHECK(refused.Status == 200);
	CHECK_MESSAGE(refused.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed),
		"a parameter section 11.4.20 does not define was accepted");

	// `job.wait` ticks the editor, so the export runs to the end of its pipeline here.
	Json::Document waitParams = Json::Document::object();
	waitParams["JobID"] = jobId;
	waitParams["TimeoutMs"] = 120000;
	const auto waited2 = fixture.Call("job.wait", &waitParams);
	REQUIRE(waited2.Status == 200);
	const Json::Document status = waited2.ResultJson();
	CHECK(status["State"].get<std::string_view>() == "Succeeded");

	// Section 12.2's `ExportResult`, which is what the job's result carries.
	REQUIRE(status.contains("Result"));
	const Json::Document result = status["Result"];
	CHECK(result.contains("PackagePath"));
	CHECK(result.contains("ExecutablePath"));
	CHECK(result.contains("GamePakSize"));
	CHECK(result.contains("EnginePakSize"));
	CHECK(result.contains("AssetCount"));
	CHECK(result["SmokeTest"]["Ran"].get<bool>() == false);
	// The package really is on disk, and the staging directory is gone.
	CHECK(std::filesystem::exists(FileSystem::FromUtf8(result["PackagePath"].get<std::string>())));
	bool stagingLeft = false;
	for (const auto& entry : std::filesystem::directory_iterator(output))
		if (FileSystem::ToUtf8(entry.path().filename()).starts_with(".staging-")) stagingLeft = true;
	CHECK_FALSE_MESSAGE(stagingLeft, "a staging directory survived the export");
}
