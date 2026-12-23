// The folder picker of 10-Editor.md section 10.3.11: the editor's own, for the runs
// where the platform's is not there.
//
// `ImGuiLayer::TryPickNativeFolder` opens nativefiledialog-extended's folder dialog
// first. That is the right dialog on a desktop with a toolkit or a portal, and it is
// the wrong one everywhere else: on Linux without GTK, Zenity or a portal nfd has
// nothing to open and returns an error, and an editor driven through the RPC of
// 10-Editor.md section 10.9 has to be able to choose a folder with no desktop at all.
// This window is what runs then.
//
// Main thread only. One instance per caller.

#pragma once

#include "Basalt/Core/Base.h"
#include "EditorIcons.h"

#include <filesystem>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	class FolderBrowser
	{
	public:
		// The picker's popup name, which is also its ImGui id. It is public because a
		// caller that raises the picker has to open the popup under the same name the
		// browser begins it under; a second copy of the string here would be a second
		// popup, and the browser would draw nothing.
		static constexpr const char* WindowTitle = "Choose a folder";

		// Opens at `start`, which may name a file (its directory is used), a folder, or
		// nothing at all (the working directory).
		void Open(const std::filesystem::path& start);

		// Draws the window while it is open; call every frame. Does nothing when it is
		// closed.
		void Draw(EditorIcons& icons);

		[[nodiscard]] bool IsOpen() const { return m_Open; }

		// The folder that was chosen, once, and only after `Draw` returned true. False
		// otherwise, so a caller copies the answer into its field exactly once.
		bool TakeResult(std::filesystem::path& out);

		// One line of the folder list. `IsParent` is the `..` entry, which is the browser's
		// own rather than a folder on the disk.
		struct FolderRow
		{
			std::filesystem::path Path;
			bool IsParent = false;
		};

		// What the list shows for `path`: `..` first when there is a parent to go up to,
		// then every subfolder sorted by name, case-insensitively. Dot-folders are hidden --
		// they are the editor's own bookkeeping, and a `.basalt` folder is not somewhere to
		// put a project. A path that is not a folder lists nothing.
		static std::vector<FolderRow> ListRows(const std::filesystem::path& path);

	private:
		// Reads `m_Current` into `m_Rows`.
		void Refresh();

		std::filesystem::path m_Current;
		std::filesystem::path m_Result;
		std::string m_PathText;
		std::vector<FolderRow> m_Rows;
		int m_Selected = -1;
		bool m_Open = false;
		// Whether the popup has been raised for this opening. See `Draw`.
		bool m_Raised = false;
		bool m_HaveResult = false;
	};
} // namespace Basalt::Editor
