// 12-Export.md section 12.6's smoke test and section 12.2's step 9 signing command,
// driven against stand-in programs rather than against a real package.
//
// What these check is the part the export gets wrong silently: a verdict line that
// is read but misread, a game that hangs and is never killed, a signing command
// whose failure the exporter shrugs at. The runtime itself is exercised by the
// [Slow] package tests; here a `/bin/sh` script stands in for one, so the parsing,
// the exit codes and the deadline are tested without a GPU or a 30 MB engine pak.

#include "Basalt/FileSystem/FileSystem.h"
#include "Common/TestEnvironment.h"
#include "Editor/Export/PackageProcess.h"

#include <doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

using namespace Basalt;
using namespace Basalt::Editor;

namespace
{
#if !defined(_WIN32)
	// Writes an executable shell script into `directory` and answers with its path.
	// The script is what stands in for a packaged runtime.
	std::filesystem::path WriteScript(const std::filesystem::path& directory, const std::string& name, const std::string& body)
	{
		const std::filesystem::path path = directory / name;
		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		file << "#!/bin/sh\n" << body;
		file.close();
		std::error_code ignored;
		std::filesystem::permissions(path,
			std::filesystem::perms::owner_all | std::filesystem::perms::group_read | std::filesystem::perms::group_exec |
				std::filesystem::perms::others_read | std::filesystem::perms::others_exec,
			std::filesystem::perm_options::replace, ignored);
		return path;
	}

	std::string ReadFile(const std::filesystem::path& path)
	{
		const Result<std::string> text = FileSystem::ReadText(path);
		return text.IsOk() ? text.GetValue() : std::string{};
	}
#endif
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Export: the smoke test's deadline is the section's")
	{
		// max(60 s, frames x 0.2 s) -- section 12.6's rule, and arithmetic rather than
		// a process, so it runs on Windows too, where the tests below do not.
		CHECK(SmokeTestTimeout(0) == std::chrono::seconds{ 60 });
		CHECK(SmokeTestTimeout(300) == std::chrono::seconds{ 60 });
		CHECK(SmokeTestTimeout(301) == std::chrono::seconds{ 61 });
		CHECK(SmokeTestTimeout(1000) == std::chrono::seconds{ 200 });
	}

	// A shell script cannot stand in for a runtime on Windows, where CreateProcess
	// runs an executable and nothing else; the same checks run there against the
	// [Slow] package tests instead.
#if !defined(_WIN32)

	TEST_CASE("Export: a packaged game that runs clean passes its smoke test")
	{
		// Section 12.6's happy path: the runtime prints exactly one verdict line,
		// writes a log and exits 0.
		Basalt::Testing::TestEnvironment environment;
		const std::filesystem::path directory = environment.GetTempDirectory();

		std::string logBody;
		for (int line = 1; line <= 300; ++line)
			logBody += "line " + std::to_string(line) + "\n";
		const std::string body = "echo 'SMOKE TEST PASSED frames=300 seconds=1.25'\n"
								 "printf '" +
			logBody +
			"' > \"$6\"\n"
			"exit 0\n";
		const std::filesystem::path runtime = WriteScript(directory, "fake-runtime", body);
		const std::filesystem::path logFile = directory / "smoke.log";

		const Result<SmokeTestResult> ran = RunSmokeTest(runtime, logFile, 300);
		const std::string failure = ran.IsError() ? ran.GetError().Message : std::string{};
		REQUIRE_MESSAGE(ran.IsOk(), failure);

		const SmokeTestResult& result = ran.GetValue();
		CHECK(result.Ran);
		CHECK(result.Passed);
		CHECK(result.ExitCode == 0);
		CHECK(result.Frames == 300);
		CHECK(result.Summary == "SMOKE TEST PASSED frames=300 seconds=1.25");
		// The log tail is the last 200 of its 300 lines, oldest first.
		REQUIRE(result.LogTail.size() == 200);
		CHECK(result.LogTail.front() == "line 101");
		CHECK(result.LogTail.back() == "line 300");
	}

