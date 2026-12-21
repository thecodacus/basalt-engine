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

	// The tests of `files` the filter keeps, in the order `files` gives them. A filter
	// of `*` keeps everything; anything else is either `tag:<Tag>`, which keeps the
	// files carrying that tag, or a glob over test names in which `*` is any run of
	// characters and `?` is one.
	[[nodiscard]] std::vector<Scripting::ScriptTestFile> SelectScriptTests(
		std::vector<Scripting::ScriptTestFile> files, std::string_view filter);

	// 13-Testing.md section 13.4.4's line for one result: `PASS`, `FAIL`, `TIME` for a
	// test that used its frames, and `ERROR` for a file that never ran.
	[[nodiscard]] std::string FormatTestLine(const Scripting::ScriptTestResult& result);

	// Runs the selection in the open project. The caller owns the frame the run happens
	// in: this drives the sessions itself and leaves the editor exactly as it found it,
	// so a windowed `--run-tests` shows the edit scene when it is over.
	//
	// An error means the run could not happen -- no project, no test files, no test
	// matching the filter, or a scene the project does not have. A test that fails is
	// not an error: it is a result, and `Summary::AllPassed` says so.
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
