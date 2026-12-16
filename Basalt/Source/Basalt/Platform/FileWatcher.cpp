// FileWatcher implementation, docs/design/03-CoreSystems.md section 3.8.5.

#include "Basalt/Platform/FileWatcher.h"

#include "Basalt/Core/Assert.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"

#include <string>
#include <system_error>

namespace Basalt
{
	bool IsEditorIgnoredFile(const std::filesystem::path& path)
	{
		for (const auto& part : path)
		{
			const std::string segment = FileSystem::ToUtf8(part);
			if (segment == "Cache" || segment == "Build" || segment == ".basalt") return true;
		}
		const std::string name = FileSystem::ToUtf8(path.filename());
		return name.ends_with(".tmp") || name.find(".tmp-") != std::string::npos;
	}

	FileWatcher::FileWatcher(std::chrono::milliseconds pollInterval, std::chrono::milliseconds debounce, const IClock& clock)
		: m_PollInterval(pollInterval),
		  m_Debounce(debounce),
		  m_Clock(clock)
	{
	}

	FileWatcher::~FileWatcher()
	{
		Stop();
	}

	void FileWatcher::AddDirectory(const std::filesystem::path& directory, bool recursive)
	{
		BS_CORE_ASSERT(!m_Running.load(), "AddDirectory after Start");
		m_Directories.push_back(DirectoryEntryInfo{ directory, recursive });
	}

	void FileWatcher::SetIgnorePredicate(std::function<bool(const std::filesystem::path&)> predicate)
	{
		BS_CORE_ASSERT(!m_Running.load(), "SetIgnorePredicate after Start");
		m_IgnorePredicate = std::move(predicate);
	}

	void FileWatcher::Start()
	{
		// The exchange runs in every configuration; only the assert is
		// debug-only.
		[[maybe_unused]] const bool wasRunning = m_Running.exchange(true);
		BS_CORE_ASSERT(!wasRunning, "FileWatcher::Start twice");
		m_Thread = std::thread(
			[this]
			{
				PlatformUtils::SetCurrentThreadName("FileWatcher");
				ScanLoop();
			});
	}

	void FileWatcher::Stop()
	{
		if (!m_Running.exchange(false)) return;
		if (m_Thread.joinable()) m_Thread.join();
	}

