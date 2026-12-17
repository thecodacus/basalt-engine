// The enforcing test of docs/design/13-Testing.md section 13.3.2 (Testing
// table): "Testing: expected log errors are enforced". It runs the two
// SelfTestProbe probes (SelfTestProbes.cpp) in a nested doctest run and checks
// that each fails with exactly the message of section 13.2.1. Compiled only
// when BS_TEST_SELF_TEST_PROBES is ON.
//
// The nested run is a child process rather than an in-process
// doctest::Context::run: doctest 2.5.3's FatalConditionHandler allocates and
// frees a single global alternate-signal stack, so a nested Context::run
// double-frees the outer stack on POSIX. Spawning the binary again (the same
// pattern as "Log: verify aborts in subprocess") keeps each doctest run in its
// own process.

#include "Basalt/Testing/SelfTestProbeMessages.h"
#include "Common/ChildProcess.h"
#include "Common/TestEnvironment.h"
#include "Common/TestUtils.h"

#include <doctest.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#ifndef BS_TEST_EXECUTABLE
#error "BasaltTests must be compiled with BS_TEST_EXECUTABLE"
#endif

TEST_SUITE("Unit")
{
	TEST_CASE("Testing: expected log errors are enforced")
	{
		const std::filesystem::path resultsDir = BS_TEST_RESULTS_DIR;
		std::error_code mkdirError;
		std::filesystem::create_directories(resultsDir, mkdirError);

		// The child's console output lands here. doctest's console reporter and
		// the engine's stdout sink both write to stdout; stderr is folded in too.
		const std::filesystem::path outputFile = resultsDir / "self-test-probe-output.txt";
		std::error_code removeError;
		std::filesystem::remove(outputFile, removeError);

		// --no-skip un-skips the probes, --no-breaks keeps a failure from
		// trapping, --no-colors strips ANSI escapes so the message checks below
		// are exact, --no-intro drops the banner.
		// NOTE (M1.10): the native narrow path conversion is banned until
		// FileSystem::ToUtf8 lands (14-CodeStyle.md 14.3.2); marker is below.
		int status = 0;
		const bool started = Basalt::Testing::RunChildProcess(BS_TEST_EXECUTABLE,
			{ "--test-suite=SelfTestProbe", "--no-skip", "--no-breaks", "--no-colors", "--no-intro" },
			outputFile.string(), // check-allow: string()
			status);

		// Both probes fail, so the nested run exits non-zero. The child having
		// run at all is required, or an empty output would look like a probe
		// that logged nothing.
		REQUIRE_MESSAGE(started, "the child never started: ", outputFile.string()); // check-allow: string()
		CHECK_MESSAGE(status != 0, "RunChildProcess status: ", status);

		const std::string output = Basalt::Testing::TestUtils::ReadTextFile(outputFile);

		// Probe 1 logged an error it never declared (13-Testing.md section
		// 13.2.1, check 1).
		const std::string unexpected = Basalt::Testing::FormatUnexpectedErrorMessage(
			Basalt::Testing::SelfTestProbes::Tag, Basalt::Testing::SelfTestProbes::UndeclaredMessage);
		CHECK_MESSAGE(output.find(unexpected) != std::string::npos, "child wrote ", output.size(), " bytes: [", output, "]");

		// Probe 2 declared 2 expected errors and logged 1 (check 2).
		const std::string mismatch = Basalt::Testing::FormatCountMismatchMessage(Basalt::Testing::SelfTestProbes::ExpectedCount,
			Basalt::Testing::SelfTestProbes::Tag, Basalt::Testing::SelfTestProbes::ExpectedPattern,
			Basalt::Testing::SelfTestProbes::LoggedCount);
		CHECK_MESSAGE(output.find(mismatch) != std::string::npos, "child wrote ", output.size(), " bytes: [", output, "]");
	}
}
