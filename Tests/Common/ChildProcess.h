// Runs the test executable as a child process. Used by the tests whose
// scenario would end the test process itself (13-Testing.md section
// 13.2.2, 'Log: verify aborts in subprocess' and friends).
//
// There is no shell in the middle. cmd.exe strips the first and the last
// quote of a command line that both starts and ends with one, which turns
// "<exe>" args 2> "file" into a single unrecognisable command name, and
// /bin/sh and cmd.exe disagree on redirection and quoting anyway.
#pragma once

#include <string>
#include <vector>

namespace Basalt::Testing
{
	// Runs `executable` with `arguments`, both stdout and stderr redirected to
	// `outputFile` (truncated, then written by the child), and waits for it.
	//
	// Returns the child's exit code, or 128 plus the signal number if it was
	// killed. -1 means the child never ran at all: the output file could not be
	// opened, or the process could not be created. A test that expects an
	// abnormal termination checks for a positive code, so the two cannot be
	// confused.
	//
	// The output file exists and is empty when this returns -1.
	int RunChildProcess(const std::string& executable, const std::vector<std::string>& arguments, const std::string& outputFile);
} // namespace Basalt::Testing
