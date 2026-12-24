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

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "ImGui/FolderBrowser.h"
#include "UnsavedChangesPrompt.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <string>

namespace Basalt::Editor
{
	class EditorContext;
	class EditorLayer;

	class EditorChrome
	{
	public:
		// Whose folder the picker is answering for. The browser is one instance and its
		// popup belongs to the window that raised it, so only that window draws it; a
		// second window drawing the same browser would raise a second popup with an id of
		// its own and the two would fight over one answer.
		enum class PickerOwner : uint8_t
		{
			NewProject,
			OpenProject,
			Launcher,
			Export
		};

		// Section 10.3's status bar height. The dockspace is laid out inside what is
		// left of the viewport, so the panels never cover it.

		// Section 10.3's main menu bar. Call before the panels draw: ImGui's menu bar
		// is the first thing in the frame's window list.
		void DrawMenu(EditorLayer& layer);

		// Section 10.3.11's project launcher: the recent list and the two buttons,
		// shown in windowed mode while no project is open. Call after DrawMenu and
		// before the dockspace, so the window floats over the editor rather than
		// docking into it. It draws nothing when a project is open.
		void DrawLauncher(EditorLayer& layer);

		// Section 20.4.1's main toolbar: the strip under the menu bar that holds what acts
		// on the whole editor -- Save, Undo, Redo on the left; the transport and Simulate
		// in the centre; the project's name on the right. Call after DrawMenu and before
		// the launcher and the dockspace: it is chrome, so no panel may cover it.
		void DrawMainToolbar(EditorLayer& layer);

		// Takes the two strips the chrome owns out of the viewport's work area: the main
		// toolbar's from the top and the status bar's from the bottom. Call after
		// DrawMainToolbar and before the panels.
		void ReserveStatusBarSpace() const;

		// Section 20.7.1 names "Saved <scene>" as the toast a save raises: the one piece
		// of good news the section asks for, because a save that says nothing leaves the
		// user checking the file's timestamp. Every path that saves a scene -- the File
		// menu, Save Scene As and Ctrl+S -- announces through here, so the news does not
		// depend on which of the three was used.
		static void AnnounceSaved(EditorLayer& layer, const std::string& sceneName);

		// Section 10.3's status bar, then the dialogs the menu opened. Call after the
		// panels: a modal has to be on top of the windows behind it.
		void DrawStatusBar(EditorLayer& layer, float deltaTime);

		// Section 10.6.3's windowed prompt, drawn while `UnsavedChangesPrompt` is
		// showing. It is a window rather than a popup because the event that raises it
		// does not come from a menu: a popup id belongs to the window that opens it.
		void DrawUnsavedChanges(EditorLayer& layer);

		// The action the prompt was raised for, run once the user answers. Private: a test
		// reaches the answer through UnsavedChangesPrompt and the menu items above.
		void RunPendingAction(EditorLayer& layer, UnsavedAction action);

		// What the prompt calls the edit scene: its file's name when it has one.
		[[nodiscard]] static std::string SceneLabel(const Basalt::Editor::EditorContext& context);

		// Section 10.3's File > Export: `OutputDir` is the folder the picker answered
		// with, empty for the exporter's own default, and everything else is the
		// defaults of section 11.4.20. The export itself is the `export.build` job, not
		// a copy of the pipeline, so a build started from the menu is the build an agent
		// gets -- one at a time, with the same validation and the same smoke test.
		//
		// Public because the menu item and the folder picker's answer are two frames
		// apart, and a test can only reach the answer.
		void StartExport(EditorLayer& layer, const std::filesystem::path& outputDirectory);

		// What the close request of section 10.6.3 raises. The layer calls these from
		// its event handler, which has no ImGui window to open a popup from.
		void RequestQuitWithUnsavedChanges(std::string sceneName) { m_Unsaved.Request(std::move(sceneName)); }
		[[nodiscard]] bool IsUnsavedPromptShowing() const { return m_Unsaved.IsShowing(); }
		void DismissUnsavedPrompt() { m_Unsaved.Dismiss(); }

		// Section 10.6.3's other three windowed actions: opening another scene, making a
		// new one and closing the project all discard unsaved changes, so each raises the
		// same prompt and the payload of what to do afterwards is kept here until the user
		// answers. Returns false when there was nothing to ask about, in which case the
		// caller runs `action` itself.
		[[nodiscard]] bool AskBeforeDiscarding(EditorLayer& layer, UnsavedAction action, const std::string& sceneName);
		// The payload of the two actions that need one, set by AskBeforeDiscarding's
		// callers before they ask.
		void SetPendingOpenScene(Basalt::AssetHandle handle) { m_PendingOpenScene = handle; }
		void SetPendingNewScene(const std::string& path, int templateIndex)
		{
			m_PendingNewScenePath = path;
			m_PendingNewSceneTemplate = templateIndex;
		}

