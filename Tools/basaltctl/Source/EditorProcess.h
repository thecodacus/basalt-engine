// The child process of 11-AgentControl.md section 11.5.5: spawning the editor,
// waiting for it to become reachable, stopping it, and reading the log it wrote
// when it died before it could answer.
//
// This is the only part of basaltctl that touches the operating system beyond a
// socket. It is here rather than in `main` for the same reason as the parser:
// section 13.6 tests the algorithms, so they take a request and answer with a
// result instead of printing and exiting.
//
// Like the rest of basaltctl it links nothing but nlohmann/json and cpp-httplib
// (02-RepoAndBuild.md section 2.2.6).

#pragma once

#include "Cli.h"
#include "RpcClient.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>

namespace Basaltctl
{
	// Whether a process with this identifier exists. A file whose `Pid` is dead is
	// stale, which is what section 11.5.1 means by "is not stale".
	[[nodiscard]] bool ProcessIsAlive(const std::int32_t pid);

	// Section 11.5.5's log tail: the last `lines` lines of a file, for when the
	// child exited and its console output is all that is left of why.
	std::string LogTail(const std::filesystem::path& path, int lines = 50);

	// Terminates a process by identifier, for the one case section 11.5.2's `stop
	// --kill` describes: the editor is not ours, so there is nothing to wait on and
	// only the kill to do. False and a reason when the process could not be signalled.
	[[nodiscard]] bool KillProcess(const std::int32_t pid, std::string& outReason);

	// One editor process basaltctl started. It owns the child only for as long as
	// it is alive: after `basaltctl` leaves, the editor keeps running and is
	// re-parented, which is the point of section 11.5.5.
	class EditorProcess
	{
	public:
		struct SpawnDescription
		{
			// The executable, already resolved: `FindEditor` said which one.
			std::filesystem::path EditorPath;
			// `--project`, or `--new-project` plus `--name` when both are empty.
			std::string Project;
			std::string NewProject;
			std::string ProjectName;
			std::filesystem::path LogPath;
			std::filesystem::path InfoFilePath;
			bool Headless = false;
		};

		// Only the Windows implementation owns anything: its child is a handle, and
		// a handle outlives the object that opened it.
#if defined(_WIN32)
		~EditorProcess();
#endif
		EditorProcess(const EditorProcess&) = delete;
		EditorProcess& operator=(const EditorProcess&) = delete;
		EditorProcess() = default;

		// Starts the editor detached, with its stdout and stderr appended to
		// `description.LogPath` (truncated once, by the caller). Returns false and
		// says why in `outReason` when the process could not be created.
		bool Spawn(const SpawnDescription& description, std::string& outReason);

#if defined(_WIN32)
		// The child's process id lives behind the Windows implementation's handle.
		[[nodiscard]] std::int32_t GetPid() const;
		[[nodiscard]] bool IsSpawned() const;
#else
		[[nodiscard]] std::int32_t GetPid() const { return m_Pid; }
		[[nodiscard]] bool IsSpawned() const { return m_Pid > 0; }
#endif

		// True while the child is running. On a platform with process groups a dead
		// child that nobody waited for would still answer a liveness check as a
		// zombie, so this also reaps it.
		[[nodiscard]] bool IsAlive();

		// The exit code of a child that has exited, or -1 while it is running.
		[[nodiscard]] int PollExitCode();

		// Waits up to `timeout` for the child to exit and says whether it did.
		[[nodiscard]] bool WaitForExit(const std::chrono::milliseconds timeout);

		// Section 11.5.5 step 6 and section 11.5.2's `stop --kill`: terminate it
		// now. `TerminateProcess` on Windows, `SIGKILL` elsewhere.
		void Kill();

	private:
#if defined(_WIN32)
		struct Impl;
		Impl* m_Impl = nullptr;
#else
		int m_Pid = -1;
		bool m_Reaped = false;
		int m_ExitStatus = -1;
#endif
	};

	// Section 11.5.5 step 1's editor binary: `--editor` when it was given, else
	// `BasaltEditor` next to this executable, else on `PATH`. Empty means not
	// found, and `outReason` says where it looked.
	[[nodiscard]] std::filesystem::path FindEditor(const std::string& explicitPath, std::string& outReason);

	// What section 11.5.5 produced. `Exit` is `ExitCodeFor`'s answer so a caller
	// only prints; `LogTail` and `ChildExitCode` are what a shell user needs when
	// the child never became ready.
	struct StartOutcome
	{
		bool Spawned = false;
		// The endpoint the editor wrote, whether it was found after a spawn or
		// already in the project's `.basalt/rpc.json`.
		EndpointInfo Endpoint;
		// `engine.info`, which is what section 11.5.2 says the subcommand prints.
		nlohmann::json Info;
		bool HasInfo = false;
		// The editor's own error, when it answered and refused.
		nlohmann::json Error;
		bool ChildDied = false;
		int ChildExitCode = 0;
		std::string LogTail;
		std::string Reason;
		ExitCode Exit = ExitCode::Success;
	};

	struct StartRequest
	{
		std::string EditorPath;
		// The project directory, for `<project>/.basalt/rpc.json` and the log. For
		// `new` this is the directory that does not exist yet.
		std::filesystem::path ProjectDirectory;
		std::string Project;
		// Non-empty for `new`, which skips the "already running" step.
		std::string NewProject;
		std::string ProjectName;
		bool Headless = false;
		double WaitSeconds = 60.0;
		// How long `stop`-style waiting is allowed to take; unused by start.
		std::int32_t ClientTimeoutMs = 120000;
	};

	// Section 11.5.5's whole algorithm, for `start` and for `new`.
	[[nodiscard]] StartOutcome StartEditor(const StartRequest& request);

	struct StopOutcome
	{
		// True when `editor.quit` was accepted, whether or not the process then
		// exited: a refused quit is the editor's error, not ours.
		bool QuitSent = false;
		nlohmann::json Error;
		bool Stopped = false;
		bool Killed = false;
		std::string Reason;
		ExitCode Exit = ExitCode::Success;
	};

	// Section 11.5.2's `stop`: quit, wait up to `waitSeconds` for the process to
	// exit, and with `kill` terminate it afterwards and remove the info files that
	// would otherwise look reachable.
	[[nodiscard]] StopOutcome StopEditor(const EndpointInfo& endpoint, const std::filesystem::path& projectDirectory, const bool force,
		const bool kill, const double waitSeconds = 30.0);
} // namespace Basaltctl
