// The editor's side of 09-Scripting.md section 9.8: discovering a project's script
// tests, running them through the editor's own play session, and writing the report
// section 13-Testing.md section 13.4.4 describes.
//
// The runner itself is tested against a bare engine in Tests/Basalt/Scripting. What
// only the editor can answer is asked here: which files a filter selects, what the
// four result lines look like, what the JUnit file holds, and whether a batch leaves
// the edit scene where it found it.

#include "Editor/Testing/ScriptTestBatch.h"

#include "Basalt/Core/Result.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/PlaySession.h"

#include <doctest.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace
{
	using namespace Basalt;
	using namespace Basalt::Editor;
	using Basalt::Scripting::ScriptTestFile;
	using Basalt::Scripting::ScriptTestResult;
	using Basalt::Testing::EditorFixtureOptions;
	using Basalt::Testing::HeadlessEditorFixture;

	ScriptTestFile MakeFile(const std::string& name, std::vector<std::string> tags = {})
	{
		ScriptTestFile file;
		file.Name = name;
		file.Path = "Tests/" + name + ".test.lua";
		file.Tags = std::move(tags);
		return file;
	}

	std::vector<ScriptTestFile> MakeFiles()
	{
		std::vector<ScriptTestFile> files;
		files.push_back(MakeFile("Alpha", { "Unit" }));
		files.push_back(MakeFile("AlphaExtra"));
		files.push_back(MakeFile("Slow", { "Integration" }));
		return files;
	}

	ScriptTestResult MakeResult(const std::string& name, ScriptTestResult::Outcome outcome, std::string message = {})
	{
		ScriptTestResult result;
		result.Name = name;
		result.Path = "Tests/" + name + ".test.lua";
		result.Status = outcome;
		result.Frames = 3;
		result.Message = std::move(message);
		return result;
	}

	// Writes a `Tests/<name>.test.lua` into the running editor's project. The tests
	// themselves are the section 9.8.1 shapes: one `Run` function, or a table of cases.
	void WriteTest(HeadlessEditorFixture& fixture, const std::string& name, const std::string& source)
	{
		const std::filesystem::path directory = fixture.GetProjectDirectory() / "Tests";
		std::filesystem::create_directories(directory);
		const std::filesystem::path path = directory / (name + ".test.lua");
		const Result<void> written = FileSystem::WriteText(path, source);
		REQUIRE_MESSAGE(written.IsOk(), ("could not write " + FileSystem::ToUtf8(path)).c_str());
	}

	std::string ReadFile(const std::filesystem::path& path)
	{
		const Result<std::string> text = FileSystem::ReadText(path);
		REQUIRE_MESSAGE(text.IsOk(), ("could not read " + FileSystem::ToUtf8(path)).c_str());
		return text.GetValue();
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: script test selection")
	{
		const std::vector<ScriptTestFile> files = MakeFiles();

		// Section 13.4.4's default selects everything.
		CHECK(SelectScriptTests(files, "*").size() == 3);
		CHECK(SelectScriptTests(files, "").size() == 3);

		// A glob over the test name, which is the file's stem.
		const std::vector<ScriptTestFile> alpha = SelectScriptTests(files, "Alpha*");
		CHECK(alpha.size() == 2);
		CHECK(alpha[0].Name == "Alpha");
		CHECK(alpha[1].Name == "AlphaExtra");
		CHECK(SelectScriptTests(files, "Slow").size() == 1);
		CHECK(SelectScriptTests(files, "Missing*").empty());

		// `tag:<Tag>` selects on the declaration of section 9.8.1.
		const std::vector<ScriptTestFile> unit = SelectScriptTests(files, "tag:Unit");
		CHECK(unit.size() == 1);
		CHECK(unit[0].Name == "Alpha");
		CHECK(SelectScriptTests(files, "tag:Integration")[0].Name == "Slow");
		CHECK(SelectScriptTests(files, "tag:Nothing").empty());

		// The selection never reorders what it found: a report is read in name order.
		const std::vector<ScriptTestFile> all = SelectScriptTests(files, "*");
		CHECK(std::is_sorted(all.begin(), all.end(), [](const ScriptTestFile& a, const ScriptTestFile& b) { return a.Name < b.Name; }));
	}

	TEST_CASE("Editor: script test result lines")
	{
		// Section 13.4.4's four lines. A test that ran and failed is FAIL, and one that
		// could not run at all -- a scene the project does not have, a file that does not
		// compile -- is ERROR with the script error under it.
		CHECK(FormatTestLine(MakeResult("Alpha", ScriptTestResult::Outcome::Passed)) == "PASS Alpha (3 frames, 0.000 s)");
		CHECK(FormatTestLine(MakeResult("Alpha", ScriptTestResult::Outcome::Failed, "no route to the goal")) ==
			"FAIL Alpha: no route to the goal (3 frames)");

		ScriptTestResult timedOut = MakeResult("Slow", ScriptTestResult::Outcome::Failed, "timed out after 3600 frames");
		timedOut.TimedOut = true;
		CHECK(FormatTestLine(timedOut) == "TIME Slow: timed out after 3600 frames (3 frames)");

		ScriptTestResult errored = MakeResult("Broken", ScriptTestResult::Outcome::Error, "chunk load failed");
		ScriptError error;
		error.Line = 4;
		error.Message = "unexpected symbol near ')'";
		errored.Errors.push_back(error);
		CHECK(FormatTestLine(errored) == "ERROR Broken\n  - Tests/Broken.test.lua:4: unexpected symbol near ')'");
	}

	TEST_CASE("Editor: script test JUnit report")
	{
		TestBatchSummary summary;
		summary.Results.push_back(MakeResult("Alpha", ScriptTestResult::Outcome::Passed));
		summary.Results.push_back(MakeResult("Beta", ScriptTestResult::Outcome::Failed, "1 & <2"));
		// A file that does not compile never ran, so it carries its reasons as script
		// errors and no message of its own.
		ScriptTestResult errored = MakeResult("Broken", ScriptTestResult::Outcome::Error);
		errored.Errors.push_back(ScriptError{ .Line = 1, .Message = "boom" });
		summary.Results.push_back(errored);

		// A report in a directory that does not exist yet: section 9.8.2 step 6's default
		// is two levels below the project, and the write is what creates them.
		const std::filesystem::path path = std::filesystem::temp_directory_path() / "basalt-script-tests" / "junit.xml";
		std::filesystem::remove_all(path.parent_path());

		const Result<void> written = WriteJUnitReport(path, summary);
		REQUIRE(written.IsOk());

		const std::string xml = ReadFile(path);
		CHECK(xml.find("<testsuite name=\"ScriptTests\"") != std::string::npos);
		CHECK(xml.find("tests=\"3\"") != std::string::npos);
		CHECK(xml.find("failures=\"1\"") != std::string::npos);
		CHECK(xml.find("errors=\"1\"") != std::string::npos);
		CHECK(xml.find("<testcase name=\"Alpha\"") != std::string::npos);
		CHECK(xml.find("classname=\"Tests/Beta.test.lua\"") != std::string::npos);
		CHECK(xml.find("frames=\"3\"") != std::string::npos);
		CHECK(xml.find("<failure message=\"1 &amp; &lt;2\"") != std::string::npos);
		CHECK(xml.find("<error message=\"boom\"") != std::string::npos);
		CHECK(xml.find("source=\"Tests/Broken.test.lua:1\"") != std::string::npos);

		// A batch where everything passed still writes a report: CI reads the file, not
		// the console.
		TestBatchSummary clean;
		clean.Results.push_back(MakeResult("Alpha", ScriptTestResult::Outcome::Passed));
		const std::filesystem::path cleanPath = path.parent_path() / "clean.xml";
		REQUIRE(WriteJUnitReport(cleanPath, clean).IsOk());
		const std::string cleanXml = ReadFile(cleanPath);
		CHECK(cleanXml.find("failures=\"0\"") != std::string::npos);
		CHECK(cleanXml.find("<failure") == std::string::npos);

		std::filesystem::remove_all(path.parent_path());
	}

	TEST_CASE("Editor: script API coverage gate")
	{
		// Section 13.6.1's report and gate. The registry is the process-wide one of
		// section 9.5.1, which the editor can reach without a session: no VM has to exist
		// for the report to be readable, and counting is off here so nothing has been
		// counted yet.
		Scripting::ScriptApiRegistry& registry = Scripting::GetGlobalApiRegistry();
		registry.ResetCounts();
		registry.SetCoverageEnabled(false);

		const CoverageReport report = CollectCoverageReport();
		REQUIRE_MESSAGE(report.Total > 0, "the engine describes some API");
		CHECK(report.Covered == 0);
		CHECK(report.Missing.size() == report.Total);
		// The report is sorted, because a diff between two runs is how it is read.
		CHECK(std::is_sorted(report.Missing.begin(), report.Missing.end()));

		// "<id> (<kind>)": the report names what was not called, not a number.
		CHECK(report.Missing[0].find('(') != std::string::npos);

		const std::filesystem::path path = std::filesystem::temp_directory_path() / "basalt-coverage.json";
		std::filesystem::remove(path);
		const Result<void> written = WriteCoverageReport(path, report);
		REQUIRE(written.IsOk());
		const std::string json = ReadFile(path);
		CHECK(json.find("\"Format\": \"ScriptApiCoverage\"") != std::string::npos);
		CHECK(json.find("\"Total\": " + std::to_string(report.Total)) != std::string::npos);
		std::filesystem::remove(path);

		// The gate fails when anything is uncovered and passes when nothing is.
		CHECK(FormatCoverageGate(report).rfind("Script API coverage gate FAILED", 0) == 0);
		CoverageReport clean;
		clean.Total = 10;
		clean.Covered = 10;
		CHECK(FormatCoverageGate(clean).empty());
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: script test batch runs in the editor")
	{
		const EditorFixtureOptions options;
		Start(options);
		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		Scene* const editScene = context.GetEditScene();
		REQUIRE_MESSAGE(editScene != nullptr, "an open project has an edit scene");
		const uint32_t entitiesBefore = editScene->GetEntityCount();
		// Section 11.4.19: a test runs on a scene of its own, so the batch must not open
		// one as the edit scene. The selection is what gives that away -- opening a scene
		// clears it -- and it needs no second scene asset to be visible.
		REQUIRE_MESSAGE(!editScene->GetRootEntities().empty(), "the template scene has an entity");
		const UUID selected = editScene->GetRootEntities()[0];
		context.GetSelection().Select(selected);
		CHECK(context.GetSelection().GetCount() == 1);

		// Section 9.8.1's two file shapes, in the project the fixture copied.
		WriteTest(*this, "Passes", R"Lua(
return {
	Scene = "Scenes/Main.scene",
	Tags = { "Unit" },
	Run = function()
		Test.WaitFrames(2)
		Test.Pass()
	end,
}
)Lua");
		WriteTest(*this, "Fails", R"Lua(
return {
	Scene = "Scenes/Main.scene",
	Run = function()
		Test.Fail("no route to the goal")
	end,
}
)Lua");

		// Section 9.8.2: one fresh play session per test, and the report where
		// `--test-report` put it, in a directory the write creates.
		TestBatchOptions batch;
		batch.ReportPath = GetTempDirectory() / "Report" / "junit.xml";
		const Result<TestBatchSummary> summary = RunScriptTests(layer, batch);
		REQUIRE_MESSAGE(summary.IsOk(), (summary.IsOk() ? std::string("the batch ran") : summary.GetError().Message).c_str());
		CHECK(summary.GetValue().Total() == 2);
		CHECK(summary.GetValue().Passed() == 1);
		CHECK(summary.GetValue().Failed() == 1);
		CHECK(summary.GetValue().Errored() == 0);
		CHECK_FALSE(summary.GetValue().AllPassed());

		CHECK(summary.GetValue().Results[0].Name == "Fails");
		CHECK(summary.GetValue().Results[0].Status == ScriptTestResult::Outcome::Failed);
		CHECK(summary.GetValue().Results[0].Message == "no route to the goal");
		CHECK_MESSAGE(summary.GetValue().Results[0].Frames >= 1, "the test ran for at least a frame");
		CHECK(summary.GetValue().Results[1].Name == "Passes");
		CHECK(summary.GetValue().Results[1].Status == ScriptTestResult::Outcome::Passed);
		CHECK_MESSAGE(summary.GetValue().Results[1].Frames >= 3, "the two frames it waited for were counted");
		CHECK(ReadFile(batch.ReportPath).find("<testcase name=\"Fails\"") != std::string::npos);

		// Section 10.5.1: a batch is not a play session the editor keeps. Stopping play
		// is what puts the edit scene back, and that is where the run ends.
		CHECK(context.GetPlayState() == PlayState::Edit);
		CHECK(context.GetRuntimeScene() == nullptr);
		CHECK(context.GetActiveScene() == editScene);
		CHECK(editScene->GetEntityCount() == entitiesBefore);
		CHECK(context.GetSelection().GetCount() == 1);
		CHECK(context.GetSelection().Contains(selected));
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: script test batch refuses an empty or unmatched selection")
	{
		const EditorFixtureOptions options;
		Start(options);
		EditorLayer& layer = GetEditorLayer();

		// A project with a Tests directory but no test files is not a passing run.
		std::filesystem::create_directories(GetProjectDirectory() / "Tests");
		TestBatchOptions batch;
		const Result<TestBatchSummary> empty = RunScriptTests(layer, batch);
		CHECK_FALSE(empty.IsOk());
		CHECK(empty.GetError().Code == ErrorCode::NotFound);

		WriteTest(*this, "Passes", R"Lua(
return { Scene = "Scenes/Main.scene", Run = function() Test.Pass() end }
)Lua");

		// A filter that matched nothing is a mistake in the filter, and section 9.8's
		// exit code says so rather than reporting a clean run.
		batch.Filter = "Typo*";
		const Result<TestBatchSummary> unmatched = RunScriptTests(layer, batch);
		CHECK_FALSE(unmatched.IsOk());
		CHECK(unmatched.GetError().Code == ErrorCode::ValidationFailed);
		CHECK(unmatched.GetError().Message.find("Typo*") != std::string::npos);

		// The filter that selects the file runs it.
		batch.Filter = "Passes";
		const Result<TestBatchSummary> selected = RunScriptTests(layer, batch);
		REQUIRE_MESSAGE(selected.IsOk(), (selected.IsOk() ? std::string("the batch ran") : selected.GetError().Message).c_str());
		CHECK(selected.GetValue().Total() == 1);
		CHECK(selected.GetValue().AllPassed());
	}
}
