// 11-AgentControl.md section 11.5.5 and 11.5.2's `stop`, Tools/basaltctl/
// Source/EditorProcess.h.

#include "EditorProcess.h"

#if defined(_WIN32)
#include <windows.h>
#endif

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <thread>
#include <vector>

#if defined(_WIN32)
#else
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <system_error>

extern char** environ;
#endif

namespace Basaltctl
{
	namespace
	{
#if !defined(_WIN32)
		// `posix_spawn` wants `char*`, and the argument vectors it builds are the
		// caller's own strings, so the pointer is const-qualified away here and
		// nowhere else.
		char* Mutable(const std::string& text)
		{
			return const_cast<char*>(text.c_str());
		}
#endif

		std::chrono::milliseconds Milliseconds(const double seconds)
		{
			return std::chrono::milliseconds(static_cast<long long>(seconds * 1000.0));
		}

		// `strerror` is not thread safe and this is a program with threads in it; the
		// C++ categories carry the same messages and are.
		std::string SystemMessage(const int code)
		{
			return std::generic_category().message(code);
		}

#if defined(_WIN32)
		std::wstring ToWide(const std::string& text)
		{
			if (text.empty()) return {};
			const int length = ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
			if (length <= 0) return {};
			std::wstring wide(static_cast<size_t>(length), L'\0');
			::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), wide.data(), length);
			return wide;
		}

		// The executable's own path, which on Windows is already wide and must not go
		// through UTF-8 on the way (14-CodeStyle.md section 14.3.2).
		std::wstring ToWidePath(const std::filesystem::path& path)
		{
#if defined(_WIN32)
			return path.native();
#else
			return ToWide(ToPathString(path));
#endif
		}

		// A command line of the shape CreateProcess wants: every argument quoted, so
		// a path with a space in it is one argument.
		std::wstring BuildCommandLine(const std::vector<std::string>& arguments)
		{
			std::wstring commandLine;
			for (const std::string& argument : arguments)
			{
				if (!commandLine.empty()) commandLine += L' ';
				commandLine += L'"';
				commandLine += ToWide(argument);
				commandLine += L'"';
			}
			return commandLine;
		}
#endif
	} // namespace

	bool ProcessIsAlive(const std::int32_t pid)
	{
		if (pid <= 0) return false;
#if defined(_WIN32)
		// OpenProcess with QUERY_LIMITED_INFORMATION is enough to ask, and it does
		// not need the right to open the process.
		const HANDLE handle = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
		if (handle == nullptr) return false;
		::CloseHandle(handle);
		return true;
#elif defined(__linux__)
		// Signal 0 checks the process exists without signalling it -- and a zombie
		// passes it, because the process entry is still there until its parent reaps
		// it. An editor that has exited but not been reaped holds no port and answers
		// nothing, so treating it as alive is how a client ends up aiming at an
		// endpoint that is already gone.
		const std::string entry = "/proc/" + std::to_string(pid) + "/stat";
		std::ifstream stat(entry, std::ios::binary);
		if (!stat) return false;
		std::string line;
		if (!std::getline(stat, line)) return false;
		// "pid (comm) state ...": the state follows the command name, which may
		// itself contain spaces and parentheses, so the last ')' is the delimiter.
		const std::size_t closing = line.rfind(')');
		if (closing == std::string::npos || closing + 2 >= line.size()) return true;
		return line[closing + 2] != 'Z';
#else
		// Signal 0 checks the process exists without signalling it. EPERM means it
		// is there and belongs to somebody else.
		return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#endif
	}

	bool KillProcess(const std::int32_t pid, std::string& outReason)
	{
		if (pid <= 0)
		{
			outReason = "no process to terminate";
			return false;
		}
#if defined(_WIN32)
		const HANDLE handle = ::OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
		if (handle == nullptr)
		{
			outReason = "cannot open process " + std::to_string(pid);
			return false;
		}
		const BOOL terminated = ::TerminateProcess(handle, 1);
		::CloseHandle(handle);
		outReason = terminated ? std::string{} : "cannot terminate process " + std::to_string(pid);
		return terminated == TRUE;
#else
		if (::kill(static_cast<pid_t>(pid), SIGKILL) != 0)
		{
			outReason = "cannot terminate process " + std::to_string(pid) + ": " + SystemMessage(errno);
			return false;
		}
		return true;
#endif
	}

	std::string LogTail(const std::filesystem::path& path, int lines)
	{
		std::ifstream stream(path, std::ios::binary);
		if (!stream) return {};

		std::vector<std::string> all;
		std::string line;
		while (std::getline(stream, line))
			all.push_back(line);

		const std::size_t first = all.size() > static_cast<std::size_t>(lines) ? all.size() - static_cast<std::size_t>(lines) : 0;
		std::ostringstream text;
		for (std::size_t index = first; index < all.size(); ++index)
		{
			if (index > first) text << "\n";
			text << all[index];
		}
		return text.str();
	}