		// The same reason for section 10.3.12's two dialogs a key opens: Ctrl+O asks for
		// the scene list and Ctrl+Shift+O for the project field, and neither can be raised
		// from an event. Public because a shortcut test can only see the request.
		void RequestOpenSceneDialog() { m_OpenOpenScene = true; }
		void RequestOpenProjectDialog() { m_OpenOpenProject = true; }
		[[nodiscard]] bool IsOpenSceneDialogPending() const { return m_OpenOpenScene; }
		[[nodiscard]] bool IsOpenProjectDialogPending() const { return m_OpenOpenProject; }

	private:
		// --- the File menu and its dialogs ---
		void DrawFileMenu(EditorLayer& layer);
		// Section 10.3.11's folder picker as a row: a field and the button that opens
		// the picker over it. `forNewProject` says which of the two fields the answer
		// goes into.
		// One row of a project dialog or of the launcher: a label, a path or name field
		// and the folder picker's button. `withBrowse` is false for a field that has
		// nothing to browse to, but the column still has to line up.
		void DrawPathField(const char* id, const char* label, char* field, size_t capacity, EditorLayer& layer, PickerOwner owner,
			bool forNewProject, bool withBrowse);
		void PickFolder(EditorLayer& layer, PickerOwner owner, bool forNewProject);
		// Whose folder the picker is answering for. The browser is one instance and its
		// popup belongs to the window that raised it, so only that window draws it; a
		// second window drawing the same browser would raise a second popup with an id of
		// its own and the two would fight over one answer.
		void DrawFolderPicker(EditorLayer& layer, PickerOwner owner);

		void DrawNewProjectDialog(EditorLayer& layer);
		void DrawOpenProjectDialog(EditorLayer& layer);
		// Section 10.3.12's Ctrl+O. The File menu also carries the scene list as a
		// submenu, which is the faster answer with a pointer; a key has no pointer, so it
		// gets a dialog whose rows answer for themselves.
		void DrawOpenSceneDialog(EditorLayer& layer);
		void DrawNewSceneDialog(EditorLayer& layer);
		void DrawSaveSceneAsDialog(EditorLayer& layer);

		// A menu item cannot open one of these dialogs itself. ImGui resolves a popup's id
		// against the id stack of the window that is current when the id is asked for, and
		// the menu bar's stack is not the status bar's, so `OpenPopup` from a menu item and
		// `BeginPopupModal` from the dialog's own draw site named two different popups: the
		// menu closed and nothing at all appeared. A menu item therefore raises a request,
		// and the request is spent where the popup is begun, which is the one place the two
		// ids are guaranteed to agree.
		static void SpendDialogRequest(const char* popupId, bool& requested);

		// --- the other menus ---
		void DrawEntityMenu(EditorLayer& layer);
		void DrawViewMenu(EditorLayer& layer);
		void DrawPlayMenu(EditorLayer& layer);
		void DrawHelpMenu(EditorLayer& layer);
		void DrawAboutDialog();

		// --- File > Export ---
		// Where the picker starts: the project's Build directory when it exists.
		[[nodiscard]] static std::filesystem::path DefaultExportDirectory(EditorContext& context);
		// Reads the `export.build` answer once it exists.
		void PollExportAnswer(EditorLayer& layer);

		UnsavedChangesPrompt m_Unsaved;

		// What section 10.6.3's prompt was raised for, which the chrome runs once the user
		// answers: the scene to open, or the new scene's path and template.
		Basalt::AssetHandle m_PendingOpenScene{};
		std::string m_PendingNewScenePath;
		int m_PendingNewSceneTemplate = 0;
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
		// Which field the picker fills: the new project's directory or the file to open.
		bool m_PickingForNewProject = true;
		// Who raised it, and who therefore draws it. `None` when it is not up.
		PickerOwner m_PickerOwner = PickerOwner::NewProject;
		bool m_PickerUp = false;
		// File > Export asked for a folder. Raised by the menu item, spent by the menu
		// bar's own draw for the same reason the dialogs are spent where they are drawn.
		bool m_ExportRequested = false;
		// The `export.build` the menu started, and its answer. The reply carries the job
		// id, or the error that stopped it -- `Busy` when an export is already running.
		bool m_ExportPending = false;
		// The job it started, watched until it finishes.
		std::string m_ExportJobId;
		std::future<Json::Document> m_ExportAnswer;
		uint64_t m_ExportRequestIds = 0;
		// The Combo's index into "Empty\0Default 3D".
		int m_NewSceneTemplate = 0;
		char m_SaveScenePath[512] = {};
		// Which dialogs a menu asked for and this frame's draw has yet to open.
		bool m_OpenNewProject = false;
		bool m_OpenOpenProject = false;
		bool m_OpenNewScene = false;
		bool m_OpenOpenScene = false;
		bool m_OpenSaveSceneAs = false;
		bool m_OpenAbout = false;

		// The frame rate, smoothed over about half a second: a number that jumps every
		// frame is unreadable and says nothing.
		float m_Fps = 0.0F;
		float m_FpsTime = 0.0F;
		uint32_t m_Frames = 0;
	};
} // namespace Basalt::Editor
