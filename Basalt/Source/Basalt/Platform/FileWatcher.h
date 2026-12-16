// FileWatcher, docs/design/03-CoreSystems.md section 3.8.5.
//
// A polling file watcher with debouncing. A dedicated thread scans the
// watched directories every pollInterval and compares each file's
// (size, mtime) with the previous scan; a change is reported only after
// its state has been stable for debounce, so editors that write in several
// steps produce one event. The IClock drives the debounce and the scan
// schedule, so tests run it on a FakeClock and never sleep on wall time.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Clock.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace Basalt
{
	// The editor's default ignore list (03 section 3.8.5) as a predicate: a
	// ".tmp" suffix, a ".tmp-" infix, and anything under Cache/, Build/ or
	// .basalt/. Pass it to SetIgnorePredicate.
	[[nodiscard]] bool IsEditorIgnoredFile(const std::filesystem::path& path);

	// One reported change (03 section 3.8.5). A rename appears as one
	// Removed and one Added change.
	struct FileChange
	{
		enum class Kind : uint8_t
		{
			Added = 0,
			Modified,
			Removed
		};

		Kind Type = Kind::Modified;
		std::filesystem::path Path; // absolute
	};

	class FileWatcher
	{
	public:
		// The clock drives the debounce and the scan schedule (03 section
		// 3.7); the default is the process-wide steady clock.
		explicit FileWatcher(std::chrono::milliseconds pollInterval = std::chrono::milliseconds(500),
			std::chrono::milliseconds debounce = std::chrono::milliseconds(300), const IClock& clock = IClock::GetSteadyClock());
		~FileWatcher();

		FileWatcher(const FileWatcher&) = delete;
		FileWatcher& operator=(const FileWatcher&) = delete;

		// Main thread, before Start. `recursive` includes subdirectories.
		void AddDirectory(const std::filesystem::path& directory, bool recursive = true);

		// Main thread, before Start. Paths for which the predicate returns
		// true are never reported (the editor's default skips ".tmp", ".tmp-"
		// and Cache/, Build/, .basalt/; the watcher itself ignores nothing).
		void SetIgnorePredicate(std::function<bool(const std::filesystem::path&)> predicate);

		// Spawns the thread named "FileWatcher" and starts scanning.
		void Start();

		// Stops the thread and joins it; idempotent.
		void Stop();

		// Main thread. Returns and clears the changes found so far.
		std::vector<FileChange> ConsumeChanges();

	private:
		// The (size, modification time) pair a scan compares (03 section
		// 3.8.5).
		struct FileState
		{
			uint64_t Size = 0;
			int64_t MtimeNanos = 0;

			bool operator==(const FileState& other) const { return Size == other.Size && MtimeNanos == other.MtimeNanos; }
			bool operator!=(const FileState& other) const { return !(*this == other); }
		};

		// A change seen by a scan but not yet stable for the debounce window.
		struct PendingChange
		{
			FileChange::Kind Kind = FileChange::Kind::Modified;
			FileState State;
			bool Present = true;
			double FirstChanged = 0.0; // clock seconds when first seen
		};

		struct DirectoryEntryInfo
		{
			std::filesystem::path Path;
			bool Recursive = true;
		};

		// The scan loop body; runs on the watcher thread.
		void ScanLoop();

		// One scan at clock time `nowSeconds` (seconds, as IClock::Now).
		void ScanOnce(double nowSeconds);

		// The current (size, mtime) of every non-ignored file under the
		// watched directories; watcher thread only.
		std::map<std::filesystem::path, FileState, std::less<>> ScanDirectories() const;

		std::chrono::milliseconds m_PollInterval;
		std::chrono::milliseconds m_Debounce;
		const IClock& m_Clock;

		std::vector<DirectoryEntryInfo> m_Directories;
		std::function<bool(const std::filesystem::path&)> m_IgnorePredicate;

		std::thread m_Thread;
		std::atomic<bool> m_Running{ false };

		// Guards everything below; ConsumeChanges takes it too.
		std::mutex m_Mutex;
		bool m_BaselineValid = false;
		std::map<std::filesystem::path, FileState, std::less<>> m_LastScan;
		std::map<std::filesystem::path, PendingChange, std::less<>> m_Pending;
		std::vector<FileChange> m_Changes;
	};
}
