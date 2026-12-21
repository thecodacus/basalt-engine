// The `test` RPC namespace, docs/design/11-AgentControl.md section 11.4.19, driven
// through a real headless editor.
//
// What is being tested is the agent's way into 09-Scripting.md section 9.8's script
// tests: the four authoring commands and `test.run` as a job. The batch underneath
// them has its own cases in Tests/Editor/Testing/ScriptTestBatchTests.cpp, so these
// stay on the wire -- what an agent gets back, and the two things the section makes
// promises about: the Busy rules while a run is in progress, and a job whose result
// says what passed.
//
// Like every other `Rpc:` case these carry no doctest suite, for the reason
// Tests/Editor/Rpc/EditorRpcTests.cpp records: the coverage gate of
// 13-Testing.md section 13.6.3 selects them by name.

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/Scene.h"
#include "Common/TestEnvironment.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Rpc/RpcError.h"
#include "Editor/Rpc/RpcProtocol.h"

#include <doctest.h>

#include <cstdint>
#include <string>

using namespace Basalt;
using Basalt::Testing::HeadlessEditorFixture;

namespace
{
	// Section 9.8.1's single-test shape, with a scene and a `Run` the batch can drive.
	std::string PassingTest(std::int64_t frames, std::string_view tags = {})
	{
		std::string source = "return {\n\tScene = \"Scenes/Main.scene\",\n\tTimeoutFrames = 3600,\n";
		if (!tags.empty()) source += std::string("\tTags = { \"") + std::string(tags) + "\" },\n";
		source += "\tRun = function()\n\t\tTest.WaitFrames(" + std::to_string(frames) + ")\n\t\tTest.Pass()\n\tend,\n}\n";
		return source;
	}

	// A project with one failing test and one passing test. `Alpha` fails and `Beta`
	// passes, so a run that stops at the first failure is distinguishable from one that
	// runs everything.
	void WriteTwoTests(HeadlessEditorFixture& fixture)
	{
		Json::Document write = Json::Document::object();
		write["Name"] = "Alpha";
		write["Source"] = "return { Scene = \"Scenes/Main.scene\", Run = function() Test.Fail(\"no\") end }";
		CHECK(fixture.Call("test.write", &write).Status == 200);
		write["Name"] = "Beta";
		write["Source"] = PassingTest(1);
		CHECK(fixture.Call("test.write", &write).Status == 200);
	}

	// `test.run`'s answer is a job id, and reading the job is what says whether it
	// finished. Ticking is done a frame at a time because the run advances one test
	// frame per editor frame, and a test that waits for a frame has to be given one.
	Json::Document RunToCompletion(HeadlessEditorFixture& fixture, const Json::Document& params, std::uint32_t maxFrames)
	{
		const Basalt::Testing::RpcConnection::Reply submitted = fixture.Call("test.run", &params);
		if (submitted.Status != 200) CAPTURE(submitted.Body);
		REQUIRE(submitted.Status == 200);
		// An error answer also arrives with status 200, so what is checked is that
		// there is a job to poll at all.
		if (!submitted.ResultJson().contains("JobID"))
		{
			CAPTURE(submitted.Body);
			FAIL("test.run answered without a job");
		}
		const std::string jobId = submitted.ResultJson().at("JobID").get<std::string>();

		Json::Document status = Json::Document::object();
		for (std::uint32_t frame = 0; frame < maxFrames; ++frame)
		{
			fixture.Tick(1);
			status = Json::Document::object();
			status["JobID"] = jobId;
			const Basalt::Testing::RpcConnection::Reply polled = fixture.Call("job.status", &status);
			if (polled.Status != 200) CAPTURE(polled.Body);
			if (polled.Status == 200)
			{
				const std::string state = polled.ResultJson().at("State").get<std::string>();
				if (state == "Failed" || state == "Cancelled")
				{
					CAPTURE(polled.Body);
					FAIL("the test run job failed");
				}
				if (state != "Running" && state != "Queued") return polled.ResultJson();
			}
		}
		FAIL("the test run job did not finish");
		return Json::Document::object();
	}
} // namespace

