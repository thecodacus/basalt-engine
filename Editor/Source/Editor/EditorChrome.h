// The editor chrome of docs/design/10-Editor.md section 10.3: the main menu bar,
// the status bar and the modal dialogs the menu opens.
//
// Neither is a panel. The menu bar is ImGui's main menu bar, which belongs to the
// main viewport rather than to a window, and the status bar is a strip pinned to
// the bottom of that viewport -- the dockspace the panels live in is laid out
// inside the space that is left over, which is what `ReserveStatusBarSpace` is
// for. Both read the layer and the context and own no state of the editor's; the
// only state they keep is the frame rate they display and which dialog is open.

#pragma once

#include "Basalt/Core/Base.h"
#include "ImGui/FolderBrowser.h"
#include "UnsavedChangesPrompt.h"

#include <filesystem>

namespace Basalt::Editor
{
	class EditorLayer;

	class EditorChrome
	{
	public:
		// Section 10.3's status bar height. The dockspace is laid out inside what is
		// left of the viewport, so the panels never cover it.
		static constexpr float StatusBarHeight = 22.0F;

		// Section 10.3's main menu bar. Call before the panels draw: ImGui's menu bar
		// is the first thing in the frame's window list.
		void DrawMenu(EditorLayer& layer);

		// Section 10.3.11's project launcher: the recent list and the two buttons,
		// shown in windowed mode while no project is open. Call after DrawMenu and
		// before the dockspace, so the window floats over the editor rather than
		// docking into it. It draws nothing when a project is open.
		void DrawLauncher(EditorLayer& layer);

		// Takes the strip the status bar will occupy out of the viewport's work area.
		// Call after DrawMenu and before the panels.
		void ReserveStatusBarSpace() const;

		// Section 10.3's status bar, then the dialogs the menu opened. Call after the
		// panels: a modal has to be on top of the windows behind it.
		void DrawStatusBar(EditorLayer& layer, float deltaTime);

		// Section 10.6.3's windowed prompt, drawn while `UnsavedChangesPrompt` is
		// showing. It is a window rather than a popup because the event that raises it
		// does not come from a menu: a popup id belongs to the window that opens it.
		void DrawUnsavedChanges(EditorLayer& layer);

		// What the close request of section 10.6.3 raises. The layer calls these from
		// its event handler, which has no ImGui window to open a popup from.
		void RequestQuitWithUnsavedChanges(std::string sceneName) { m_Unsaved.Request(std::move(sceneName)); }
		[[nodiscard]] bool IsUnsavedPromptShowing() const { return m_Unsaved.IsShowing(); }
		void DismissUnsavedPrompt() { m_Unsaved.Dismiss(); }

	private:
		// --- the File menu and its dialogs ---
		void DrawFileMenu(EditorLayer& layer);
		// Section 10.3.11's folder picker as a row: a field and the button that opens
		// the picker over it. `forNewProject` says which of the two fields the answer
		// goes into.
		// One row of a project dialog or of the launcher: a label, a path or name field
		// and the folder picker's button. `withBrowse` is false for a field that has
		// nothing to browse to, but the column still has to line up.
		void DrawPathField(
			const char* id, const char* label, char* field, size_t capacity, EditorLayer& layer, bool forNewProject, bool withBrowse);
		void PickFolder(EditorLayer& layer, bool forNewProject);
		void DrawFolderPicker(EditorLayer& layer);

		void DrawNewProjectDialog(EditorLayer& layer);
		void DrawOpenProjectDialog(EditorLayer& layer);
		void DrawNewSceneDialog(EditorLayer& layer);
		void DrawSaveSceneAsDialog(EditorLayer& layer);

		// --- the other menus ---
		void DrawEntityMenu(EditorLayer& layer);
		void DrawViewMenu(EditorLayer& layer);
		void DrawPlayMenu(EditorLayer& layer);
		void DrawHelpMenu();
		void DrawAboutDialog();

		UnsavedChangesPrompt m_Unsaved;

		// The text fields of the four dialogs, seeded when the dialog opens. ImGui's
		// text widgets want a buffer, so the dialogs keep theirs here rather than in a
		// widget-local static, which would outlive the editor.
		// Set on the first frame the launcher is drawn, so its two fields are seeded
		// once rather than on every frame.
		bool m_LauncherSeeded = false;
		char m_NewProjectName[128] = {};
		char m_NewProjectPath[512] = {};
		char m_OpenProjectPath[512] = {};
		char m_NewSceneName[128] = {};
		// Section 10.3.11's folder picker, and where it leaves its answer.
		FolderBrowser m_FolderBrowser;
		std::filesystem::path m_FolderPicked;
		// Which field the picker fills: the new project's directory or the file to open.
		bool m_PickingForNewProject = true;
		// The Combo's index into "Empty\0Default 3D".
		int m_NewSceneTemplate = 0;
		char m_SaveScenePath[512] = {};

		// The frame rate, smoothed over about half a second: a number that jumps every
		// frame is unreadable and says nothing.
		float m_Fps = 0.0F;
		float m_FpsTime = 0.0F;
		uint32_t m_Frames = 0;
	};
} // namespace Basalt::Editor