	std::vector<FileChange> FileWatcher::ConsumeChanges()
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		std::vector<FileChange> changes;
		changes.swap(m_Changes);
		return changes;
	}

	std::map<std::filesystem::path, FileWatcher::FileState, std::less<>> FileWatcher::ScanDirectories() const
	{
		std::map<std::filesystem::path, FileWatcher::FileState, std::less<>> current;

		for (const DirectoryEntryInfo& directory : m_Directories)
		{
			std::error_code ec;
			if (!std::filesystem::is_directory(directory.Path, ec)) continue;

			const auto visit = [this, &current](const std::filesystem::path& path)
			{
				if (m_IgnorePredicate && m_IgnorePredicate(path)) return;

				FileState state;
				std::error_code sizeEc;
				const auto size = std::filesystem::file_size(path, sizeEc);
				if (sizeEc) return;
				state.Size = size;

				std::error_code timeEc;
				const auto mtime = std::filesystem::last_write_time(path, timeEc);
				if (timeEc) return;
				state.MtimeNanos = std::chrono::duration_cast<std::chrono::nanoseconds>(mtime.time_since_epoch()).count();

				current.emplace(path, state);
			};

			if (directory.Recursive)
			{
				for (std::filesystem::recursive_directory_iterator
						 it(directory.Path, std::filesystem::directory_options::skip_permission_denied, ec),
					 end;
					 !ec && it != end; it.increment(ec))
				{
					if (ec) break;
					if (it->is_directory()) continue;
					visit(it->path());
				}
			}
			else
			{
				for (std::filesystem::directory_iterator it(directory.Path, std::filesystem::directory_options::skip_permission_denied, ec),
					 end;
					 !ec && it != end; it.increment(ec))
				{
					if (ec) break;
					if (it->is_directory()) continue;
					visit(it->path());
				}
			}
		}

		return current;
	}

	void FileWatcher::ScanLoop()
	{
		// The clock drives the schedule (03 section 3.8.5): a scan happens
		// when the clock passes the next scan time; between scans the thread
		// sleeps briefly so a FakeClock that never advances costs no CPU.
		double nextScan = m_Clock.Now();
		const double pollSeconds = std::chrono::duration<double>(m_PollInterval).count();
		while (m_Running.load())
		{
			const double now = m_Clock.Now();
			if (now >= nextScan)
			{
				ScanOnce(now);
				// The next scan is one interval after the scheduled time rather than
				// after the scan, so a slow scan does not stretch the schedule and a
				// caller that drives the clock in fixed steps still gets a scan every
				// pollInterval. A schedule that fell further behind than one interval
				// (the thread was descheduled, or the clock jumped) resumes from now
				// instead of catching up one scan at a time.
				nextScan += pollSeconds;
				if (nextScan < now - pollSeconds) nextScan = now + pollSeconds;
			}
			else
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
		}
	}

	void FileWatcher::ScanOnce(double nowSeconds)
	{
		const auto current = ScanDirectories();
		const double debounceSeconds = std::chrono::duration<double>(m_Debounce).count();

		std::lock_guard<std::mutex> lock(m_Mutex);

		if (!m_BaselineValid)
		{
			// The first scan establishes the baseline; the files that exist
			// then are not changes.
			m_LastScan = current;
			m_BaselineValid = true;
			return;
		}

		// Additions and modifications.
		for (const auto& [path, state] : current)
		{
			auto pendingIt = m_Pending.find(path);
			if (pendingIt != m_Pending.end() && pendingIt->second.Present && pendingIt->second.State == state)
			{
				// Stable since the window opened; report once it has been
				// stable for the debounce duration.
				if (nowSeconds - pendingIt->second.FirstChanged >= debounceSeconds)
				{
					m_Changes.push_back(FileChange{ pendingIt->second.Kind, path });
					m_Pending.erase(pendingIt);
				}
				continue;
			}

			const auto last = m_LastScan.find(path);
			if (last != m_LastScan.end() && last->second == state) continue; // stable, nothing pending

			// Changed since the last scan, or still changing: keep the kind
			// of an existing pending entry and restart the window. A path that
			// was pending a removal and is back was never reported as gone, so
			// it stays an addition rather than a removal.
			FileChange::Kind kind = FileChange::Kind::Modified;
			if (pendingIt != m_Pending.end())
			{
				kind = pendingIt->second.Present ? pendingIt->second.Kind : FileChange::Kind::Added;
			}
			else if (last == m_LastScan.end())
			{
				kind = FileChange::Kind::Added;
			}
			m_Pending[path] = PendingChange{ kind, state, true, nowSeconds };
		}

		// Removals. The first scan over the previous listing opens the window for
		// a path that has gone; the second walks the open windows, because
		// m_LastScan no longer holds a deleted path from the next scan on and a
		// removal that has not been stable for the whole debounce would otherwise
		// never be reported.
		for (const auto& [path, state] : m_LastScan)
		{
			if (current.contains(path)) continue;

			const auto pendingIt = m_Pending.find(path);
			if (pendingIt != m_Pending.end())
			{
				// Gone again inside the window it was written in: one report, as a
				// removal of the whole episode.
				if (pendingIt->second.Present) m_Pending[path] = PendingChange{ FileChange::Kind::Removed, state, false, nowSeconds };
				continue;
			}
			m_Pending[path] = PendingChange{ FileChange::Kind::Removed, state, false, nowSeconds };
		}

		for (auto pendingIt = m_Pending.begin(); pendingIt != m_Pending.end();)
		{
			// A pending entry the additions loop above reset is one for a file
			// that is here again; only the open removals are due here.
			if (pendingIt->second.Present || current.contains(pendingIt->first))
			{
				++pendingIt;
				continue;
			}
			if (nowSeconds - pendingIt->second.FirstChanged < debounceSeconds)
			{
				++pendingIt;
				continue;
			}
			m_Changes.push_back(FileChange{ FileChange::Kind::Removed, pendingIt->first });
			pendingIt = m_Pending.erase(pendingIt);
		}

		m_LastScan = current;
	}
}
