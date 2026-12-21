// The script test batch of docs/design/09-Scripting.md section 9.8 seen from the
// editor: what 10-Editor.md section 10.1.4 calls `--run-tests` and
// 11-AgentControl.md section 11.4.19 calls `test.run`.
//
// The runner of Basalt/Scripting/ScriptTestRunner.h drives ONE test to a result in a
// session that is already begun. Everything around a run is the caller's, and this is
// that caller: it reads the project's `Tests` directory, applies the filter, loads
// each test's own scene, starts a play session with `TestMode` on and `Deterministic`
// as the file declares it, steps frames until the test is finished, takes the
// screenshots `Test.Screenshot` asked for, and turns the results into the four output
// lines of 13-Testing.md section 13.4.4 and the JUnit XML section 9.8.2 step 6 asks
// for.
//
// It is here rather than in the engine because every one of those is an editor thing:
// the play session is the editor's, the scene comes from the editor's asset manager
// and the picture comes from the editor's viewport.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Scripting/ScriptTestRunner.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	class EditorLayer;

	// What one batch run was asked for. Every field has the default 10-Editor.md
	// section 10.1.4 and 11-AgentControl.md section 11.4.19 give it.
	struct TestBatchOptions
	{
		// 13-Testing.md section 13.4.4's filter: a glob over test names, or `tag:<Tag>`
		// for the files that carry a tag.
		std::string Filter = "*";
		// Section 11.4.19's `StopOnFailure`: the run ends at the first test that does
		// not pass, and the tests after it are neither run nor reported.
		bool StopOnFailure = false;
		// Section 13.6.1's counting, on before any session is created.
		bool Coverage = false;
		// `--test-report`: where the JUnit XML goes. Empty writes no file, which is what
		// a caller that only wants the console lines asks for.
		std::filesystem::path ReportPath;
		// Where `Test.Screenshot`'s pictures are written. Empty means
		// `<Project>/.basalt/test-results/screenshots`.
		std::filesystem::path ScreenshotDirectory;
	};

	// One batch run, as the console and the report spell it.
	struct TestBatchSummary
	{
		// One entry per test that was run or that could not be, in run order.
		std::vector<Scripting::ScriptTestResult> Results;

		// Counted from the results rather than carried beside them: a report is only
		// right if the numbers a caller reads are the numbers in the results.
		[[nodiscard]] std::uint32_t Total() const { return static_cast<std::uint32_t>(Results.size()); }
		[[nodiscard]] std::uint32_t Passed() const { return Count(Scripting::ScriptTestResult::Outcome::Passed); }
		[[nodiscard]] std::uint32_t Failed() const { return Count(Scripting::ScriptTestResult::Outcome::Failed); }
		// A test file that broke section 9.8.1, so no session ran.
		[[nodiscard]] std::uint32_t Errored() const { return Count(Scripting::ScriptTestResult::Outcome::Error); }
		[[nodiscard]] bool AllPassed() const { return Failed() == 0 && Errored() == 0; }

	private:
		[[nodiscard]] std::uint32_t Count(Scripting::ScriptTestResult::Outcome outcome) const
		{
			std::uint32_t count = 0;
			for (const Scripting::ScriptTestResult& result : Results)
				if (result.Status == outcome) ++count;
			return count;
		}
	};

	// One selection, driven a frame at a time.
	//
	// A batch is a job in 11-AgentControl.md section 11.6's sense: it takes longer than
	// a frame, and section 11.4.19 says the play machinery is busy while it runs. So the
	// run is not a loop a caller sits inside. `Step` advances ONE frame of the test under
	// way, which is what lets `job.status` report progress and the editor keep drawing
	// between tests.
	//
	// The run owns the play session for as long as it goes: it opens each test's own
	// scene, starts a session Paused -- so the layer's own frame update does not step a
	// session the run is already stepping -- and stops the session before the next test,
	// which leaves the edit scene exactly as it was.
	class ScriptTestRun
	{
	public:
		explicit ScriptTestRun(EditorLayer& layer);
		ScriptTestRun(const ScriptTestRun&) = delete;
		ScriptTestRun& operator=(const ScriptTestRun&) = delete;

		// Reads the project's `Tests` directory and applies the filter. An error means
		// the run cannot happen at all: no project open, no test files, or nothing
		// matching the filter. A test that fails is not an error.
		Result<void> Begin(const TestBatchOptions& options);

		// Advances the run: one frame of the test under way, or the setup of the next
		// one. A test that cannot start -- a file that does not compile, a scene the
		// project does not have -- is answered without spending a frame, so one call
		// may answer several of those and still leave the run unfinished. Does nothing
		// once `IsFinished`.
		void Step();

		[[nodiscard]] bool IsFinished() const { return m_Finished; }
		// What has been answered so far. The report is written by `Finish`, not here.
		[[nodiscard]] const TestBatchSummary& GetSummary() const { return m_Summary; }
		// The test under way, for a job's `Phase`; the two counts are what its
		// progress is.
		[[nodiscard]] const std::string& CurrentTest() const { return m_CurrentTest; }
		[[nodiscard]] std::size_t SelectedCount() const { return m_SelectedCount; }
		[[nodiscard]] std::size_t DoneCount() const { return m_Done; }

		// Stops the run where it is: the session under way is stopped and the rest of the
		// selection is left alone. `job.cancel` asks for this -- what has already been
		// reported stands, and the tests that never ran are not reported.
		void Abort();

		// Writes the JUnit report the options asked for. A report that will not write
		// fails the run rather than passing quietly with the numbers nowhere to read
		// them, so this is the last thing a caller does.
		[[nodiscard]] Result<void> Finish();

	private:
		// Sets up the next test that can run, answering the ones that cannot. Returns
		// false when the selection is exhausted.
		bool StartNextTest();

		EditorLayer& m_Layer;
		TestBatchOptions m_Options;
		// The selected files and where the run has got to in them.
		std::vector<Scripting::ScriptTestFile> m_Files;
		std::size_t m_FileIndex = 0;
		std::size_t m_NameIndex = 0;
		std::size_t m_SelectedCount = 0;
		std::size_t m_Done = 0;
		// The test under way. Its runner lives as long as its session does.
		std::unique_ptr<Scripting::ScriptTestRunner> m_Runner;
		Scripting::ScriptTestResult m_Result;
		std::string m_CurrentTest;
		std::filesystem::path m_ScreenshotDirectory;
		bool m_Finished = false;
		TestBatchSummary m_Summary;
	};

	// The tests of `files` the filter keeps, in the order `files` gives them. A filter
	// of `*` keeps everything; anything else is either `tag:<Tag>`, which keeps the
	// files carrying that tag, or a glob over test names in which `*` is any run of
	// characters and `?` is one.
	[[nodiscard]] std::vector<Scripting::ScriptTestFile> SelectScriptTests(
		std::vector<Scripting::ScriptTestFile> files, std::string_view filter);

	// 13-Testing.md section 13.4.4's line for one result: `PASS`, `FAIL`, `TIME` for a
	// test that used its frames, and `ERROR` for a file that never ran.
	[[nodiscard]] std::string FormatTestLine(const Scripting::ScriptTestResult& result);

	// Runs the whole selection in the open project, one frame per test. For a caller that
	// has no frame loop to hand the run to -- a test, or a driver that only wants the
	// numbers. `ScriptTestRun` is the same run a caller can step itself.
	//
	// An error means the run could not happen, or the report could not be written. A test
	// that fails is not an error: it is a result, and `Summary::AllPassed` says so.
	[[nodiscard]] Result<TestBatchSummary> RunScriptTests(EditorLayer& layer, const TestBatchOptions& options);

	// Section 9.8.2 step 6's JUnit XML, with the per-test fields the section lists:
	// name, status, frames, duration, message, screenshots and log excerpt.
	[[nodiscard]] Result<void> WriteJUnitReport(const std::filesystem::path& path, const TestBatchSummary& summary);

	// Section 13.6.1's coverage report, and the gate message the section says it prints
	// when anything is uncovered. `Missing` is returned so a caller that only wants the
	// numbers -- `test.run`'s answer, for one -- does not have to read the file back.
	struct CoverageReport
	{
		std::uint64_t Total = 0;
		std::uint64_t Covered = 0;
		std::vector<std::string> Missing;
	};

	[[nodiscard]] CoverageReport CollectCoverageReport();
	[[nodiscard]] Result<void> WriteCoverageReport(const std::filesystem::path& path, const CoverageReport& report);
	// Section 13.6.1's gate message: the first line, then one line per missing entry.
	[[nodiscard]] std::string FormatCoverageGate(const CoverageReport& report);
} // namespace Basalt::Editor
