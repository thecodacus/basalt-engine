// RecentProjects.json, docs/design/10-Editor.md section 10.7.3: the per-user list
// the project launcher of section 10.3.11 shows.
//
// The file holds at most ten absolute `.bsproj` paths, newest first. Opening a
// project moves it to the front, and a file this build cannot read is replaced by
// an empty list rather than stopping the editor.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <cstdint>
#include <filesystem>
#include <vector>

namespace Basalt::Editor
{
	inline constexpr const char* RecentProjectsFormat = "RecentProjects";
	inline constexpr uint32_t RecentProjectsFileFormatVersion = 1;
	// Section 10.7.3: the list never grows past ten entries.
	inline constexpr size_t RecentProjectsLimit = 10;

	// A `<UserConfigDir>/BasaltEditor` directory, which is where the file lives.
	[[nodiscard]] std::filesystem::path RecentProjectsPath();

	// Reads the file. A missing file is an empty list, not an error; a malformed
	// one warns and gives an empty list (section 10.7.3). Entries that are not
	// absolute `.bsproj` paths are dropped.
	[[nodiscard]] std::vector<std::filesystem::path> LoadRecentProjects();

	// Writes the list, dropping duplicates, entries that are not absolute
	// `.bsproj` paths and everything past the limit. An unwritable file is an
	// error the caller may ignore: the launcher still works without it.
	[[nodiscard]] Basalt::Result<bool> SaveRecentProjects(const std::vector<std::filesystem::path>& projects);

	// LoadRecentProjects with `project` moved to the front, then SaveRecentProjects.
	// This is what opening a project does (10-Editor.md section 10.1.1 step 8).
	[[nodiscard]] Basalt::Result<bool> RememberProject(const std::filesystem::path& project);

	// The list without `project`, written back. Removing an entry that is not
	// there writes the list unchanged and succeeds.
	[[nodiscard]] Basalt::Result<bool> ForgetProject(const std::filesystem::path& project);
} // namespace Basalt::Editor
