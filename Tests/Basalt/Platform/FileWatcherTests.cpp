// FileWatcher tests, docs/design/13-Testing.md section 13.3.2 (the M1.12
// test).

#include "Basalt/Platform/FileWatcher.h"

#include "Basalt/FileSystem/FileSystem.h"
#include "Common/FakeClock.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

using Basalt::FileChange;
using Basalt::FileSystem;
using Basalt::FileWatcher;
using Basalt::Testing::FakeClock;
using Basalt::Testing::TestEnvironment;

TEST_SUITE("Unit")
{
	TEST_CASE("FileSystem: watcher debounces changes")
	{
		TestEnvironment env;
		FakeClock clock;

		const auto& root = env.GetTempDirectory();
		std::filesystem::create_directories(root / "Cache");
		std::filesystem::create_directories(root / ".basalt");

		// A short poll interval keeps the fake-time walkthrough short; the
		// debounce stays at the spec default of 300 ms.
		FileWatcher watcher(std::chrono::milliseconds(100), std::chrono::milliseconds(300), clock);
		watcher.AddDirectory(root);

		// The editor's default ignore list (03 section 3.8.5): ".tmp" suffix,
		// ".tmp-" infix, and anything under Cache/, Build/ or .basalt/.
		watcher.SetIgnorePredicate(
			[](const std::filesystem::path& path)
			{
				for (const auto& part : path)
				{
					const std::string segment = FileSystem::ToUtf8(part);
					if (segment == "Cache" || segment == "Build" || segment == ".basalt") return true;
				}
				const std::string name = FileSystem::ToUtf8(path.filename());
				return name.ends_with(".tmp") || name.find(".tmp-") != std::string::npos;
			});

		watcher.Start();
		// The first scan establishes the baseline immediately; give the
		// thread a moment in real time before the first write.
		std::this_thread::sleep_for(std::chrono::milliseconds(50));

		// The watched file is written three times within 100 ms of fake
		// time; only one event may come out of it.
		const auto watched = root / "level.json";
		double lastWriteTime = 0.0;
		for (int write = 1; write <= 3; ++write)
		{
			REQUIRE(FileSystem::WriteText(watched, std::string(static_cast<size_t>(10 * write), 'x')).IsOk());
			clock.Advance(0.03);
			lastWriteTime = clock.Now();
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}

		// Writes under the ignored paths must never be reported.
		REQUIRE(FileSystem::WriteText(root / "scratch.tmp", "a").IsOk());
		REQUIRE(FileSystem::WriteText(root / "Cache" / "shader.bin", "bb").IsOk());
		REQUIRE(FileSystem::WriteText(root / ".basalt" / "state.json", "ccc").IsOk());
		clock.Advance(0.05);

		// Walk the fake clock forward in scan-sized steps and collect every
		// reported change set.
		std::vector<std::vector<FileChange>> reported;
		double reportedAt = -1.0;
		const double deadline = lastWriteTime + 3.0;
		while (clock.Now() < deadline)
		{
			clock.Advance(0.02);
			// Real time for the watcher thread to notice the clock moved.
			std::this_thread::sleep_for(std::chrono::milliseconds(3));
			auto changes = watcher.ConsumeChanges();
			if (!changes.empty())
			{
				if (reportedAt < 0.0) reportedAt = clock.Now();
				reported.push_back(std::move(changes));
			}
		}
		watcher.Stop();

		// Exactly one change set, for the watched file only, as an addition.
		REQUIRE(reported.size() == 1);
		REQUIRE(reported[0].size() == 1);
		CHECK(reported[0][0].Type == FileChange::Kind::Added);
		CHECK(reported[0][0].Path == watched);

		// The report came no earlier than the debounce window after the last
		// write, and no later than the window plus two poll intervals plus
		// the step granularity of this loop.
		CHECK(reportedAt >= lastWriteTime + 0.3);
		CHECK(reportedAt <= lastWriteTime + 0.3 + 2.0 * 0.1 + 0.05);
	}
}