TEST_CASE("Rpc: test.list succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Section 11.4.19: an empty `Tests` directory is an empty list, not an error.
	const Basalt::Testing::RpcConnection::Reply empty = fixture.Call("test.list");
	REQUIRE(empty.Status == 200);
	CHECK(empty.ResultJson().at("Tests").size() == 0);

	Json::Document create = Json::Document::object();
	create["Name"] = "Zebra";
	const Basalt::Testing::RpcConnection::Reply created = fixture.Call("test.create", &create);
	REQUIRE(created.Status == 200);
	CHECK(created.ResultJson().at("Path").get<std::string>() == "Tests/Zebra.test.lua");

	// A file with `Tests = { ... }` contributes one entry per case, and an invalid file
	// is listed with no tags of its own.
	Json::Document write = Json::Document::object();
	write["Name"] = "Alpha";
	write["Source"] = "return { Scene = \"Scenes/Main.scene\", Tags = { \"Gameplay\" }, Tests = {\n"
					  "	B = function() Test.Pass() end,\n\tA = function() Test.Pass() end,\n} }\n";
	const Basalt::Testing::RpcConnection::Reply written = fixture.Call("test.write", &write);
	REQUIRE(written.Status == 200);
	CHECK(written.ResultJson().at("Ok").get<bool>());

	write["Name"] = "Broken";
	write["Source"] = "return { Scene = \"Scenes/Main.scene\", Run = ";
	const Basalt::Testing::RpcConnection::Reply broken = fixture.Call("test.write", &write);
	REQUIRE(broken.Status == 200);

	const Basalt::Testing::RpcConnection::Reply listed = fixture.Call("test.list");
	REQUIRE(listed.Status == 200);
	const Json::Document tests = listed.ResultJson().at("Tests");
	// Sorted by name: Alpha/A, Alpha/B, Broken, Zebra.
	REQUIRE(tests.size() == 4);
	CHECK(tests[0].at("Name").get<std::string>() == "Alpha/A");
	CHECK(tests[1].at("Name").get<std::string>() == "Alpha/B");
	CHECK(tests[2].at("Name").get<std::string>() == "Broken");
	CHECK(tests[3].at("Name").get<std::string>() == "Zebra");
	CHECK(tests[0].at("Path").get<std::string>() == "Tests/Alpha.test.lua");
	CHECK(tests[0].at("Tags").size() == 1);
	CHECK(tests[0].at("Tags")[0].get<std::string>() == "Gameplay");
	// Section 11.4.19: an invalid file is listed, with no tags and an Error to come.
	CHECK(tests[2].at("Tags").size() == 0);
}