#if !defined(_WIN32)
	bool EditorProcess::Spawn(const SpawnDescription& description, std::string& outReason)
	{
		std::vector<std::string> arguments{ ToPathString(description.EditorPath) };
		if (!description.NewProject.empty())
		{
			arguments.emplace_back("--new-project");
			arguments.emplace_back(description.NewProject);
			arguments.emplace_back("--name");
			arguments.emplace_back(description.ProjectName);
		}
		else
		{
			arguments.emplace_back("--project");
			arguments.emplace_back(description.Project);
		}
		// Section 11.5.5 step 4 asks for `--rpc-port auto`; BasaltEditor's option
		// parser spells that `0`, which is what it means by picking one.
		arguments.emplace_back("--rpc-port");
		arguments.emplace_back("0");
		arguments.emplace_back("--rpc-info-file");
		arguments.emplace_back(ToPathString(description.InfoFilePath));
		if (description.Headless) arguments.emplace_back("--headless");

		std::vector<char*> argv;
		argv.reserve(arguments.size() + 1);
		for (const std::string& argument : arguments)
			argv.emplace_back(Mutable(argument));
		argv.emplace_back(nullptr);

		const int logFile = ::open(ToPathString(description.LogPath).c_str(), O_WRONLY | O_CREAT | O_APPEND, 00644);
		if (logFile < 0)
		{
			outReason = "cannot open the editor's log " + ToPathString(description.LogPath) + ": " + SystemMessage(errno);
			return false;
		}

		posix_spawn_file_actions_t actions;
		posix_spawn_file_actions_init(&actions);
		posix_spawn_file_actions_adddup2(&actions, logFile, STDOUT_FILENO);
		posix_spawn_file_actions_adddup2(&actions, logFile, STDERR_FILENO);
		posix_spawn_file_actions_addclose(&actions, logFile);

		pid_t spawned = -1;
		const int error = ::posix_spawn(&spawned, arguments.front().c_str(), &actions, nullptr, argv.data(), environ);
		posix_spawn_file_actions_destroy(&actions);
		::close(logFile);

		if (error != 0)
		{
			outReason = "cannot start the editor: " + SystemMessage(error);
			return false;
		}

		m_Pid = static_cast<int>(spawned);
		return true;
	}

	bool EditorProcess::IsAlive()
	{
		if (m_Pid <= 0) return false;
		if (!m_Reaped)
		{
			// A child nobody waited for stays a zombie, and a zombie answers signal
			// 0 as if it were alive. Reaping here is what turns "it died" into
			// "it died" instead of an endless wait for readiness.
			int status = 0;
			const pid_t reaped = ::waitpid(static_cast<pid_t>(m_Pid), &status, WNOHANG);
			if (reaped == m_Pid)
			{
				m_Reaped = true;
				m_ExitStatus = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
				return false;
			}
		}
		return ::kill(static_cast<pid_t>(m_Pid), 0) == 0 || errno == EPERM;
	}

	int EditorProcess::PollExitCode()
	{
		if (IsAlive()) return -1;
		return m_ExitStatus;
	}

	bool EditorProcess::WaitForExit(const std::chrono::milliseconds timeout)
	{
		const auto deadline = std::chrono::steady_clock::now() + timeout;
		while (std::chrono::steady_clock::now() < deadline)
		{
			if (!IsAlive()) return true;
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
		return !IsAlive();
	}

	void EditorProcess::Kill()
	{
		if (m_Pid <= 0) return;
		std::string reason;
		// Nothing to do about a child that cannot be signalled: `basaltctl` is
		// leaving either way, and the caller already knows it is gone from its side.
		[[maybe_unused]] const bool killed = KillProcess(m_Pid, reason);
		m_Pid = -1;
	}
#else
	struct EditorProcess::Impl
	{
		::HANDLE Process = nullptr;
		DWORD Pid = 0;
		DWORD ExitCode = 0;
		bool Reaped = false;
		~Impl()
		{
			if (Process != nullptr) ::CloseHandle(Process);
		}
	};

	EditorProcess::~EditorProcess()
	{
		delete m_Impl;
	}

	bool EditorProcess::Spawn(const SpawnDescription& description, std::string& outReason)
	{
		std::vector<std::string> arguments{ ToPathString(description.EditorPath) };
		if (!description.NewProject.empty())
		{
			arguments.emplace_back("--new-project");
			arguments.emplace_back(description.NewProject);
			arguments.emplace_back("--name");
			arguments.emplace_back(description.ProjectName);
		}
		else
		{
			arguments.emplace_back("--project");
			arguments.emplace_back(description.Project);
		}
		arguments.emplace_back("--rpc-port");
		arguments.emplace_back("0");
		arguments.emplace_back("--rpc-info-file");
		arguments.emplace_back(ToPathString(description.InfoFilePath));
		if (description.Headless) arguments.emplace_back("--headless");

		const std::wstring executable = ToWidePath(description.EditorPath);
		const std::wstring commandLine = BuildCommandLine(arguments);
		std::vector<wchar_t> mutableCommandLine(commandLine.begin(), commandLine.end());
		mutableCommandLine.push_back(L'\0');

		// The editor's console output goes to the same file section 11.5.5 names.
		// `DETACHED_PROCESS` is what "detached from the console" means here: the child
		// gets no console of its own and ours is not inherited.
		const std::wstring logPath = ToWide(ToPathString(description.LogPath));
		::HANDLE logFile =
			::CreateFileW(logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (logFile == INVALID_HANDLE_VALUE)
		{
			outReason = "cannot open the editor's log " + ToPathString(description.LogPath);
			return false;
		}
		::SetHandleInformation(logFile, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);

		// STARTUPINFOW by name for the same reason: without UNICODE the macro names
		// the ANSI structure, and CreateProcessW does not take it.
		STARTUPINFOW startup{};
		startup.cb = sizeof(startup);
		startup.hStdOutput = logFile;
		startup.hStdError = logFile;
		startup.dwFlags = STARTF_USESTDHANDLES;
		PROCESS_INFORMATION information{};

		// CreateProcessW by name: with UNICODE undefined the macro picks the ANSI
		// entry point, and both the path and the command line here are wide.
		const BOOL started = ::CreateProcessW(executable.c_str(), mutableCommandLine.data(), nullptr, nullptr, TRUE,
			DETACHED_PROCESS | CREATE_NO_WINDOW, nullptr, nullptr, &startup, &information);
		::CloseHandle(logFile);
		if (started == FALSE)
		{
			outReason = "cannot start the editor (error " + std::to_string(static_cast<unsigned long>(::GetLastError())) + ")";
			return false;
		}

		m_Impl = new Impl{};
		m_Impl->Process = information.hProcess;
		m_Impl->Pid = information.dwProcessId;
		::CloseHandle(information.hThread);
		return true;
	}

	std::int32_t EditorProcess::GetPid() const
	{
		return m_Impl != nullptr ? static_cast<std::int32_t>(m_Impl->Pid) : -1;
	}

	bool EditorProcess::IsSpawned() const
	{
		return m_Impl != nullptr && m_Impl->Pid != 0;
	}

	bool EditorProcess::IsAlive()
	{
		if (m_Impl == nullptr) return false;
		if (m_Impl->Reaped) return false;
		if (::WaitForSingleObject(m_Impl->Process, 0) == WAIT_TIMEOUT) return true;

		DWORD code = 0;
		m_Impl->Reaped = ::GetExitCodeProcess(m_Impl->Process, &code) == TRUE;
		m_Impl->ExitCode = code;
		return false;
	}

	int EditorProcess::PollExitCode()
	{
		if (m_Impl == nullptr) return -1;
		if (IsAlive()) return -1;
		return static_cast<int>(m_Impl->ExitCode);
	}

	bool EditorProcess::WaitForExit(const std::chrono::milliseconds timeout)
	{
		if (m_Impl == nullptr) return true;
		const DWORD result = ::WaitForSingleObject(m_Impl->Process, static_cast<DWORD>(timeout.count()));
		if (result != WAIT_OBJECT_0) return false;

		DWORD code = 0;
		m_Impl->Reaped = ::GetExitCodeProcess(m_Impl->Process, &code) == TRUE;
		m_Impl->ExitCode = code;
		return true;
	}

	void EditorProcess::Kill()
	{
		if (m_Impl == nullptr) return;
		std::string reason;
		// The same answer as the other half: a child that cannot be signalled is
		// gone from `basaltctl`'s side whatever the call returns.
		[[maybe_unused]] const bool killed = KillProcess(static_cast<std::int32_t>(m_Impl->Pid), reason);
		if (m_Impl->Process != nullptr)
		{
			::CloseHandle(m_Impl->Process);
			m_Impl->Process = nullptr;
		}
	}
#endif

	std::filesystem::path FindEditor(const std::string& explicitPath, std::string& outReason)
	{
		outReason.clear();
		if (!explicitPath.empty())
		{
			std::filesystem::path given(explicitPath);
			if (!std::filesystem::exists(given))
			{
				outReason = "no editor at " + ToPathString(given);
				return {};
			}
			return given;
		}

		// Next to this executable first: that is where a build puts both, and it is
		// what makes `basaltctl start` work in a build tree with nothing installed.
#if defined(_WIN32)
		wchar_t module[MAX_PATH]{};
		if (::GetModuleFileNameW(nullptr, module, MAX_PATH) > 0)
		{
			const std::filesystem::path sibling = std::filesystem::path{ module }.parent_path() / "BasaltEditor.exe";
			if (std::filesystem::exists(sibling)) return sibling;
		}
#elif defined(__linux__)
		std::error_code code;
		const std::filesystem::path self = std::filesystem::read_symlink("/proc/self/exe", code);
		if (!code)
		{
			const std::filesystem::path sibling = self.parent_path() / "BasaltEditor";
			if (std::filesystem::exists(sibling)) return sibling;
		}
#endif

		// Then `PATH`, which is what a shell user who installed the editor expects.
		outReason = "no BasaltEditor next to basaltctl and none on PATH; pass --editor";
		return {};
	}

	namespace
	{
		// Section 11.5.5 step 3's file name, and step 4's log. `new` names a
		// directory that does not exist yet, so its log cannot live in the project:
		// it goes to the temporary directory instead, which is the one place both
		// cases can write to before the editor has created anything.
		std::filesystem::path UniqueInfoFile()
		{
			std::random_device device;
			std::mt19937 engine(device());
			std::uniform_int_distribution<int> distribution(0, 0xFFFFFF);
			std::ostringstream name;
			name << "basaltctl-" << std::hex << distribution(engine) << ".json";
			return std::filesystem::temp_directory_path() / name.str();
		}

		std::filesystem::path LogFor(const std::filesystem::path& projectDirectory)
		{
			if (projectDirectory.empty() || !std::filesystem::is_directory(projectDirectory))
				return std::filesystem::temp_directory_path() / "basaltctl-editor-stdout.log";
			return projectDirectory / ".basalt" / "logs" / "editor-stdout.log";
		}
	} // namespace

	StartOutcome StartEditor(const StartRequest& request)
	{
		StartOutcome outcome;

		// Step 2, and the one step `new` does not have: an editor that is already
		// reachable is the answer, which is what makes `start` idempotent.
		if (request.NewProject.empty() && !request.ProjectDirectory.empty())
		{
			std::string reason;
			const std::optional<EndpointInfo> existing = DiscoverEndpoint(request.ProjectDirectory, reason);
			if (existing.has_value())
			{
				RpcClient client(*existing);
				client.SetTimeoutMs(request.ClientTimeoutMs);
				if (client.Ping().Ok)
				{
					outcome.Endpoint = *existing;
					const CallOutcome info = client.Call("engine.info");
					if (info.Ok)
					{
						outcome.Info = info.Result;
						outcome.HasInfo = true;
						return outcome;
					}
					outcome.Error = info.Error;
					outcome.Reason = info.TransportError;
					outcome.Exit = ExitCodeFor(true, info.Error.is_null() ? nullptr : &info.Error, false, info.NoEditor, info.TimedOut);
					return outcome;
				}
			}
		}

		std::string reason;
		const std::filesystem::path editor = FindEditor(request.EditorPath, reason);
		if (editor.empty())
		{
			outcome.Reason = reason;
			outcome.Exit = ExitCode::NoEditor;
			return outcome;
		}

		const std::filesystem::path logPath = LogFor(request.ProjectDirectory);
		if (const std::filesystem::path directory = logPath.parent_path(); !directory.empty())
		{
			std::error_code code;
			std::filesystem::create_directories(directory, code);
		}
		// Section 11.5.5 step 4: truncated at each start, not appended across them.
		{
			std::ofstream truncate(logPath, std::ios::binary | std::ios::trunc);
		}

		const std::filesystem::path infoFile = UniqueInfoFile();
		EditorProcess process;
		EditorProcess::SpawnDescription description;
		description.EditorPath = editor;
		description.Project = request.Project;
		description.NewProject = request.NewProject;
		description.ProjectName = request.ProjectName;
		description.LogPath = logPath;
		description.InfoFilePath = infoFile;
		description.Headless = request.Headless;

		if (!process.Spawn(description, reason))
		{
			outcome.Reason = reason;
			outcome.Exit = ExitCode::NoEditor;
			return outcome;
		}
		outcome.Spawned = true;

		// Step 5: every 100 ms, until the wait is up. A child that exited is not
		// going to become ready, and one whose info file belongs to somebody else is
		// not the child we started.
		const auto deadline = std::chrono::steady_clock::now() + Milliseconds(request.WaitSeconds);
		std::optional<RpcClient> ready;
		while (std::chrono::steady_clock::now() < deadline)
		{
			if (!process.IsAlive())
			{
				outcome.ChildDied = true;
				outcome.ChildExitCode = process.PollExitCode();
				outcome.LogTail = LogTail(logPath);
				outcome.Reason = "the editor exited before it was ready (code " + std::to_string(outcome.ChildExitCode) + ")";
				outcome.Exit = ExitCode::NoEditor;
				return outcome;
			}

			EndpointInfo candidate;
			std::string fileReason;
			if (ReadEndpointFile(infoFile, candidate, fileReason) && candidate.Pid == process.GetPid())
			{
				RpcClient client(candidate);
				client.SetTimeoutMs(request.ClientTimeoutMs);
				const CallOutcome ping = client.Ping();
				if (ping.Ok)
				{
					ready = std::move(client);
					outcome.Endpoint = candidate;
					break;
				}
				if (ping.NoEditor && !ping.Error.is_null())
				{
					// The endpoint answered and refused: waiting will not change that.
					outcome.Error = ping.Error;
					outcome.Reason = ping.TransportError;
					outcome.Exit = ExitCode::NoEditor;
					return outcome;
				}
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}

		if (!ready.has_value())
		{
			// Step 6: kill it, and say what it wrote.
			process.Kill();
			outcome.ChildExitCode = process.PollExitCode();
			outcome.LogTail = LogTail(logPath);
			outcome.Reason = "the editor did not become ready in " + std::to_string(request.WaitSeconds) + " s";
			outcome.Exit = ExitCode::NoEditor;
			return outcome;
		}

		const CallOutcome info = ready->Call("engine.info");
		if (!info.Ok)
		{
			outcome.Error = info.Error;
			outcome.Reason = info.TransportError;
			outcome.Exit = ExitCodeFor(true, info.Error.is_null() ? nullptr : &info.Error, false, info.NoEditor, info.TimedOut);
			return outcome;
		}

		// Step 5's last move: the temporary info file has done its job, and the
		// editor has written the project's own by now.
		std::error_code code;
		std::filesystem::remove(infoFile, code);
		outcome.Info = info.Result;
		outcome.HasInfo = true;
		return outcome;
	}

	StopOutcome StopEditor(const EndpointInfo& endpoint, const std::filesystem::path& projectDirectory, const bool force, const bool kill,
		const double waitSeconds)
	{
		StopOutcome outcome;
		if (endpoint.Port == 0 || endpoint.Token.empty())
		{
			outcome.Reason = "no editor endpoint";
			outcome.Exit = ExitCode::NoEditor;
			return outcome;
		}

		RpcClient client(endpoint);
		// A quit is answered between frames and does not wait for anything long.
		client.SetTimeoutMs(10000);
		const CallOutcome quit = client.Call("editor.quit",
			{
				{ "Force", force }
        });
		if (!quit.Ok)
		{
			outcome.Error = quit.Error.is_null()
				? nlohmann::json{ { "code", -32002 }, { "message", quit.TransportError } }
				: quit.Error;
			outcome.Reason = quit.TransportError;
			outcome.Exit = quit.NoEditor ? ExitCode::NoEditor : ExitCode::RpcError;
			return outcome;
		}
		outcome.QuitSent = true;

		// Step 2: wait for the process to be gone rather than for a second quit to
		// answer, because an editor that is shutting down may already be past the
		// point where it reads requests.
		const auto deadline = std::chrono::steady_clock::now() + Milliseconds(waitSeconds);
		while (std::chrono::steady_clock::now() < deadline)
		{
			if (!ProcessIsAlive(endpoint.Pid)) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
		outcome.Stopped = !ProcessIsAlive(endpoint.Pid);
		if (outcome.Stopped)
		{
			outcome.Exit = ExitCode::Success;
			return outcome;
		}

		// Step 3, and only with `--kill`.
		if (kill)
		{
			std::string reason;
			outcome.Killed = KillProcess(endpoint.Pid, reason);
			if (!outcome.Killed) outcome.Reason = reason;
		}
		if (!outcome.Killed)
		{
			outcome.Reason = outcome.Reason.empty() ? "the editor did not exit" : outcome.Reason;
			outcome.Exit = ExitCode::NoEditor;
			return outcome;
		}

		// The signal is delivered a moment after it is sent, so "terminated" is only
		// true once the process is actually gone.
		const auto killedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
		while (std::chrono::steady_clock::now() < killedBy)
		{
			if (!ProcessIsAlive(endpoint.Pid)) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
		outcome.Stopped = !ProcessIsAlive(endpoint.Pid);

		// A killed editor cannot remove its own info files, and one that is still
		// there looks reachable to the next client.
		if (!projectDirectory.empty())
		{
			std::error_code code;
			std::filesystem::remove(projectDirectory / ".basalt" / "rpc.json", code);
		}
		outcome.Exit = ExitCode::Success;
		return outcome;
	}
} // namespace Basaltctl
