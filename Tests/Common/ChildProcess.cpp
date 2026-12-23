#include "Common/ChildProcess.h"

#ifdef _WIN32
#include <windows.h>

#include <string>
#else
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <string>
#endif

#include <filesystem>
#include <vector>

namespace Basalt::Testing
{
	namespace
	{
		// The output file's parent is the caller's business, not the child's: a test
		// naming a folder per run should not fail because nothing has made it yet.
		// Nothing in a Unit-labelled suite creates `test-results` either -- the GPU
		// context does, and that suite does not run everywhere -- so on a clean tree
		// the redirect fails before the child is ever started.
		void EnsureParentDirectory(const std::string& outputFile)
		{
			const std::filesystem::path path{ outputFile };
			const std::filesystem::path parent = path.parent_path();
			// A caller that names a bare file in the working directory has no parent
			// to make, and create_directories("") throws "Invalid argument" rather
			// than doing nothing -- which two of the death-test cases do.
			if (parent.empty()) return;
			std::filesystem::create_directories(parent);
		}
	} // namespace

#ifdef _WIN32
	// Quotes an argument only when it needs it, so the child's own argument
	// parsing sees the same words it would have seen without a shell.
	static std::string QuoteArgument(const std::string& argument)
	{
		if (argument.find_first_of(" \t") == std::string::npos) return argument;
		return "\"" + argument + "\"";
	}

	bool RunChildProcess(
		const std::string& executable, const std::vector<std::string>& arguments, const std::string& outputFile, int& exitStatus)
	{
		std::string commandLine = "\"" + executable + "\"";
		for (const std::string& argument : arguments)
			commandLine += " " + QuoteArgument(argument);

		// CREATE_ALWAYS truncates, so a previous run's output can never be read
		// back as this one's.
		//
		// The handle has to be inheritable, and CreateFileA only makes one when
		// it is given a SECURITY_ATTRIBUTES that says so: with nullptr the
		// handle stays private to this process, CreateProcess copies the
		// STARTUPINFO fields into the child unchanged and without validation,
		// and the child then writes to a handle value that means nothing in its
		// own process. The writes fail silently, so the child looks like it ran
		// and produced nothing.
		SECURITY_ATTRIBUTES security{};
		security.nLength = static_cast<DWORD>(sizeof(security));
		security.lpSecurityDescriptor = nullptr;
		security.bInheritHandle = TRUE;

		EnsureParentDirectory(outputFile);
		const HANDLE output =
			::CreateFileA(outputFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &security, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (output == INVALID_HANDLE_VALUE) return false;

		STARTUPINFOA startup{};
		// MSVC: SIZE_T to DWORD (C4267 under /W4 /WX).
		startup.cb = static_cast<DWORD>(sizeof(startup));
		startup.dwFlags = STARTF_USESTDHANDLES;
		startup.hStdOutput = output;
		startup.hStdError = output;

		PROCESS_INFORMATION process{};
		// The executable is named explicitly instead of being left to the first
		// token of the command line, so the loader resolves its path the way the
		// parent already did. bInheritHandles stays TRUE: with
		// STARTF_USESTDHANDLES the redirected handles must be inheritable *and*
		// inherited for the child to receive them (STARTUPINFO documentation).
		const BOOL started =
			::CreateProcessA(executable.c_str(), commandLine.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &process);

		if (started == FALSE)
		{
			// A bare false leaves the caller able to say only "could not be run",
			// which sends whoever reads the failure to the wrong file. The reason
			// goes in the file the caller is already looking at.
			const DWORD reason = ::GetLastError();
			const std::string message = "CreateProcessA failed with " + std::to_string(reason) + " for " + executable + "\n";
			DWORD written = 0;
			::WriteFile(output, message.data(), static_cast<DWORD>(message.size()), &written, nullptr);
			::CloseHandle(output);
			return false;
		}

		::CloseHandle(process.hThread);
		::WaitForSingleObject(process.hProcess, INFINITE);
		DWORD code = 0;
		// A crashed child reports an NTSTATUS here, which is a large unsigned
		// value and reads as negative in an int. That is the status the tests
		// want; only "could not read it" is a failure to report.
		const bool reported = ::GetExitCodeProcess(process.hProcess, &code) != FALSE;
		::CloseHandle(process.hProcess);
		// The redirect handle has to go too. It is inheritable, so it is open in
		// the child as well, but the parent's copy alone keeps the file alive on
		// Windows: a file with an open handle cannot be removed, and the caller
		// cleans up afterwards.
		::CloseHandle(output);
		if (!reported) return false;

		exitStatus = static_cast<int>(code);
		return true;
	}
#else
	bool RunChildProcess(
		const std::string& executable, const std::vector<std::string>& arguments, const std::string& outputFile, int& exitStatus)
	{
		EnsureParentDirectory(outputFile);
		const int output = ::open(outputFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (output < 0) return false;

		std::vector<char*> argv;
		argv.reserve(arguments.size() + 2);
		argv.push_back(const_cast<char*>(executable.c_str()));
		for (const std::string& argument : arguments)
			argv.push_back(const_cast<char*>(argument.c_str()));
		argv.push_back(nullptr);

		const pid_t pid = ::fork();
		if (pid == 0)
		{
			// Only async-signal-safe calls between fork and exec.
			::dup2(output, STDOUT_FILENO);
			::dup2(output, STDERR_FILENO);
			if (output > STDERR_FILENO) ::close(output);
			::execv(executable.c_str(), argv.data());
			// _exit, not exit: exit would flush the copy of the parent's stdio
			// buffers into the same file a second time.
			::_exit(127);
		}

		::close(output);
		int status = 0;
		if (::waitpid(pid, &status, 0) < 0) return false;
		exitStatus = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
		return true;
	}
#endif
} // namespace Basalt::Testing
