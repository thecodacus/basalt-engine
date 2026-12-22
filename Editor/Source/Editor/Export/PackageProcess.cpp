#include "Editor/Export/PackageProcess.h"

#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"

#include <algorithm>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace Basalt::Editor
{
	namespace
	{
#ifdef _WIN32
		// Waits up to `milliseconds` for the process. Returns true when it ended in
		// time, and then `exitCode` carries how.
		bool WaitForExit(HANDLE handle, uint32_t milliseconds, int32_t& exitCode)
		{
			const DWORD waited = ::WaitForSingleObject(handle, milliseconds);
			if (waited != WAIT_OBJECT_0) return false;
			DWORD code = 0;
			if (::GetExitCodeProcess(handle, &code) == FALSE) return false;
			// A crashing child reports an NTSTATUS, which reads as a negative number in
			// an int. That is the exit code the caller wants; only "could not read it"
			// is a failure to report.
			exitCode = static_cast<int32_t>(code);
			return true;
		}

		// Quotes an argument only when it needs it, so the child's own argument parsing
		// sees the same words it would have seen without a shell.
		std::string QuoteArgument(const std::string& argument)
		{
			if (argument.find_first_of(" \t") == std::string::npos) return argument;
			return "\"" + argument + "\"";
		}
#else
		// The same, by polling: POSIX has no way to wait with a deadline and be told
		// which of the two happened, and a smoke test that hangs has to be told apart
		// from one that crashed.
		bool WaitForExit(pid_t process, int milliseconds, int32_t& exitCode)
		{
			int status = 0;
			while (milliseconds > 0)
			{
				const pid_t waited = ::waitpid(process, &status, WNOHANG);
				if (waited == process)
				{
					exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
					return true;
				}
				if (waited < 0) return false;
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
				milliseconds -= 10;
			}
			return false;
		}
#endif

		// The last `count` lines of a text file, without their endings. A file that is
		// not there answers empty: a run that never wrote a log still has to report.
		std::vector<std::string> TailLines(const std::filesystem::path& path, size_t count)
		{
			std::vector<std::string> lines;
			const Result<std::string> text = FileSystem::ReadText(path);
			if (text.IsError()) return lines;

			size_t start = 0;
			while (start <= text.GetValue().size())
			{
				const size_t end = text.GetValue().find('\n', start);
				std::string line = text.GetValue().substr(start, end == std::string::npos ? std::string::npos : end - start);
				if (!line.empty() && line.back() == '\r') line.pop_back();
				if (!line.empty()) lines.push_back(line);
				if (end == std::string::npos) break;
				start = end + 1;
			}
			if (lines.size() > count) lines.erase(lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(lines.size() - count));
			return lines;
		}

		// `frames=<n>` out of a verdict line, 0 when the line does not carry one.
		uint32_t ParseFrames(const std::string& line)
		{
			constexpr std::string_view prefix = "frames=";
			const size_t position = line.find(prefix);
			if (position == std::string::npos) return 0;
			uint32_t frames = 0;
			size_t index = position + prefix.size();
			while (index < line.size() && line[index] >= '0' && line[index] <= '9')
			{
				frames = frames * 10 + static_cast<uint32_t>(line[index] - '0');
				++index;
			}
			return frames;
		}
	} // namespace

	std::chrono::seconds SmokeTestTimeout(uint32_t frames)
	{
		// Section 12.6: max(60 s, frames x 0.2 s), in whole seconds.
		const int64_t milliseconds = std::max<int64_t>(60000, static_cast<int64_t>(frames) * 200);
		return std::chrono::seconds{ (milliseconds + 999) / 1000 };
	}

	ProcessOutcome RunProcess(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
		const std::filesystem::path& outputFile, std::chrono::seconds timeout, const std::filesystem::path& workingDirectory)
	{
		ProcessOutcome outcome;
		outcome.OutputFile = outputFile;
		outcome.Timeout = timeout;

#ifdef _WIN32
		std::string commandLine = "\"" + FileSystem::ToUtf8(executable) + "\"";
		for (const std::string& argument : arguments)
			commandLine += " " + QuoteArgument(argument);

		// The handle has to be inheritable, and CreateFileA only makes one when it
		// is given a SECURITY_ATTRIBUTES that says so: with nullptr the handle stays
		// private to this process and the child then writes to a handle value that
		// means nothing in its own process. The writes fail silently, so the child
		// looks like it ran and produced nothing.
		SECURITY_ATTRIBUTES security{};
		security.nLength = static_cast<DWORD>(sizeof(security));
		security.lpSecurityDescriptor = nullptr;
		security.bInheritHandle = TRUE;

		const HANDLE output = ::CreateFileA(FileSystem::ToUtf8(outputFile).c_str(), GENERIC_WRITE, FILE_SHARE_READ, &security,
			CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (output == INVALID_HANDLE_VALUE) return outcome;

		STARTUPINFOA startup{};
		startup.cb = static_cast<DWORD>(sizeof(startup));
		startup.dwFlags = STARTF_USESTDHANDLES;
		startup.hStdOutput = output;
		startup.hStdError = output;

		PROCESS_INFORMATION process{};
		// The arguments are in CreateProcessA's own order: the two security attributes
		// come before the inherit flag and the creation flags, and the current directory
		// is the eighth -- the environment is the seventh and stays NULL.
		const BOOL started = ::CreateProcessA(FileSystem::ToUtf8(executable).c_str(), commandLine.data(), nullptr, nullptr, TRUE, 0,
			nullptr, workingDirectory.empty() ? nullptr : FileSystem::ToUtf8(workingDirectory).c_str(), &startup, &process);
		::CloseHandle(output);
		if (started == FALSE) return outcome;
		::CloseHandle(process.hThread);

		outcome.Started = true;
		if (!WaitForExit(process.hProcess, static_cast<DWORD>(timeout.count() * 1000), outcome.ExitCode))
		{
			::TerminateProcess(process.hProcess, 1);
			::WaitForSingleObject(process.hProcess, INFINITE);
			outcome.TimedOut = true;
		}
		::CloseHandle(process.hProcess);
		return outcome;
#else
		const int descriptor = ::open(FileSystem::ToUtf8(outputFile).c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (descriptor < 0) return outcome;

		std::vector<std::string> owned;
		owned.reserve(arguments.size() + 1);
		owned.push_back(FileSystem::ToUtf8(executable));
		for (const std::string& argument : arguments)
			owned.push_back(argument);

		std::vector<char*> argv;
		argv.reserve(owned.size() + 1);
		for (std::string& argument : owned)
			argv.push_back(argument.data());
		argv.push_back(nullptr);

		const pid_t process = ::fork();
		if (process == 0)
		{
			// Only async-signal-safe calls between fork and exec: the editor has a
			// thread pool, and only the forking thread survives a fork.
			if (!workingDirectory.empty())
			{
				const std::string directory = FileSystem::ToUtf8(workingDirectory);
				if (::chdir(directory.c_str()) != 0) ::_exit(126);
			}
			::dup2(descriptor, STDOUT_FILENO);
			::dup2(descriptor, STDERR_FILENO);
			if (descriptor > STDERR_FILENO) ::close(descriptor);
			::execv(owned.front().c_str(), argv.data());
			// _exit, not exit: exit would flush the copy of the parent's stdio
			// buffers into the same file a second time.
			::_exit(127);
		}

		::close(descriptor);
		if (process < 0) return outcome;

		outcome.Started = true;
		if (!WaitForExit(process, static_cast<int>(timeout.count() * 1000), outcome.ExitCode))
		{
			::kill(process, SIGKILL);
			int status = 0;
			// Reap it, so a killed run leaves no zombie behind.
			while (::waitpid(process, &status, 0) < 0)
			{
			}
			outcome.TimedOut = true;
		}
		return outcome;
#endif
	}

	Result<void> RunSigningCommand(
		const std::string& commandLine, const std::filesystem::path& packagePath, const std::filesystem::path& workingDirectory)
	{
		if (commandLine.empty()) return {};

		// Section 12.2's step 9: the command, a space, then the absolute staging path
		// of the package in double quotes.
		const std::string full = commandLine + " \"" + FileSystem::ToUtf8(std::filesystem::absolute(packagePath)) + "\"";

#ifdef _WIN32
		const std::string executable{ "cmd.exe" };
		const std::vector<std::string> arguments{ "/c", full };
#else
		const std::string executable{ "/bin/sh" };
		const std::vector<std::string> arguments{ "-c", full };
#endif

		const std::filesystem::path outputFile = std::filesystem::temp_directory_path() /
			("basalt-signing-" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) + ".log");
		const ProcessOutcome outcome = RunProcess(executable, arguments, outputFile, std::chrono::seconds{ 600 }, workingDirectory);
		if (!outcome.Started) return Result<void>(MakeError(ErrorCode::IoError, "signing command could not be started: {}", commandLine));

		const Result<std::string> output = FileSystem::ReadText(outputFile);
		const std::string log = output.IsOk() ? output.GetValue() : std::string{};
		std::error_code ignored;
		std::filesystem::remove(outputFile, ignored);

		if (outcome.TimedOut) return Result<void>(MakeError(ErrorCode::IoError, "Signing command timed out after 600 s"));
		if (outcome.ExitCode != 0)
		{
			// The section's message names the last non-empty line of the output.
			std::string last;
			size_t position = log.size();
			while (position > 0)
			{
				const size_t newline = log.find_last_of('\n', position - 1);
				std::string line = log.substr(newline == std::string::npos ? 0 : newline + 1, position - newline - 1);
				if (!line.empty() && line.back() == '\r') line.pop_back();
				if (!line.empty())
				{
					last = line;
					break;
				}
				position = newline;
			}
			return Result<void>(MakeError(ErrorCode::IoError, "Signing command failed (exit {}): {}", outcome.ExitCode, last));
		}

		BS_CORE_INFO_TAG("Export", "signing command exited 0: {}", commandLine);
		return {};
	}

	Result<SmokeTestResult> RunSmokeTest(const std::filesystem::path& executable, const std::filesystem::path& logFile, uint32_t frames)
	{
		SmokeTestResult result;
		result.Ran = true;

		const std::filesystem::path outputFile = logFile.parent_path() / "smoke-stdout.log";
		const std::vector<std::string> arguments{ "--headless", "--smoke-test", std::to_string(frames), "--vk-validation", "--log-file",
			FileSystem::ToUtf8(logFile) };

		const ProcessOutcome outcome = RunProcess(executable, arguments, outputFile, SmokeTestTimeout(frames));
		if (!outcome.Started)
			return Result<SmokeTestResult>(
				MakeError(ErrorCode::IoError, "the smoke test could not be started: {}", FileSystem::ToUtf8(executable)));

		result.ExitCode = outcome.ExitCode;
		result.LogTail = TailLines(logFile, 200);

		// The verdict is the one line the runtime prints that starts with
		// "SMOKE TEST", whichever of the two forms it is.
		const Result<std::string> output = FileSystem::ReadText(outputFile);
		std::string verdict;
		if (output.IsOk())
		{
			const std::string& text = output.GetValue();
			size_t position = 0;
			while (position <= text.size())
			{
				const size_t end = text.find('\n', position);
				const std::string line = text.substr(position, end == std::string::npos ? std::string::npos : end - position);
				if (line.rfind("SMOKE TEST ", 0) == 0) verdict = line;
				if (end == std::string::npos) break;
				position = end + 1;
			}
		}
		std::error_code ignored;
		std::filesystem::remove(outputFile, ignored);

		if (!verdict.empty())
		{
			result.Summary = verdict;
			result.Frames = ParseFrames(verdict);
			// The runtime only prints PASSED when its own five rules held, and it
			// exits 0 then; a PASSED line with another exit code is not a pass.
			result.Passed = verdict.rfind("SMOKE TEST PASSED", 0) == 0 && outcome.ExitCode == 0;
			return result;
		}

		if (outcome.TimedOut)
			result.Summary = "timed out after " + std::to_string(outcome.Timeout.count()) + " s";
		else
			result.Summary = "the runtime produced no smoke test result (exit " + std::to_string(outcome.ExitCode) + ")";
		return result;
	}
} // namespace Basalt::Editor
