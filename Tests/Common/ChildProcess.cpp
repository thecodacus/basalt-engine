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

#include <vector>

namespace Basalt::Testing
{
#ifdef _WIN32
	// Quotes an argument only when it needs it, so the child's own argument
	// parsing sees the same words it would have seen without a shell.
	static std::string QuoteArgument(const std::string& argument)
	{
		if (argument.find_first_of(" \t") == std::string::npos) return argument;
		return "\"" + argument + "\"";
	}

	int RunChildProcess(const std::string& executable, const std::vector<std::string>& arguments, const std::string& outputFile)
	{
		std::string commandLine = "\"" + executable + "\"";
		for (const std::string& argument : arguments)
			commandLine += " " + QuoteArgument(argument);

		// CREATE_ALWAYS truncates, so a previous run's output can never be read
		// back as this one's.
		const HANDLE output =
			::CreateFileA(outputFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (output == INVALID_HANDLE_VALUE) return -1;

		STARTUPINFOA startup{};
		// MSVC: SIZE_T to DWORD (C4267 under /W4 /WX).
		startup.cb = static_cast<DWORD>(sizeof(startup));
		startup.dwFlags = STARTF_USESTDHANDLES;
		startup.hStdOutput = output;
		startup.hStdError = output;

		PROCESS_INFORMATION process{};
		// The executable is named explicitly instead of being left to the first
		// token of the command line, so the loader resolves its path the way the
		// parent already did.
		const BOOL started =
			::CreateProcessA(executable.c_str(), commandLine.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &process);

		int exitCode = -1;
		if (started != FALSE)
		{
			::WaitForSingleObject(process.hProcess, INFINITE);
			DWORD code = 0;
			if (::GetExitCodeProcess(process.hProcess, &code) != FALSE) exitCode = static_cast<int>(code);
			::CloseHandle(process.hProcess);
			::CloseHandle(process.hThread);
		}
		::CloseHandle(output);
		return exitCode;
	}
#else
	int RunChildProcess(const std::string& executable, const std::vector<std::string>& arguments, const std::string& outputFile)
	{
		const int output = ::open(outputFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (output < 0) return -1;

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
		if (::waitpid(pid, &status, 0) < 0) return -1;
		if (WIFEXITED(status)) return WEXITSTATUS(status);
		return 128 + WTERMSIG(status);
	}
#endif
} // namespace Basalt::Testing
