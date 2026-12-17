// Runs the test executable as a child process. Used by the tests whose
// scenario would end the test process itself (13-Testing.md section 13.2.5,
// 'Log: verify aborts in subprocess' and friends). That section is the
// contract, including why there is no shell in the middle.
#pragma once

#include <string>
#include <vector>

namespace Basalt::Testing
{
	// Runs `executable` with `arguments`, both stdout and stderr redirected to
	// `outputFile` (truncated, then written by the child), and waits for it.
	//
	// Returns false when the child never ran: the output file could not be
	// opened, or the process could not be created. `exitStatus` is then left
	// untouched and `outputFile` exists and is empty.
	//
	// When it returns true, `exitStatus` is how the child terminated: its exit
	// code, or 128 plus the signal that killed it where signals exist. A test
	// that expects an abnormal termination checks that the status is non-zero,
	// never that it is positive: Windows reports a crash as an NTSTATUS in the
	// exit code, which reads as a negative number in an int, and an aborting
	// child is exactly what these tests ask for.
	bool RunChildProcess(
		const std::string& executable, const std::vector<std::string>& arguments, const std::string& outputFile, int& exitStatus);
} // namespace Basalt::Testing
