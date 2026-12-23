// The editor's session lock, docs/design/10-Editor.md section 10.6.2: one project is
// open in one editor at a time.
//
// Two editors on one project directory fight over the same files -- the `.bsproj`,
// `.basalt/EditorState.json`, the layout, the autosaves -- and whichever saves last
// wins, so the loss is silent. The lock is what makes the second open say so instead.
//
// A lock is only evidence while the process behind it is alive: an editor that was
// killed leaves its file behind, and the next open takes it over rather than refusing
// to start forever. That is why the rule needs both halves -- a live pid *and* an
// executable that is an editor -- and why the decision is a free function a test can
// drive without spawning an editor of its own.

#pragma once

#include "Basalt/Core/Result.h"

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace Basalt::Editor
{
	// The three keys of section 10.6.2's `session.lock`.
	struct SessionLockInfo
	{
		int Pid = 0;
		std::string StartTime;
		std::string Executable;
	};

	// The name of the process `pid` runs, without its directory, or empty when the
	// process is gone or its name cannot be read. `/proc/<pid>/exe` on Linux,
	// `proc_pidpath` on macOS, `QueryFullProcessImageName` on Windows.
	[[nodiscard]] std::string ExecutableNameOf(int pid);

	// Section 10.6.2's rule, as a decision and not a syscall: the lock is held by
	// another editor when its pid belongs to a live process running an editor and
	// that process is not this one. `executableName` is what the platform reports for
	// `lock.Pid`; empty means the process is gone.
	[[nodiscard]] bool LockIsHeldByAnotherEditor(const SessionLockInfo& lock, std::string_view executableName, int selfPid);

	// Reads `<projectDirectory>/.basalt/session.lock`. An error when the file is
	// missing or is not the object section 10.6.2 describes: a lock this editor
	// cannot read is a lock it must not overwrite blindly.
	[[nodiscard]] Result<SessionLockInfo> ReadSessionLock(const std::filesystem::path& projectDirectory);

	// The lock one editor instance holds. Its destructor releases it, so a clean
	// shutdown deletes the file whatever path the shutdown took (section 10.6.2).
	class SessionLock
	{
	public:
		SessionLock() = default;
		~SessionLock();

		SessionLock(const SessionLock&) = delete;
		SessionLock& operator=(const SessionLock&) = delete;

		// Releases whatever this object holds, then takes `<projectDirectory>/.basalt/
		// session.lock` for this process. Fails with `ValidationFailed` -- the error
		// section 10.6.2 and section 10.1.1 step 3 both name -- when another live
		// editor holds it, and takes over a lock this process or a dead one left.
		//
		// `executableNameOf` asks the platform what `pid` runs. It is a parameter so a
		// test can say what the platform would report without starting an editor.
		[[nodiscard]] Result<void> Acquire(
			const std::filesystem::path& projectDirectory, const std::function<std::string(int)>& executableNameOf = &ExecutableNameOf);

		// Deletes the lock when this object wrote it. Idempotent, and never deletes a
		// file another process took over.
		void Release();

		// True between a successful Acquire and the next Release.
		[[nodiscard]] bool IsHeld() const { return !m_File.empty(); }

	private:
		std::filesystem::path m_File;
	};
} // namespace Basalt::Editor
