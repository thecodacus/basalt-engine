// The two steps of 12-Export.md section 12.2's pipeline that run somebody else's
// program: step 9's signing command and step 10's smoke test.
//
// Both are ordinary child processes with a deadline, and both can hang -- a signing
// command that waits for a keychain, a game that never finishes its first scene. So
// the runner here is the one thing they share: an executable with arguments, a
// working directory, a file its output lands in and a timeout after which it is
// killed. Nothing here parses a game's output; `RunSmokeTest` does that on top.
//
// The processes are started directly rather than through a shell, except where the
// specification asks for a shell (step 3's signing command line), so a path with a
// space in it needs no quoting of its own.

#pragma once

#include "Basalt/Core/Result.h"
#include "Editor/Export/Exporter.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	// One finished (or killed) child process.
	struct ProcessOutcome
	{
		// False when the process could not be started at all, which is a failure
		// rather than a run that went badly.
		bool Started = false;
		// The child's exit code. A signal-killed child reports 128 plus the signal,
		// which is what makes "the game crashed" readable here.
		int32_t ExitCode = 0;
		// True when the deadline passed and the process was killed.
		bool TimedOut = false;
		// Where stdout and stderr went. The caller owns the file and deletes it.
		std::filesystem::path OutputFile;
		// The seconds the process was allowed.
		std::chrono::seconds Timeout{ 0 };
	};

	// Runs `executable` with `arguments` and waits at most `timeout`. Standard output
	// and standard error are both written to `outputFile`, truncated first. An empty
	// `workingDirectory` leaves the working directory alone.
	//
	// The process is killed when the deadline passes; on POSIX the kill reaches the
	// process itself, so a shell started this way is killed but anything it started
	// is not. Nothing in the export does that.
	[[nodiscard]] ProcessOutcome RunProcess(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
		const std::filesystem::path& outputFile, std::chrono::seconds timeout, const std::filesystem::path& workingDirectory = {});

	// Section 12.2's step 9: the project's `Export.SigningCommand`, run through the
	// platform shell with the absolute staging path of the package as its last
	// argument, in the project root, for at most 600 seconds. Its output goes to the
	// editor log, which is the caller's job -- this only hands back the file.
	//
	// Fails with `IoError` and the section's message when the command timed out or
	// exited non-zero. An empty command is not an error: there is nothing to sign.
	[[nodiscard]] Result<void> RunSigningCommand(
		const std::string& commandLine, const std::filesystem::path& packagePath, const std::filesystem::path& workingDirectory);

	// Section 12.6: runs the packaged runtime
	//
	//     <executable> --headless --smoke-test <frames> --vk-validation --log-file <logFile>
	//
	// for at most `max(60 s, frames * 0.2 s)` and parses the one verdict line the
	// runtime prints. `logFile` is `<staging>/smoke.log`, whose last 200 lines become
	// `LogTail`; the caller deletes it before finalising.
	//
	// A timeout, a crash or a missing verdict line is a `Passed` false result, not an
	// error: section 12.2 wants the package finalised so it can be inspected, and the
	// reason belongs in `Summary`.
	[[nodiscard]] Result<SmokeTestResult> RunSmokeTest(
		const std::filesystem::path& executable, const std::filesystem::path& logFile, uint32_t frames);

	// Section 12.6's deadline for `frames` frames. Public because a test needs to
	// know how long a run it started is allowed to take.
	[[nodiscard]] std::chrono::seconds SmokeTestTimeout(uint32_t frames);
} // namespace Basalt::Editor