	TEST_CASE("Export: a smoke test that fails says why")
	{
		// Three ways a run fails: the runtime's own FAILED line, a crash that never
		// prints one, and a hang. Only the first has a message of its own.
		Basalt::Testing::TestEnvironment environment;
		const std::filesystem::path directory = environment.GetTempDirectory();

		SUBCASE("the runtime reports a failure")
		{
			const std::filesystem::path runtime = WriteScript(
				directory, "failing-runtime", "echo 'SMOKE TEST FAILED frames=120 errors=2 faulted=1 first=\"Script: x\"'\nexit 1\n");
			const Result<SmokeTestResult> ran = RunSmokeTest(runtime, directory / "smoke.log", 300);
			const std::string failure = ran.IsError() ? ran.GetError().Message : std::string{};
			REQUIRE_MESSAGE(ran.IsOk(), failure);

			CHECK(ran.GetValue().Ran);
			CHECK_FALSE(ran.GetValue().Passed);
			CHECK(ran.GetValue().ExitCode == 1);
			CHECK(ran.GetValue().Frames == 120);
			CHECK(ran.GetValue().Summary == "SMOKE TEST FAILED frames=120 errors=2 faulted=1 first=\"Script: x\"");
		}

		SUBCASE("the game crashes before it can answer")
		{
			const std::filesystem::path runtime = WriteScript(directory, "crashing-runtime", "kill -SEGV $$\n");
			const Result<SmokeTestResult> ran = RunSmokeTest(runtime, directory / "smoke.log", 300);
			const std::string failure = ran.IsError() ? ran.GetError().Message : std::string{};
			REQUIRE_MESSAGE(ran.IsOk(), failure);

			CHECK_FALSE(ran.GetValue().Passed);
			// 128 + SIGSEGV, which is what "the process did not exit normally" looks
			// like to a parent that is not the crash handler.
			CHECK(ran.GetValue().ExitCode == 139);
			// A run that wrote no log still answers, with an empty tail.
			CHECK(ran.GetValue().LogTail.empty());
			CHECK(ran.GetValue().Summary == "the runtime produced no smoke test result (exit 139)");
		}

		SUBCASE("a run that overruns its deadline is killed")
		{
			// The kill itself, with a deadline short enough for a test: the loop lives
			// in the shell, so killing the shell is enough. A runner that ignored the
			// deadline would hang here rather than fail.
			const std::filesystem::path runtime = WriteScript(directory, "hanging-runtime", "while :; do sleep 1; done\n");
			const auto started = std::chrono::steady_clock::now();
			const ProcessOutcome outcome = RunProcess(runtime, {}, directory / "hanging.log", std::chrono::seconds{ 1 });
			const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
			CHECK(outcome.Started);
			CHECK(outcome.TimedOut);
			CHECK_MESSAGE(elapsed < 10.0, "the runner waited longer than the deadline it was given");
		}
	}

	TEST_CASE("Export: a signing command runs against the staged package")
	{
		// Section 12.2's step 9. The command sees the absolute staging path as its
		// last argument, in the project's working directory.
		Basalt::Testing::TestEnvironment environment;
		const std::filesystem::path directory = environment.GetTempDirectory();
		const std::filesystem::path package = directory / ".staging-abcd1234" / "MyGame";
		std::filesystem::create_directories(package);

		CHECK(RunSigningCommand("", package, directory).IsOk());

		const std::filesystem::path recorder = WriteScript(directory, "sign.sh",
			"echo \"args=$*\" > \"$0.args\"\n"
			"echo \"cwd=$(pwd)\" >> \"$0.args\"\n");
		const Result<void> signing = RunSigningCommand("/bin/sh " + FileSystem::ToUtf8(recorder), package, directory);
		const std::string failure = signing.IsError() ? signing.GetError().Message : std::string{};
		CHECK_MESSAGE(signing.IsOk(), failure);
		// The recorder writes beside itself, which is the test's own directory.
		const std::string recorded = ReadFile(FileSystem::ToUtf8(recorder) + ".args");
		CHECK_MESSAGE(recorded.find(FileSystem::ToUtf8(std::filesystem::absolute(package))) != std::string::npos, recorded);

		// A command that fails names its exit code and its last line of output.
		const Result<void> failed = RunSigningCommand("echo boom >&2; exit 3", package, directory);
		CHECK(failed.IsError());
		CHECK(failed.GetError().Code == ErrorCode::IoError);
		CHECK(failed.GetError().Message == "Signing command failed (exit 3): boom");
	}

#endif
}
