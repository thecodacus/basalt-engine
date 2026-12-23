// The two folders the Help menu opens, docs/design/10-Editor.md section 10.3.10's
// "Open Documentation Folder, Open Logs Folder".
//
// They are here rather than in the chrome because the answer is a policy question
// with a test: the logs go wherever the editor writes them, and a build that has
// no documentation folder must say so instead of opening a folder that is not
// there. Both are header-only so the chrome and a test read the same rule.
#pragma once

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"

#include <filesystem>

namespace Basalt::Editor::EditorFolders
{
	// Where the editor's logs live: Logs/ under the working directory, which is where
	// the crash handler and the log file itself already write (03-CoreSystems.md
	// section 3.14). The folder is not created here; a caller that is about to open it
	// creates what it needs, so opening it never fails on a first run.
	[[nodiscard]] inline std::filesystem::path LogsFolder()
	{
		return std::filesystem::current_path() / "Logs";
	}

	// The engine's documentation folder, or empty when this build ships no
	// documentation. A source checkout has Docs/ at its root, and a build tree's
	// binaries sit a few directories under it; an installed editor has neither and
	// gets nothing, which the caller shows as a disabled item rather than a folder
	// that does not exist.
	[[nodiscard]] inline std::filesystem::path DocumentationFolder()
	{
		const std::filesystem::path cwd = std::filesystem::current_path();
		const std::filesystem::path executable = PlatformUtils::GetExecutableDirectory();

		for (const std::filesystem::path& start : { cwd, executable })
		{
			std::filesystem::path candidate = start;
			// Four levels covers build/<preset>/bin at most and stops the search well
			// short of the filesystem root.
			for (int depth = 0; depth < 4 && !candidate.empty(); ++depth)
			{
				const std::filesystem::path docs = candidate / "Docs";
				if (FileSystem::IsDirectory(docs)) return docs;
				candidate = candidate.parent_path();
			}
		}
		return {};
	}
} // namespace Basalt::Editor::EditorFolders