TEST_CASE("Rpc: test.list rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// The command takes no parameters at all, so anything is one too many.
	Json::Document params = Json::Document::object();
	params["Filter"] = "*";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("test.list", &params);
	CHECK(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: test.create succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Name"] = "Movement";
	const Basalt::Testing::RpcConnection::Reply created = fixture.Call("test.create", &params);
	if (created.Status != 200) CAPTURE(created.Body);
	REQUIRE(created.Status == 200);
	CHECK(created.ResultJson().at("Name").get<std::string>() == "Movement");
	CHECK(created.ResultJson().at("Path").get<std::string>() == "Tests/Movement.test.lua");

	// Section 11.4.19's template: the startup scene's assets-relative path, the default
	// timeout, and a `Run` that waits a frame and passes.
	const std::string source = created.ResultJson().at("Source").get<std::string>();
	CHECK(source.find("Scene = \"Scenes/Main.scene\"") != std::string::npos);
	CHECK(source.find("TimeoutFrames = 3600") != std::string::npos);
	CHECK(source.find("Test.WaitFrames(1)") != std::string::npos);
	CHECK(source.find("Test.Pass()") != std::string::npos);

	// Creating it again is refused unless the caller said to overwrite.
	const Basalt::Testing::RpcConnection::Reply again = fixture.Call("test.create", &params);
	CHECK(again.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	params["Overwrite"] = true;
	CHECK(fixture.Call("test.create", &params).Status == 200);

	// `Scene` is an AssetRef: the project's own scene by name resolves to the same
	// place the startup scene did, and a scene that is not there is a ValidationFailed
	// that names the parameter.
	Json::Document named = Json::Document::object();
	named["Name"] = "Other";
	named["Scene"] = "Scenes/Main.scene";
	const Basalt::Testing::RpcConnection::Reply byPath = fixture.Call("test.create", &named);
	REQUIRE(byPath.Status == 200);
	CHECK(byPath.ResultJson().at("Source").get<std::string>().find("Scene = \"Scenes/Main.scene\"") != std::string::npos);
	named["Name"] = "Third";
	named["Scene"] = "Scenes/NotThere.scene";
	CHECK(fixture.Call("test.create", &named).ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
}

TEST_CASE("Rpc: test.create rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Section 11.4.19: `Name` matches `^[A-Za-z][A-Za-z0-9_]{0,63}$`, which is what
	// keeps the path it names inside the project.
	Json::Document badName = Json::Document::object();
	badName["Name"] = "1bad";
	CHECK(fixture.Call("test.create", &badName).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	badName["Name"] = "../escape";
	CHECK(fixture.Call("test.create", &badName).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	const Json::Document noName = Json::Document::object();
	CHECK(fixture.Call("test.create", &noName).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document unknown = Json::Document::object();
	unknown["Name"] = "Movement";
	unknown["Nope"] = true;
	CHECK(fixture.Call("test.create", &unknown).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: test.read succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document write = Json::Document::object();
	write["Name"] = "Movement";
	write["Source"] = PassingTest(3);
	REQUIRE(fixture.Call("test.write", &write).Status == 200);

	Json::Document params = Json::Document::object();
	params["Name"] = "Movement";
	const Basalt::Testing::RpcConnection::Reply read = fixture.Call("test.read", &params);
	if (read.Status != 200) CAPTURE(read.Body);
	REQUIRE(read.Status == 200);
	CHECK(read.ResultJson().at("Name").get<std::string>() == "Movement");
	CHECK(read.ResultJson().at("Path").get<std::string>() == "Tests/Movement.test.lua");
	// What was written, not what the editor thinks a test looks like.
	CHECK(read.ResultJson().at("Source").get<std::string>() == write.at("Source").get<std::string>());

	// Section 11.4.19: a test that is not there is a NotFound naming it.
	params["Name"] = "Absent";
	const Basalt::Testing::RpcConnection::Reply missing = fixture.Call("test.read", &params);
	CHECK(missing.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
	CHECK(missing.ErrorJson().at("data").at("What").get<std::string>() == "Test");
}

TEST_CASE("Rpc: test.read rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document badName = Json::Document::object();
	badName["Name"] = "not a name";
	CHECK(fixture.Call("test.read", &badName).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	const Json::Document noName = Json::Document::object();
	CHECK(fixture.Call("test.read", &noName).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: test.write succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Name"] = "LineClear";
	params["Source"] = PassingTest(1);
	const Basalt::Testing::RpcConnection::Reply written = fixture.Call("test.write", &params);
	if (written.Status != 200) CAPTURE(written.Body);
	REQUIRE(written.Status == 200);
	CHECK(written.ResultJson().at("Name").get<std::string>() == "LineClear");
	CHECK(written.ResultJson().at("Path").get<std::string>() == "Tests/LineClear.test.lua");
	CHECK(written.ResultJson().at("Ok").get<bool>());
	CHECK(written.ResultJson().at("Errors").size() == 0);

	// Section 11.4.19: the file is written first and validated after, so a test that
	// does not compile is on disk for its author to fix, and the answer says why. The
	// checker reports a line, so `Column` is 0.
	const std::string broken = "return { Scene = \"Scenes/Main.scene\", Run = function() Test.Pass(";
	params["Source"] = broken;
	const Basalt::Testing::RpcConnection::Reply failed = fixture.Call("test.write", &params);
	REQUIRE(failed.Status == 200);
	CHECK_FALSE(failed.ResultJson().at("Ok").get<bool>());
	const Json::Document errors = failed.ResultJson().at("Errors");
	CHECK(errors.size() >= 1);
	CHECK(errors[0].at("Message").get<std::string>().size() > 0);
	CHECK(errors[0].at("Column").get<std::int64_t>() == 0);

	Json::Document read = Json::Document::object();
	read["Name"] = "LineClear";
	const Basalt::Testing::RpcConnection::Reply reread = fixture.Call("test.read", &read);
	REQUIRE(reread.Status == 200);
	CHECK(reread.ResultJson().at("Source").get<std::string>() == broken);
}

TEST_CASE("Rpc: test.write rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document badName = Json::Document::object();
	badName["Name"] = "1bad";
	badName["Source"] = "return {}";
	CHECK(fixture.Call("test.write", &badName).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// `Source` is required.
	Json::Document noSource = Json::Document::object();
	noSource["Name"] = "Movement";
	CHECK(fixture.Call("test.write", &noSource).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document unknown = Json::Document::object();
	unknown["Name"] = "Movement";
	unknown["Source"] = "return {}";
	unknown["Nope"] = true;
	CHECK(fixture.Call("test.write", &unknown).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: test.run succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	WriteTwoTests(fixture);

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	REQUIRE_FALSE(context.IsPlaying());
	// Section 11.4.19: the editor state is unchanged afterwards, and 09-Scripting.md
	// section 9.8.2 step 1 runs each test on a scene of its own. The state that gives
	// that away is the selection, which opening a scene clears: a run that made the test's
	// scene the edit scene would take the selection with it. (Comparing the edit scene
	// pointer is not enough -- a fresh load of the same asset lands on the freed address
	// often enough to look unchanged, which is what Address Sanitizer caught.)
	Scene* const editScene = context.GetEditScene();
	REQUIRE_MESSAGE(editScene != nullptr, "an open project has an edit scene");
	const UUID selected = editScene->GetRootEntities().empty() ? UUID{} : editScene->GetRootEntities()[0];
	REQUIRE_MESSAGE(selected.IsValid(), "the template scene has an entity to select");
	context.GetSelection().Select(selected);
	CHECK(context.GetSelection().GetCount() == 1);

	const Json::Document status = RunToCompletion(fixture, Json::Document::object(), 400);
	CHECK(status.at("State").get<std::string>() == "Succeeded");
	CHECK(status.at("Kind").get<std::string>() == "TestRun");
	const Json::Document result = status.at("Result");
	CHECK(result.at("Passed").get<std::int64_t>() == 1);
	CHECK(result.at("Failed").get<std::int64_t>() == 1);
	CHECK(result.at("Errored").get<std::int64_t>() == 0);
	CHECK(result.at("JUnitPath").get<std::string>().size() > 0);
	// Nothing was asked to be counted, so there is no coverage answer.
	CHECK(result.at("Coverage").is_null());

	// The two tests, in the order the run reached them -- which is the directory's
	// order, not the alphabet's, so each is found by name rather than assumed.
	const Json::Document results = result.at("Results");
	REQUIRE(results.size() == 2);
	for (const Json::Document& test : results)
	{
		const std::string name = test.at("Name").get<std::string>();
		// doctest forbids `||` and `&&` inside a macro, so the two names are told apart
		// outside one, and a third name would fail the `else` branch's check.
		const bool isPassing = name == "Beta";
		if (isPassing)
		{
			CHECK(test.at("Status").get<std::string>() == "Passed");
			// A test that passed carries no log: the section's log is for the failures.
			CHECK(test.at("Log").size() == 0);
			CHECK(test.at("Message").is_null());
		}
		else
		{
			CHECK(name == "Alpha");
			CHECK(test.at("Status").get<std::string>() == "Failed");
			CHECK(test.at("Message").get<std::string>() == "no");
		}
	}

	// Section 9.8.2 step 6's report is on disk, and the editor is exactly as it was:
	// not playing, and the edit scene is still the one it opened.
	const std::filesystem::path report = fixture.GetProjectDirectory() / ".basalt" / "test-results" / "junit.xml";
	CHECK(std::filesystem::exists(report));
	CHECK_FALSE(context.IsPlaying());
	CHECK(context.GetRuntimeScene() == nullptr);
	CHECK(context.GetSelection().GetCount() == 1);
	CHECK(context.GetSelection().Contains(selected));
}

TEST_CASE("Rpc: test.run rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document unknown = Json::Document::object();
	unknown["Nope"] = true;
	CHECK(fixture.Call("test.run", &unknown).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document params = Json::Document::object();
	params["Filter"] = "*";
	CHECK(fixture.Call("test.run", &params).Status == 200);

	// With a test to match against, section 11.4.19's own example of a failure the run
	// cannot recover from: nothing matched, so there is no job to answer for.
	Json::Document write = Json::Document::object();
	write["Name"] = "Only";
	write["Source"] = PassingTest(1);
	REQUIRE(fixture.Call("test.write", &write).Status == 200);
	params["Filter"] = "Nope*";
	const Basalt::Testing::RpcConnection::Reply unmatched = fixture.Call("test.run", &params);
	CHECK(unmatched.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: test.run honours its filter and stops on failure")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// `Alpha` fails and `Beta` passes, so a run that stops at the first failure
	// reports `Alpha` and never reaches `Beta`.
	WriteTwoTests(fixture);

	Json::Document filtered = Json::Document::object();
	filtered["Filter"] = "Beta";
	const Json::Document status = RunToCompletion(fixture, filtered, 400);
	REQUIRE(status.at("State").get<std::string>() == "Succeeded");
	CHECK(status.at("Result").at("Results").size() == 1);
	CHECK(status.at("Result").at("Results")[0].at("Name").get<std::string>() == "Beta");

	// `StopOnFailure` ends the run at the first test that does not pass, and the tests
	// after it are neither run nor reported.
	filtered["Filter"] = "*";
	filtered["StopOnFailure"] = true;
	const Json::Document stopped = RunToCompletion(fixture, filtered, 400);
	REQUIRE(stopped.at("State").get<std::string>() == "Succeeded");
	CHECK(stopped.at("Result").at("Results").size() == 1);
	CHECK(stopped.at("Result").at("Results")[0].at("Name").get<std::string>() == "Alpha");
	CHECK(stopped.at("Result").at("Failed").get<std::int64_t>() == 1);
}

TEST_CASE("Rpc: a test run makes the mutating commands busy")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// A run of 100000 frames, because every request an agent sends is answered over
	// frames and a frame is a step of the run: a short test finishes while the agent is
	// still asking, and then nothing is busy. Section 11.4.19 promises the busy rules
	// for as long as the run is going, and cancelling it is how an agent ends one.
	Json::Document write = Json::Document::object();
	write["Name"] = "Long";
	write["Source"] = "return {\n\tScene = \"Scenes/Main.scene\",\n\tTimeoutFrames = 100000,\n"
					  "\tRun = function()\n\t\tTest.WaitFrames(100000)\n\t\tTest.Pass()\n\tend,\n}\n";
	CHECK(fixture.Call("test.write", &write).Status == 200);

	Json::Document params = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply submitted = fixture.Call("test.run", &params);
	REQUIRE(submitted.Status == 200);
	REQUIRE(submitted.ResultJson().contains("JobID"));
	const std::string jobId = submitted.ResultJson().at("JobID").get<std::string>();

	fixture.Tick(2);
	Json::Document create = Json::Document::object();
	create["Name"] = "WhileBusy";
	const Basalt::Testing::RpcConnection::Reply mutating = fixture.Call("entity.create", &create);
	if (mutating.Status != 200) CAPTURE(mutating.Body);
	CHECK(mutating.ErrorCode() == static_cast<int>(RpcErrorCode::Busy));
	const Basalt::Testing::RpcConnection::Reply playing = fixture.Call("play.start");
	if (playing.Status != 200) CAPTURE(playing.Body);
	CHECK(playing.ErrorCode() == static_cast<int>(RpcErrorCode::Busy));
	Json::Document press = Json::Document::object();
	press["Key"] = "Space";
	const Basalt::Testing::RpcConnection::Reply pressing = fixture.Call("input.key", &press);
	if (pressing.Status != 200) CAPTURE(pressing.Body);
	CHECK(pressing.ErrorCode() == static_cast<int>(RpcErrorCode::Busy));
	// A command that reads is not blocked: an agent has to be able to watch the run.
	CHECK(fixture.Call("test.list").Status == 200);

	// Section 11.6's cancel runs between steps: the run it stops has stopped, the
	// editor takes commands again, and the entity the run refused was never created.
	Json::Document cancel = Json::Document::object();
	cancel["JobID"] = jobId;
	REQUIRE(fixture.Call("job.cancel", &cancel).Status == 200);
	Json::Document poll = Json::Document::object();
	poll["JobID"] = jobId;
	Json::Document state = Json::Document::object();
	for (std::uint32_t frame = 0; frame < 600; ++frame)
	{
		fixture.Tick(1);
		poll["JobID"] = jobId;
		const Basalt::Testing::RpcConnection::Reply polled = fixture.Call("job.status", &poll);
		REQUIRE(polled.Status == 200);
		if (!polled.ResultJson().contains("JobID"))
		{
			CAPTURE(polled.Body);
			FAIL("the run's job is gone");
		}
		state = polled.ResultJson();
		if (state.at("State").get<std::string>() != "Running") break;
	}
	if (!state.contains("State")) CAPTURE(state.dump());
	CHECK(state.at("State").get<std::string>() == "Cancelled");
	CHECK(fixture.GetEditorLayer().GetContext().GetPlayState() == Basalt::Editor::PlayState::Edit);

	const Basalt::Testing::RpcConnection::Reply after = fixture.Call("entity.create", &create);
	if (after.Status != 200) CAPTURE(after.Body);
	CHECK(after.Status == 200);
	CHECK(fixture.GetEditorLayer().GetContext().GetEditScene()->FindEntityByName("WhileBusy").IsValid());
}
