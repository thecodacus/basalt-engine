// The editor chrome; see EditorChrome.h.

#include "EditorChrome.h"

#include "AssetPipeline/EditorAssetManager.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "Commands/CommandUtils.h"
#include "Commands/CompositeCommand.h"
#include "Commands/EntityClipboard.h"
#include "Commands/HierarchyCommands.h"
#include "EditorContext.h"
#include "EditorFolders.h"
#include "EditorLayer.h"
#include "EditorSettings.h"
#include "EntityFactory.h"
#include "ImGui/EditorIcons.h"
#include "ImGui/EditorTokens.h"
#include "ImGui/EditorTooltips.h"
#include "ImGui/ImGuiLayer.h"
#include "ImGui/ModalDialog.h"
#include "Panels/EditorPanel.h"
#include "PlaySession.h"
#include "Project/Project.h"
#include "Project/RecentProjects.h"
#include "ResultWarnings.h"
#include "Rpc/RpcDispatcher.h"
#include "Rpc/RpcServer.h"
#include "SceneTemplate.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// The dialogs are opened by name from a menu item and closed by the same name
		// in the frame's second half; both halves have to agree, so the names live here.
		// The gap between two fields of the status bar.
		// Section 20.4.3's bar is `size.statusBar` high and set in `type.small`, both of
		// which follow `EditorSettings.FontSize` rather than being fixed: a 22-pixel strip of
		// 15-pixel text clips at a larger font, and section 20.2.3's rule is that a larger
		// font never clips a row.
		[[nodiscard]] float StatusBarHeight()
		{
			return Ui::StatusBarSize(ImGui::GetStyle().FontSizeBase);
		}
		[[nodiscard]] float SmallTextSize()
		{
			return Ui::TypeSmall(ImGui::GetStyle().FontSizeBase);
		}
		// Section 20.4.1's main toolbar is `size.toolbar` high, the same token a panel
		// toolbar uses, and for the same reason: it scales with the font so a larger one
		// never clips a row.
		[[nodiscard]] float ToolbarHeight()
		{
			return Ui::ToolbarSize(ImGui::GetStyle().FontSizeBase);
		}

		// Section 20.4.3 separates the bar's fields with `space.3` and a 1 px `line`
		// divider. Dear ImGui has no separator an item can be followed by in a horizontal
		// row, so the rule between two fields is drawn by hand at the middle of the gap.
		void DrawFieldDivider(float top, float bottom)
		{
			// Back onto the row first: a `Text` leaves the cursor at the start of the next
			// line, so asking for the cursor before this call would name a point on the line
			// below -- which is a rule drawn at the bar's left edge rather than between two
			// fields.
			ImGui::SameLine(0.0F, Ui::Space3);
			const float x = ImGui::GetCursorScreenPos().x - Ui::Space3 * 0.5F;
			ImGui::GetWindowDrawList()->AddLine(ImVec2(x, top), ImVec2(x, bottom), Ui::ColourU32(Ui::Line), Ui::BorderWidth);
		}

		// The text before "###" is what the dialog's title bar reads and the text after
		// it is the id, which is what keeps the two halves of a dialog -- the request and
		// the BeginPopupModal -- naming the same popup. Without the split the title bar
		// showed the id, which is a name no user chose.
		constexpr const char* NewProjectDialog = "New Project###BasaltNewProject";
		constexpr const char* OpenProjectDialog = "Open Project###BasaltOpenProject";
		constexpr const char* OpenSceneDialog = "Open Scene###BasaltOpenScene";
		constexpr const char* NewSceneDialog = "New Scene###BasaltNewScene";
		constexpr const char* SaveSceneAsDialog = "Save Scene As###BasaltSaveSceneAs";
		constexpr const char* AboutDialog = "About Basalt###BasaltAbout";
		constexpr const char* LauncherWindow = "Basalt Launcher";
		constexpr const char* UnsavedDialog = "Unsaved changes";

		std::string PlayStateName(PlayState state)
		{
			switch (state)
			{
				case PlayState::Playing:
					return "Playing";
				case PlayState::Paused:
					return "Paused";
				case PlayState::Edit:
					break;
			}
			return "Edit";
		}

		// Opens a dockable panel by the name it registers under (section 10.3). The View
		// menu draws the same flag as a checkbox; this is the Edit menu's half of it.
		void OpenPanelItem(EditorLayer& layer, const char* panelName)
		{
			EditorPanel* found = nullptr;
			for (EditorPanel* panel : layer.GetPanels())
			{
				if (panel != nullptr && std::strcmp(panel->GetName(), panelName) == 0) found = panel;
			}
			if (found == nullptr)
			{
				ImGui::BeginDisabled();
				ImGui::MenuItem(panelName);
				// A panel that is not in the layer's list is a layout this build cannot
				// show, and a greyed menu item with no explanation reads as a broken
				// editor rather than as a missing panel (20-EditorUX.md 20.6.2).
				if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
				{
					EditorTooltips::Open(EditorTooltip{ panelName, {}, "This build has no such panel." });
				}
				ImGui::EndDisabled();
				return;
			}
			ImGui::MenuItem(panelName, nullptr, &found->IsOpen);
		}

		// Where a new project lands before anyone types anything (section 10.3.11): the
		// folder of the most recent project, because the next one belongs beside the last
		// one, and the working directory when there is no last one. A field that already
		// holds a plausible path is a field a person can just press Create on.
		std::filesystem::path DefaultProjectDirectory()
		{
			for (const std::filesystem::path& recent : LoadRecentProjects())
			{
				const std::filesystem::path parent = recent.parent_path();
				if (!parent.empty() && std::filesystem::is_directory(parent)) return parent;
			}
			return std::filesystem::current_path();
		}

		// The most recent project, or an empty path.
		std::filesystem::path MostRecentProject()
		{
			const std::vector<std::filesystem::path> recent = LoadRecentProjects();
			return recent.empty() ? std::filesystem::path{} : recent.front();
		}

		void CopyToField(const std::filesystem::path& path, char* field, size_t capacity)
		{
			const std::string text = FileSystem::ToUtf8(path);
			std::snprintf(field, capacity, "%s", text.c_str());
		}

	} // namespace

	void EditorChrome::AnnounceSaved(EditorLayer& layer, const std::string& sceneName)
	{
		Toast toast;
		toast.Id = "saved:scene";
		toast.Kind = ToastKind::Success;
		toast.Title = "Saved " + sceneName;
		layer.GetContext().GetToasts().Show(std::move(toast));
	}

	void EditorChrome::DrawLauncher(EditorLayer& layer)
	{
		EditorContext& context = layer.GetContext();
		// Section 10.3.11: the launcher is what the editor shows instead of a workspace
		// while no project is open.
		if (context.IsProjectOpen()) return;

		// A fixed size rather than AlwaysAutoResize: the recent-project rows size
		// themselves from the window's width, so letting the content drive the width made
		// the window grow past the edge of the screen and clip the Remove buttons.
		// Tall enough that the list and the two operations are both on screen: the
		// launcher is the first thing a person sees.
		ImGui::SetNextWindowSize(ImVec2(600.0F, 540.0F), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSizeConstraints(ImVec2(440.0F, 320.0F), ImVec2(FLT_MAX, FLT_MAX));
		if (!ImGui::Begin(LauncherWindow, nullptr))
		{
			ImGui::End();
			return;
		}

		ImGui::TextUnformatted((std::string("Basalt Editor ") + EngineVersionString).c_str());
		ImGui::Separator();

		// --- recent projects ---
		// A list of its own, capped: a machine that has opened twenty projects used to
		// push the two operations below the bottom of the window, where nothing would
		// scroll to them.
		ImGui::TextUnformatted("Recent projects");
		ImGui::BeginChild("##recent-projects", ImVec2(0.0F, 220.0F), true, ImGuiWindowFlags_HorizontalScrollbar);
		const std::vector<std::filesystem::path> recent = LoadRecentProjects();
		if (recent.empty())
		{
			ImGui::TextDisabled("Nothing opened on this machine yet.");
		}
		for (const std::filesystem::path& project : recent)
		{
			const std::string label = FileSystem::ToUtf8(project);
			// A project whose file is gone stays in the list until it is removed, so
			// the launcher can say what happened instead of dropping it silently.
			const bool exists = FileSystem::Exists(project);
			const std::string removeLabel = "Remove##" + label;
			if (!exists) ImGui::BeginDisabled();
			const bool clicked = ImGui::Button(label.c_str(), ImVec2(-90.0F, 0.0F));
			if (!exists) ImGui::EndDisabled();
			// The comment above promises the launcher says what happened to a project
			// whose file is gone; this is where it says it.
			EditorTooltips::WhenDisabled(
				ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled), exists, label, "The project folder is gone.");
			if (clicked && exists)
			{
				const Result<void> opened = layer.OpenProject(project);
				if (opened.IsOk())
				{
					ImGui::End();
					return; // the project is open now, so the launcher goes away
				}
				WarnFailed(layer.GetContext(), "Open Project failed", opened);
			}

			ImGui::SameLine();
			if (ImGui::SmallButton(removeLabel.c_str())) WarnFailedValue(layer.GetContext(), "Remove failed", ForgetProject(project));
			if (!exists) ImGui::TextDisabled("missing");
		}
		ImGui::EndChild();

		ImGui::Separator();

		// --- the two operations (section 10.3.11: a name field and a folder picker;
		// a .bsproj picker) ---
		// The fields are seeded the first frame the launcher is drawn, so a person who
		// only wants "the next project, here" presses one button.
		if (!m_LauncherSeeded)
		{
			m_LauncherSeeded = true;
			CopyToField(DefaultProjectDirectory(), m_NewProjectPath, sizeof(m_NewProjectPath));
			const std::filesystem::path newest = MostRecentProject();
			if (!newest.empty()) CopyToField(newest, m_OpenProjectPath, sizeof(m_OpenProjectPath));
		}

		DrawPathField("NewProject", "Name", m_NewProjectName, sizeof(m_NewProjectName), layer, PickerOwner::Launcher, true, false);
		DrawPathField("NewDirectory", "Directory", m_NewProjectPath, sizeof(m_NewProjectPath), layer, PickerOwner::Launcher, true, true);
		if (ImGui::Button("New Project", ImVec2(120.0F, 0.0F)))
		{
			const std::filesystem::path directory = FileSystem::FromUtf8(m_NewProjectPath);
			const Result<void> created = layer.NewProject(directory.empty() ? DefaultProjectDirectory() : directory, m_NewProjectName);
			if (created.IsOk()) return; // the project is open now; the launcher goes away
			WarnFailed(layer.GetContext(), "New Project failed", created);
		}

		ImGui::SameLine();

		DrawPathField("OpenProject", "Project", m_OpenProjectPath, sizeof(m_OpenProjectPath), layer, PickerOwner::Launcher, false, true);
		ImGui::TextDisabled("A .bsproj file, or the folder that holds one.");
		if (ImGui::Button("Open Project", ImVec2(120.0F, 0.0F)))
		{
			const Result<void> opened = layer.OpenProject(FileSystem::FromUtf8(m_OpenProjectPath));
			if (opened.IsOk()) return;
			WarnFailed(layer.GetContext(), "Open Project failed", opened);
		}

		DrawFolderPicker(layer, PickerOwner::Launcher);

		ImGui::End();
	}

	void EditorChrome::DrawMenu(EditorLayer& layer)
	{
		PollExportAnswer(layer);
		if (!ImGui::BeginMainMenuBar())
		{
			// Answer the picker even when the menu bar did not draw, or the browser stays
			// open with nobody left to draw it.
			DrawFolderPicker(layer, PickerOwner::Export);
			return;
		}

		EditorContext& context = layer.GetContext();
		const bool projectOpen = context.IsProjectOpen();
		Scene* scene = context.GetEditScene();
		const bool sceneOpen = scene != nullptr;

		DrawFileMenu(layer);

		// --- Edit ---
		if (ImGui::BeginMenu("Edit"))
		{
			UndoStack& undo = context.GetUndoStack();
			const bool enabled = projectOpen && sceneOpen;
			if (ImGui::MenuItem("Undo", "Ctrl+Z", false, enabled && undo.CanUndo()))
			{
				WarnFailedValue(layer.GetContext(), "Undo failed", undo.Undo(context));
			}
			if (ImGui::MenuItem("Redo", "Ctrl+Y", false, enabled && undo.CanRedo()))
			{
				WarnFailedValue(layer.GetContext(), "Redo failed", undo.Redo(context));
			}
			ImGui::Separator();
			// The four selection actions of section 10.3's Edit menu, which are
			// EditorLayer's own methods because section 10.3.12's Ctrl+C / Ctrl+V /
			// Ctrl+D run the same three, together with a Ctrl+Shift+V paste-as-child
			// that is a shortcut and not a menu item: the menu advertises those
			// accelerators, so a shortcut and the item that names it must do the same
			// thing. Every item is submitted, so the menu never changes shape under the
			// pointer; the ones that cannot act yet are greyed like Undo is.
			const bool selection = sceneOpen && !context.GetSelection().IsEmpty();
			if (ImGui::MenuItem("Copy", "Ctrl+C", false, selection)) layer.CopySelection();
			const char* clipboard = ImGui::GetClipboardText();
			const bool clipboardHoldsText = clipboard != nullptr && clipboard[0] != '\0';
			if (ImGui::MenuItem("Paste", "Ctrl+V", false, enabled && clipboardHoldsText)) layer.PasteSelection(false);
			if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, selection)) layer.DuplicateSelection();
			if (ImGui::MenuItem("Delete", "Delete", false, selection)) layer.DeleteSelection();
			if (enabled && scene != nullptr && ImGui::MenuItem("Select All", "Ctrl+A", false, true))
			{
				std::vector<UUID> ids;
				ids.reserve(scene->GetEntitiesInCreationOrder().size());
				for (Entity entity : scene->GetEntitiesInCreationOrder())
					ids.push_back(entity.GetUUID());
				context.GetSelection().Set(ids);
			}
			if (ImGui::MenuItem("Deselect", "Escape", false, enabled && !context.GetSelection().IsEmpty()))
			{
				context.GetSelection().Clear();
			}
			ImGui::Separator();
			// Section 10.3's Edit menu ends with the two settings panels. They are dockable
			// panels like any other, so opening one is the same `IsOpen` the View menu's
			// checkbox writes (section 10.3); a panel that is not registered stays disabled
			// rather than being drawn by a second, second-hand copy of itself.
			OpenPanelItem(layer, "Project Settings");
			OpenPanelItem(layer, "Editor Preferences");
			ImGui::EndMenu();
		}

		// --- Entity ---
		DrawEntityMenu(layer);

		// --- View ---
		DrawViewMenu(layer);

		// --- Play ---
		DrawPlayMenu(layer);

		// --- Help ---
		DrawHelpMenu(layer);

		// File > Export asks for a folder before it builds. The picker is raised and
		// drawn here rather than in a dialog because §10.3 gives it no dialog of its own:
		// pick a directory and the build starts.
		if (m_ExportRequested)
		{
			m_ExportRequested = false;
			m_PickerOwner = PickerOwner::Export;
			m_PickerUp = true;
			m_FolderBrowser.Open(DefaultExportDirectory(context));
		}
		DrawFolderPicker(layer, PickerOwner::Export);

		ImGui::EndMainMenuBar();
		static_cast<void>(projectOpen);
		static_cast<void>(sceneOpen);
	}

	void EditorChrome::ReserveStatusBarSpace() const
	{
		ImGuiViewport* viewport = ImGui::GetMainViewport();
		if (viewport == nullptr) return;
		// WorkSize is what the dockspace and every default window placement read, and
		// nothing in ImGui recomputes it inside a frame -- so it is set from the
		// viewport's size, not taken away from whatever it was. Subtracting per frame
		// would shrink the work area to nothing within a second.
		//
		// The work area *ends* StatusBarHeight above the bottom of the viewport: it starts
		// below the menu bar (WorkPos.y is not zero), so taking the bar's height off the
		// viewport's height instead would leave the dockspace host window reaching past the
		// status bar and painting over it.
		// Section 20.4.1's main toolbar takes the same treatment at the top: `WorkPos.y`
		// is where the menu bar left off, which is exactly where the bar is drawn, so the
		// work area starts under it rather than behind it. Dear ImGui recomputes
		// `WorkPos` from the menu bar every frame, so adding to it here does not
		// accumulate.
		viewport->WorkPos.y += ToolbarHeight();
		const float barTop = viewport->Pos.y + viewport->Size.y - StatusBarHeight();
		viewport->WorkSize.y = std::max(0.0F, barTop - viewport->WorkPos.y);
	}

	void EditorChrome::DrawMainToolbar(EditorLayer& layer)
	{
		ImGuiViewport* viewport = ImGui::GetMainViewport();
		if (viewport == nullptr) return;

		const float height = ToolbarHeight();
		// The glyph size a toolbar uses (20.3's `size.iconLarge`) and the square a button
		// of it takes, which is what the centred group is measured with.
		const float glyph = Ui::IconSizeLarge;
		const ImVec2 button = EditorIcons::ButtonSize(glyph);
		const float inner = ImGui::GetStyle().ItemInnerSpacing.x;

		ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x, viewport->WorkPos.y));
		ImGui::SetNextWindowSize(ImVec2(viewport->Size.x, height));
		const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
			ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings |
			ImGuiWindowFlags_NoBringToFrontOnFocus;

		// The window is exactly as tall as the strip, so its padding is what centres the
		// row: an icon button is `size + 6` tall and nothing else in the bar is taller.
		ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(0.0F, height - 1.0F));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Ui::Space2, std::max(0.0F, (height - button.y) * 0.5F)));
		// Section 20.2's `bg.surface`, the same surface a panel is drawn on, with the
		// `line` under it that section 20.9's panel toolbars also carry: the bar is a
		// surface of its own rather than a window floating over the dockspace.
		ImGui::PushStyleColor(ImGuiCol_WindowBg, Ui::Colour(Ui::BgSurface));
		if (!ImGui::Begin("##MainToolbar", nullptr, flags))
		{
			ImGui::PopStyleVar(2);
			ImGui::PopStyleColor();
			ImGui::End();
			return;
		}

		EditorContext& context = layer.GetContext();
		const bool projectOpen = context.IsProjectOpen();
		const bool sceneOpen = context.GetEditScene() != nullptr;
		EditorIcons& icons = context.GetIcons();

		// The row's baseline: every item is placed against it rather than flowing, so the
		// three groups can sit at the left, the centre and the right of the same line.
		const float rowY = ImGui::GetCursorPosY();

		// --- left: what acts on the document ---
		if (icons.Button(
				"##save", UiIcon::Save, EditorTooltip{ "Save scene", "Ctrl+S", {} }, glyph, EditorIcons::ButtonState::Normal, "Save"))
		{
			const Result<AssetHandle> saved = layer.SaveScene();
			if (saved.IsOk())
			{
				context.GetUndoStack().MarkSaved();
				EditorChrome::AnnounceSaved(layer, SceneLabel(context));
			}
			else
			{
				WarnFailedValue(context, "Save Scene failed", saved);
			}
		}
		ImGui::SameLine();
		// Greyed exactly when the Edit menu's items are: a button that says "Undo" and
		// does nothing is the dead control section 20.7 forbids, and a greyed one says
		// why when it is hovered (20.6.2).
		UndoStack& undo = context.GetUndoStack();
		ImGui::BeginDisabled(!projectOpen || !sceneOpen || !undo.CanUndo());
		if (icons.Button("##undo", UiIcon::Undo,
				EditorTooltip{ "Undo", "Ctrl+Z", undo.CanUndo() ? std::string_view{} : "Nothing to undo." }, glyph,
				EditorIcons::ButtonState::Normal, "Undo"))
		{
			WarnFailedValue(context, "Undo failed", undo.Undo(context));
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::BeginDisabled(!projectOpen || !sceneOpen || !undo.CanRedo());
		if (icons.Button("##redo", UiIcon::Redo,
				EditorTooltip{ "Redo", "Ctrl+Y", undo.CanRedo() ? std::string_view{} : "Nothing to redo." }, glyph,
				EditorIcons::ButtonState::Normal, "Redo"))
		{
			WarnFailedValue(context, "Redo failed", undo.Redo(context));
		}
		ImGui::EndDisabled();

		// --- centre: the transport, centred on the window and not on the viewport ---
		// Four buttons of one width, so the group's width is arithmetic rather than a
		// measurement of a row that has not been drawn yet.
		const float transportWidth = 4.0F * button.x + 3.0F * inner;
		ImGui::SameLine();
		ImGui::SetCursorPosX(ImGui::GetWindowPos().x + (viewport->Size.x - transportWidth) * 0.5F);
		const PlayState state = context.GetPlayState();
		const bool editMode = state == PlayState::Edit;
		ImGui::BeginDisabled(!projectOpen);
		if (icons.Button("##play", editMode ? UiIcon::Play : UiIcon::Stop, EditorTooltip{ editMode ? "Play" : "Stop", "Ctrl+P", {} }, glyph,
				EditorIcons::ButtonState::Accent, editMode ? "Play" : "Stop"))
		{
			const Result<void> result = editMode ? layer.StartPlay(context.GetPlayOptions()) : layer.StopPlay();
			WarnFailed(context, editMode ? "Play failed" : "Stop failed", result);
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::BeginDisabled(!context.IsPlaying());
		const bool playing = state == PlayState::Playing;
		if (icons.Button("##pause", playing ? UiIcon::Pause : UiIcon::Play,
				EditorTooltip{ playing ? "Pause" : "Resume", "Ctrl+Shift+P",
					context.IsPlaying() ? std::string_view{} : "A session has to be running first." },
				glyph, EditorIcons::ButtonState::Normal, playing ? "Pause" : "Resume"))
		{
			const Result<void> result = playing ? layer.PausePlay() : layer.ResumePlay();
			WarnFailed(context, "Pause failed", result);
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::BeginDisabled(state != PlayState::Paused);
		if (icons.Button("##step", UiIcon::Step,
				EditorTooltip{
					"Step one frame", "F6", state == PlayState::Paused ? std::string_view{} : "Step is only available while paused." },
				glyph, EditorIcons::ButtonState::Normal, "Step"))
		{
			WarnFailed(context, "Step failed", layer.StepPlay(1));
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		// Simulate is an option of the *next* session rather than something a running one
		// changes: it decides which camera the viewport renders with while it starts.
		PlaySessionOptions options = context.GetPlayOptions();
		if (icons.Button("##simulate", UiIcon::Simulate,
				EditorTooltip{ "Simulate", {}, "Play with the editor camera instead of the scene's. Takes effect on the next session." },
				glyph, options.Simulate ? EditorIcons::ButtonState::On : EditorIcons::ButtonState::Normal, "Simulate"))
		{
			options.Simulate = !options.Simulate;
			context.SetPlayOptions(options);
		}

		// --- right: which project this is ---
		// The agent indicator of section 20.9.9 belongs here; the section that defines it
		// has not been implemented yet.
		ImGui::SameLine();
		std::string projectName = projectOpen && layer.GetContext().GetActiveProject() != nullptr
			? layer.GetContext().GetActiveProject()->GetName()
			: std::string("No project");
		if (projectOpen && context.GetUndoStack().IsDirty()) projectName += " *";
		ImGui::SetCursorPosX(viewport->Pos.x + viewport->Size.x - Ui::Space2 - ImGui::CalcTextSize(projectName.c_str()).x);
		ImGui::SetCursorPosY(rowY + (button.y - ImGui::GetTextLineHeight()) * 0.5F);
		ImGui::TextUnformatted(projectName.c_str());
		ImGui::SetCursorPosY(rowY);

		// The 1 px `line` under the bar, drawn into the bar's own draw list: the background
		// list is behind every window, so a rule drawn there would be under the dockspace
		// and never seen.
		//
		// A draw list's points are in screen coordinates, not in the window's own. Naming the
		// bar's local (0, height - 1) put the rule thirty pixels up, straight through the
		// icons; the bar's position has to be added the way `DrawFieldDivider` adds the
		// cursor's screen x.
		const ImVec2 barPos = ImGui::GetWindowPos();
		ImGui::GetWindowDrawList()->AddLine(ImVec2(barPos.x, barPos.y + height - 1.0F),
			ImVec2(barPos.x + ImGui::GetWindowWidth(), barPos.y + height - 1.0F), ImGui::GetColorU32(Ui::Colour(Ui::Line)));

		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor();
		ImGui::End();
	}

	void EditorChrome::DrawStatusBar(EditorLayer& layer, float deltaTime)
	{
		DrawNewProjectDialog(layer);
		DrawOpenProjectDialog(layer);
		DrawOpenSceneDialog(layer);
		DrawNewSceneDialog(layer);
		DrawSaveSceneAsDialog(layer);
		DrawAboutDialog();

		ImGuiViewport* viewport = ImGui::GetMainViewport();
		if (viewport == nullptr) return;

		ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x, viewport->Pos.y + viewport->Size.y - StatusBarHeight()));
		ImGui::SetNextWindowSize(ImVec2(viewport->Size.x, StatusBarHeight()));
		const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
			ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings |
			ImGuiWindowFlags_NoBringToFrontOnFocus;

		// The bar is a fixed 22-pixel strip positioned inside the bottom of the viewport.
		// ImGui clamps every window to at least style.WindowMinSize -- 32 by default -- and
		// with the default 8-pixel window padding one row of text needs 31 pixels, so without
		// this the window would come out 32 tall, hang ten pixels below the viewport and draw
		// its text off the bottom edge of the screen.
		ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(0.0F, StatusBarHeight() - 1.0F));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Ui::Space2, Ui::Space1));
		// Section 20.4.3: the bar sits on `bg.deepest`, the surface behind the panels, so it
		// reads as the frame of the editor rather than as one more panel.
		ImGui::PushStyleColor(ImGuiCol_WindowBg, Ui::Colour(Ui::BgDeepest));
		if (!ImGui::Begin("##StatusBar", nullptr, flags))
		{
			ImGui::PopStyleVar(2);
			ImGui::PopStyleColor();
			ImGui::End();
			return;
		}

		// And its text is `type.small`: the bar is metadata, not something to read.
		ImGui::PushFont(nullptr, SmallTextSize());

		// The band the dividers span: inside the bar's padding, so a rule does not touch the
		// window's own edge.
		const ImGuiWindow* barWindow = ImGui::GetCurrentWindow();
		const float dividerTop = barWindow->Pos.y + barWindow->WindowPadding.y;
		const float dividerBottom = barWindow->Pos.y + barWindow->Size.y - barWindow->WindowPadding.y;

		// Section 10.3's five fields, left to right.
		if (m_Frames > 0 && m_FpsTime > 0.0F) m_Fps = static_cast<float>(m_Frames) / m_FpsTime;
		m_FpsTime += deltaTime;
		++m_Frames;
		if (m_FpsTime >= 0.5F)
		{
			m_FpsTime = 0.0F;
			m_Frames = 0;
		}

		EditorContext& context = layer.GetContext();
		ImGui::TextUnformatted(PlayStateName(context.GetPlayState()).c_str());
		// The fields follow one another with a fixed gap rather than sitting at fixed
		// offsets: the scene path and the endpoint are both variable width, and a
		// five-digit port pushed the job count into the endpoint's text.
		DrawFieldDivider(dividerTop, dividerBottom);

		// The path is what the user saved to; `*` is section 10.4.1's dirty flag, and
		// "unsaved" is a scene that was never written to a file at all.
		const std::string scenePath = FileSystem::ToUtf8(context.GetEditScenePath());
		std::string sceneLabel = scenePath.empty() ? std::string("No scene") : scenePath;
		if (context.IsProjectOpen() && context.GetUndoStack().IsDirty()) sceneLabel += " *";
		ImGui::TextUnformatted(sceneLabel.c_str());
		DrawFieldDivider(dividerTop, dividerBottom);

		// The endpoint is what an agent connects to, so the port is here rather than
		// only in the Agent Activity panel; a paused dispatcher is worth saying out
		// loud, because a client that is waiting for an answer needs to know why.
		RpcServer* server = layer.GetRpcServer();
		RpcDispatcher* dispatcher = layer.GetRpcDispatcher();
		if (server != nullptr && server->IsRunning())
		{
			const bool paused = dispatcher != nullptr && dispatcher->IsPaused();
			ImGui::TextUnformatted((
				std::string(paused ? "RPC paused 127.0.0.1:" : "RPC 127.0.0.1:") + std::to_string(static_cast<unsigned>(server->GetPort())))
									   .c_str());
		}
		else
		{
			ImGui::TextDisabled("RPC off");
		}
		DrawFieldDivider(dividerTop, dividerBottom);

		const size_t jobs = layer.GetRunningJobCount();
		ImGui::TextUnformatted((jobs > 0 ? "Jobs: " + std::to_string(jobs) : std::string("Jobs: idle")).c_str());

		ImGui::SameLine(viewport->Size.x - 90.0F);
		ImGui::TextUnformatted((std::to_string(static_cast<int>(m_Fps)) + " FPS").c_str());

		ImGui::PopFont();
		ImGui::End();
		ImGui::PopStyleColor();
		ImGui::PopStyleVar(2);
	}

	void EditorChrome::DrawFileMenu(EditorLayer& layer)
	{
		if (!ImGui::BeginMenu("File")) return;

		EditorContext& context = layer.GetContext();
		const bool projectOpen = context.IsProjectOpen();

		if (ImGui::MenuItem("New Project…"))
		{
			std::snprintf(m_NewProjectName, sizeof(m_NewProjectName), "%s", "New Project");
			// The launcher seeds this while it is drawn, and it is not drawn while a
			// project is open, so a dialog opened from the File menu would otherwise
			// offer an empty directory.
			if (m_NewProjectPath[0] == '\0') CopyToField(DefaultProjectDirectory(), m_NewProjectPath, sizeof(m_NewProjectPath));
			m_OpenNewProject = true;
		}
		if (ImGui::MenuItem("Open Project…", "Ctrl+Shift+O"))
		{
			m_OpenProjectPath[0] = '\0';
			m_OpenOpenProject = true;
		}
		ImGui::Separator();
		// Section 10.3.12 gives Ctrl+S to the scene, so the item that carries the
		// accelerator is the one that runs it. A label that promises a key and a handler
		// that runs something else is worse than no label at all.
		if (ImGui::MenuItem("Save Project", nullptr, false, projectOpen))
		{
			const Result<EditorLayer::SaveProjectResult> saved = layer.SaveProject();
			if (saved.IsOk())
			{
				layer.GetContext().GetUndoStack().MarkSaved();
			}
			else
			{
				WarnFailedValue(layer.GetContext(), "Save Project failed", saved);
			}
		}
		if (ImGui::MenuItem("Close Project", nullptr, false, projectOpen))
		{
			if (!AskBeforeDiscarding(layer, UnsavedAction::CloseProject, SceneLabel(context)))
			{
				WarnFailed(layer.GetContext(), "Close Project failed", layer.CloseProject());
			}
		}
		ImGui::Separator();
		if (ImGui::MenuItem("New Scene", "Ctrl+N", false, projectOpen))
		{
			std::snprintf(m_NewSceneName, sizeof(m_NewSceneName), "%s", "Untitled");
			m_NewSceneTemplate = static_cast<int>(SceneTemplate::Default3D);
			m_OpenNewScene = true;
		}
		if (projectOpen)
		{
			if (ImGui::BeginMenu("Open Scene…"))
			{
				// Every scene the project holds, by the path its metadata names.
				if (EditorAssetManager* assets = context.GetAssetManager(); assets != nullptr)
				{
					for (const auto& [handle, entry] : assets->GetAllMetadata())
					{
						if (entry.Type != AssetType::Scene) continue;
						if (ImGui::MenuItem(entry.Path.c_str(), nullptr, context.GetEditSceneHandle() == handle))
						{
							m_PendingOpenScene = handle;
							if (!AskBeforeDiscarding(layer, UnsavedAction::OpenScene, SceneLabel(context)))
							{
								WarnFailed(layer.GetContext(), "Open Scene failed", layer.OpenScene(handle));
							}
						}
					}
				}
				ImGui::EndMenu();
			}
		}
		if (ImGui::MenuItem("Save Scene", "Ctrl+S", false, projectOpen && context.GetEditScene() != nullptr))
		{
			const Result<AssetHandle> saved = layer.SaveScene();
			if (saved.IsOk())
			{
				layer.GetContext().GetUndoStack().MarkSaved();
				EditorChrome::AnnounceSaved(layer, SceneLabel(context));
			}
			else
			{
				WarnFailedValue(layer.GetContext(), "Save Scene failed", saved);
			}
		}
		if (ImGui::MenuItem("Save Scene As…", "Ctrl+Shift+S", false, projectOpen && context.GetEditScene() != nullptr))
		{
			std::snprintf(m_SaveScenePath, sizeof(m_SaveScenePath), "%s", "Scenes/Copy.scene");
			m_OpenSaveSceneAs = true;
		}
		ImGui::Separator();
		// Section 10.3: Export… is a folder picker for `OutputDir`, then the same job as
		// `export.build` with its defaults. The request is spent by `DrawMenu` rather
		// than here, because the picker's popup belongs to the window that raises it.
		if (ImGui::MenuItem("Export…", nullptr, false, projectOpen)) m_ExportRequested = true;
		ImGui::Separator();
		if (ImGui::MenuItem("Exit")) WarnFailed(layer.GetContext(), "Exit failed", layer.RequestQuit(true));

		ImGui::EndMenu();
	}

	void EditorChrome::DrawEntityMenu(EditorLayer& layer)
	{
		if (!ImGui::BeginMenu("Entity"))
		{
			return;
		}

		EditorContext& context = layer.GetContext();
		Scene* editScene = context.GetEditScene();
		if (editScene == nullptr)
		{
			ImGui::EndMenu();
			return;
		}
		const bool enabled = !context.IsPlaying();

		// Section 10.3: the same items as the hierarchy's create menu, and the entity
		// they create is a child of the active entity when there is one -- which is what
		// "Create Cube" means while a cube's parent is selected.
		const UUID parent = enabled ? context.GetSelection().GetActive() : UUID::Invalid();

		for (uint8_t index = 0; index < static_cast<uint8_t>(BuiltinEntity::Text) + 1; ++index)
		{
			const BuiltinEntity kind = static_cast<BuiltinEntity>(index);
			if (!ImGui::MenuItem(GetBuiltinEntityMenuName(kind).data(), nullptr, false, enabled)) continue;

			const Result<uint64_t> pushed = PushCommand(context,
				CreateScope<CreateEntityCommand>(MakeBuiltinEntityDocument(*editScene, kind, parent), parent, -1), CommandSource::UI);
			WarnFailedValue(layer.GetContext(), "Create failed", pushed);
		}

		ImGui::EndMenu();
	}

	void EditorChrome::DrawViewMenu(EditorLayer& layer)
	{
		if (!ImGui::BeginMenu("View")) return;

		EditorContext& context = layer.GetContext();
		for (EditorPanel* panel : layer.GetPanels())
		{
			if (panel == nullptr) continue;
			ImGui::Checkbox(panel->GetName(), &panel->IsOpen);
		}
		ImGui::Separator();
		if (ImGui::MenuItem("Reset Layout"))
		{
			for (EditorPanel* panel : layer.GetPanels())
			{
				if (panel != nullptr) panel->IsOpen = panel->IsOpenByDefault();
			}
			// Section 10.3: the panels go back to their regions as well as reopening.
			if (ImGuiLayer* imguiLayer = layer.GetImGuiLayer()) imguiLayer->ResetDockLayout();
		}
		ImGui::Separator();
		ImGui::Checkbox("Show Grid", &context.GetSettings().ShowGrid);
		ImGui::Checkbox("Show Icons", &context.GetSettings().ShowIcons);
		// The same setting the preferences panel draws. It reads on `ShowAllColliders`
		// every frame (10-Editor.md section 10.3.1), so it takes effect without an apply.
		ImGui::Checkbox("Show Colliders", &context.GetSettings().ShowColliders);

		ImGui::EndMenu();
	}

	void EditorChrome::DrawPlayMenu(EditorLayer& layer)
	{
		if (!ImGui::BeginMenu("Play")) return;

		EditorContext& context = layer.GetContext();
		const bool playing = context.IsPlaying();

		if (ImGui::MenuItem(playing ? "Stop" : "Play", "Ctrl+P"))
		{
			const Result<void> result = playing ? layer.StopPlay() : layer.StartPlay(context.GetPlayOptions());
			WarnFailed(layer.GetContext(), playing ? "Stop failed" : "Play failed", result);
		}
		if (ImGui::MenuItem(playing && context.GetPlayState() == PlayState::Paused ? "Resume" : "Pause", "Ctrl+Shift+P", false, playing))
		{
			const Result<void> result = context.GetPlayState() == PlayState::Paused ? layer.ResumePlay() : layer.PausePlay();
			WarnFailed(layer.GetContext(), "Pause failed", result);
		}
		if (ImGui::MenuItem("Step", "F6", false, true)) WarnFailed(layer.GetContext(), "Step failed", layer.StepPlay(1));
		ImGui::Separator();
		// Section 10.5.2: Simulate and Deterministic are options the next session
		// starts with; the toolbar of 10.3.1 offers the same two.
		PlaySessionOptions options = context.GetPlayOptions();
		if (ImGui::MenuItem("Simulate", nullptr, options.Simulate))
		{
			options.Simulate = !options.Simulate;
			context.SetPlayOptions(options);
		}
		if (ImGui::MenuItem("Deterministic", nullptr, options.Deterministic))
		{
			options.Deterministic = !options.Deterministic;
			context.SetPlayOptions(options);
		}
		ImGui::Separator();
		// Section 10.3.1's play-mode gate, which the viewport's toolbar offers as a
		// button while a session runs. It is here too so that it can be turned on before
		// the session starts: what the grid, the icons, the outline, section 6.12.4's
		// wireframes and the stats overlay are is the editor's, and an exported game
		// draws none of them.
		if (ImGui::MenuItem("Editor Overlays in Play", nullptr, context.GetSettings().ShowEditorOverlaysInPlay))
		{
			context.GetSettings().ShowEditorOverlaysInPlay = !context.GetSettings().ShowEditorOverlaysInPlay;
		}

		ImGui::EndMenu();
	}

	void EditorChrome::DrawHelpMenu(EditorLayer& layer)
	{
		if (!ImGui::BeginMenu("Help")) return;

		// Section 10.3.10's two "open this folder" items. The documentation one is
		// greyed rather than hidden when the build ships no documentation: a menu item
		// that cannot act says so where the user is about to click it.
		const std::filesystem::path docs = EditorFolders::DocumentationFolder();
		if (!docs.empty())
		{
			if (ImGui::MenuItem("Open Documentation Folder"))
			{
				WarnFailed(layer.GetContext(), "Documentation folder", PlatformUtils::OpenWithDefaultApplication(docs));
			}
		}
		else if (ImGui::MenuItem("Open Documentation Folder", nullptr, false, false))
		{
		}
		if (ImGui::IsItemHovered() && docs.empty()) ImGui::SetTooltip("No documentation folder is installed with this build");

		const std::filesystem::path logs = EditorFolders::LogsFolder();
		if (ImGui::MenuItem("Open Logs Folder"))
		{
			// Created here rather than at start-up: a first run has written no log yet,
			// and the item should still open somewhere.
			const Result<void> created = FileSystem::CreateDirectories(logs);
			if (created.IsError())
			{
				WarnFailed(layer.GetContext(), "Logs folder", created);
			}
			else
			{
				WarnFailed(layer.GetContext(), "Logs folder", PlatformUtils::OpenWithDefaultApplication(logs));
			}
		}
		ImGui::Separator();
		if (ImGui::MenuItem("About")) m_OpenAbout = true;
		ImGui::EndMenu();
	}

	// One path field with its picker beside it (section 10.3.11): the label's own field
	// and a button that opens the folder dialog over it. Drawn on the line under the
	// field so a modal dialog keeps its width.
	// One labelled row: the label, the field taking whatever is left, and the button.
	// A table rather than SameLine, because the label column has to line up between the
	// rows of a dialog and a field's own width does not do that.
	void EditorChrome::DrawPathField(const char* id, const char* label, char* field, size_t capacity, EditorLayer& layer, PickerOwner owner,
		bool forNewProject, bool withBrowse)
	{
		if (!ImGui::BeginTable(id, 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoHostExtendX | ImGuiTableFlags_NoPadInnerX))
		{
			return;
		}
		ImGui::TableSetupColumn(nullptr, ImGuiTableColumnFlags_WidthFixed, 84.0F);
		ImGui::TableSetupColumn(nullptr, ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn(nullptr, ImGuiTableColumnFlags_WidthFixed, 86.0F);
		// No header row: every label is empty, and a header of empty cells drew a grey
		// strip across the launcher above each field. The label of the row is in the
		// first column, where a person reads it.
		ImGui::TableNextRow();

		ImGui::TableSetColumnIndex(0);
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(label);
		ImGui::TableSetColumnIndex(1);
		ImGui::SetNextItemWidth(-1.0F);
		ImGui::InputText(("##" + std::string(id)).c_str(), field, capacity);
		ImGui::TableSetColumnIndex(2);
		if (withBrowse)
		{
			if (ImGui::Button("Browse…", ImVec2(-1.0F, 0.0F))) PickFolder(layer, owner, forNewProject);
		}
		// The last cell stays empty when there is no Browse button: the table's fixed
		// columns keep the row above it in line, and moving the cursor past the end of
		// the window from inside it is the one thing Dear ImGui refuses -- it asserts
		// that the code grew the window's boundaries without submitting an item, which
		// took the whole editor down on the launcher.
		ImGui::EndTable();
	}

	// Section 10.3.11's folder picker, both halves of it. The platform's dialog when the
	// platform has one -- it blocks, and it is the dialog a person on a desktop expects
	// -- and the editor's own browser when it does not.
	void EditorChrome::PickFolder(EditorLayer& layer, PickerOwner owner, bool forNewProject)
	{
		m_PickingForNewProject = forNewProject;
		m_PickerOwner = owner;
		const std::filesystem::path start =
			forNewProject ? FileSystem::FromUtf8(m_NewProjectPath) : FileSystem::FromUtf8(m_OpenProjectPath);
		ImGuiLayer* ui = layer.GetImGuiLayer();
		std::filesystem::path picked;
		if (ui != nullptr && ui->TryPickNativeFolder("Choose a folder", start, picked))
		{
			if (forNewProject)
				CopyToField(picked, m_NewProjectPath, sizeof(m_NewProjectPath));
			else
				CopyToField(picked, m_OpenProjectPath, sizeof(m_OpenProjectPath));
			return;
		}
		m_PickerUp = true;
		m_FolderBrowser.Open(start);
	}

	// Where File > Export starts the picker: the project's own Build directory when it
	// exists and the project directory when it does not, which is where a first export
	// is going to land anyway.
	std::filesystem::path EditorChrome::DefaultExportDirectory(EditorContext& context)
	{
		Editor::Project* project = context.GetActiveProject();
		if (project == nullptr) return {};
		const std::filesystem::path build = project->GetDirectory() / "Build";
		if (std::filesystem::is_directory(build)) return build;
		return project->GetDirectory();
	}

	// Section 11.4.20's `export.build`, submitted through the same dispatcher an agent
	// uses, so a build started from the menu is refused with `Busy` while another one is
	// running rather than queued behind it.
	void EditorChrome::StartExport(EditorLayer& layer, const std::filesystem::path& outputDirectory)
	{
		PollExportAnswer(layer);

		EditorContext& context = layer.GetContext();
		if (context.GetActiveProject() == nullptr)
		{
			WarnFailed(layer.GetContext(), "Export failed", MakeError(ErrorCode::InvalidState, "no project is open"));
			return;
		}

		Json::Document params = Json::Document::object();
		if (!outputDirectory.empty()) params["OutputDir"] = FileSystem::ToUtf8(std::filesystem::absolute(outputDirectory));

		PendingRequest request;
		request.Id = Json::Document(static_cast<int64_t>(++m_ExportRequestIds));
		request.Method = "export.build";
		request.Params = std::move(params);
		request.ClientName = "editor-menu";
		request.Deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(RpcDispatcher::DefaultTimeoutMs);
		m_ExportAnswer = layer.GetRpcDispatcher()->Enqueue(std::move(request));
		m_ExportPending = true;
	}

	// Two frames of waiting, both of them quiet. The reply to `export.build` arrives a
	// frame or two later on the main thread's own queue, and the job then runs for as
	// long as the cook takes. Neither is polled by anything else in a windowed editor --
	// an agent asks -- so the menu is the only one who would notice an export that died
	// in validation, which is exactly what happened the first time this was tried.
	void EditorChrome::PollExportAnswer(EditorLayer& layer)
	{
		EditorContext& context = layer.GetContext();

		if (!m_ExportJobId.empty())
		{
			for (const JobRecord* record : context.GetJobs().List(true))
			{
				if (record->Id.ToString() != m_ExportJobId) continue;
				if (!record->IsFinished()) return;
				m_ExportJobId.clear();
				if (record->State == JobState::Failed)
				{
					WarnFailed(layer.GetContext(), "Export failed", MakeError(ErrorCode::InvalidState, "{}", record->Error.Message));
					return;
				}
				std::string package;
				if (record->Result.contains("PackagePath") && record->Result["PackagePath"].is_string())
					package = record->Result["PackagePath"].get<std::string>();
				BS_CORE_INFO("Export finished: {}", package);
				return;
			}
			// The record is gone from the list: the manager keeps finished jobs, so a
			// record it no longer knows about is not one to wait for.
			m_ExportJobId.clear();
			return;
		}

		if (!m_ExportPending) return;
		if (m_ExportAnswer.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
		m_ExportPending = false;

		const Json::Document response = m_ExportAnswer.get();
		m_ExportAnswer = {};
		if (response.contains("error"))
		{
			const Json::Document& error = response["error"];
			std::string message = "an export could not be started";
			if (error.contains("message") && error["message"].is_string()) message = error["message"].get<std::string>();
			WarnFailed(layer.GetContext(), "Export failed", MakeError(ErrorCode::InvalidState, "{}", message));
			return;
		}

		if (response.contains("result") && response["result"].contains("JobID") && response["result"]["JobID"].is_string())
			m_ExportJobId = response["result"]["JobID"].get<std::string>();
		BS_CORE_INFO("Export job {} started from the File menu", m_ExportJobId);
	}

	// Draws the picker while it is open and answers for whoever raised it. Every window
	// that can raise it calls this once a frame; only the window that raised it draws it,
	// because the popup belongs to that window and a second window drawing the same
	// browser would raise a second popup with an id of its own.
	void EditorChrome::DrawFolderPicker(EditorLayer& layer, PickerOwner owner)
	{
		if (owner != m_PickerOwner || !m_PickerUp) return;
		if (!m_FolderBrowser.IsOpen())
		{
			m_PickerUp = false;
			return;
		}
		m_FolderBrowser.Draw(layer.GetContext().GetIcons());
		std::filesystem::path picked;
		if (!m_FolderBrowser.TakeResult(picked)) return;
		m_PickerUp = false;
		if (owner == PickerOwner::Export)
		{
			StartExport(layer, picked);
			return;
		}
		if (m_PickingForNewProject)
			CopyToField(picked, m_NewProjectPath, sizeof(m_NewProjectPath));
		else
			CopyToField(picked, m_OpenProjectPath, sizeof(m_OpenProjectPath));
	}

	void EditorChrome::SpendDialogRequest(const char* popupId, bool& requested)
	{
		if (!requested) return;
		requested = false;
		ImGui::OpenPopup(popupId);
	}

	void EditorChrome::DrawNewProjectDialog(EditorLayer& layer)
	{
		SpendDialogRequest(NewProjectDialog, m_OpenNewProject);
		if (!ImGui::BeginPopupModal(NewProjectDialog, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
		CloseModalOnEscape();

		DrawPathField("DlgNewName", "Name", m_NewProjectName, sizeof(m_NewProjectName), layer, PickerOwner::NewProject, true, false);
		DrawPathField(
			"DlgNewDirectory", "Directory", m_NewProjectPath, sizeof(m_NewProjectPath), layer, PickerOwner::NewProject, true, true);
		ImGui::TextDisabled("The project is created under that directory.");

		if (ImGui::Button("Create", ImVec2(120.0F, 0.0F)))
		{
			std::filesystem::path directory = FileSystem::FromUtf8(m_NewProjectPath);
			// An empty field means "here", which is what a user who only typed a name
			// expects.
			if (directory.empty()) directory = DefaultProjectDirectory();
			const Result<void> created = layer.NewProject(directory, m_NewProjectName);
			if (created.IsOk()) ImGui::CloseCurrentPopup();
			WarnFailed(layer.GetContext(), "New Project failed", created);
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel", ImVec2(120.0F, 0.0F))) ImGui::CloseCurrentPopup();

		DrawFolderPicker(layer, PickerOwner::NewProject);

		ImGui::EndPopup();
	}

	void EditorChrome::DrawOpenProjectDialog(EditorLayer& layer)
	{
		SpendDialogRequest(OpenProjectDialog, m_OpenOpenProject);
		if (!ImGui::BeginPopupModal(OpenProjectDialog, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
		CloseModalOnEscape();

		DrawPathField(
			"DlgOpenProject", "Project", m_OpenProjectPath, sizeof(m_OpenProjectPath), layer, PickerOwner::OpenProject, false, true);
		ImGui::TextDisabled("A .bsproj file, or the folder that holds one.");
		// Section 10.3.11 asks for a .bsproj file dialog. A folder answers the same
		// question -- OpenProject takes the folder that holds one -- and it is the half
		// that works with no desktop, so the button opens the folder picker.

		if (ImGui::Button("Open", ImVec2(120.0F, 0.0F)))
		{
			const Result<void> opened = layer.OpenProject(FileSystem::FromUtf8(m_OpenProjectPath));
			if (opened.IsOk()) ImGui::CloseCurrentPopup();
			WarnFailed(layer.GetContext(), "Open Project failed", opened);
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel", ImVec2(120.0F, 0.0F))) ImGui::CloseCurrentPopup();

		DrawFolderPicker(layer, PickerOwner::OpenProject);

		ImGui::EndPopup();
	}

	// Section 10.3.12's Ctrl+O: the project's scenes, one row each. A menu item drawn
	// outside a menu is a row that answers a click and can carry the same tick the File
	// menu's submenu puts beside the scene that is open, so the dialog says what the
	// submenu says without a second widget to keep in step.
	void EditorChrome::DrawOpenSceneDialog(EditorLayer& layer)
	{
		SpendDialogRequest(OpenSceneDialog, m_OpenOpenScene);
		if (!ImGui::BeginPopupModal(OpenSceneDialog, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
		CloseModalOnEscape();

		EditorContext& context = layer.GetContext();
		EditorAssetManager* assets = context.GetAssetManager();
		bool any = false;
		if (assets != nullptr)
		{
			for (const auto& [handle, entry] : assets->GetAllMetadata())
			{
				if (entry.Type != AssetType::Scene) continue;
				any = true;
				const bool current = context.GetEditSceneHandle() == handle;
				if (ImGui::MenuItem(entry.Path.c_str(), nullptr, current))
				{
					m_PendingOpenScene = handle;
					// Section 10.6.3: a dirty scene is asked first, and the open waits for
					// the answer. Either way the dialog is done with this frame, and the
					// popup is ended below -- a return from here would leave it open.
					if (!AskBeforeDiscarding(layer, UnsavedAction::OpenScene, SceneLabel(context)))
					{
						WarnFailed(layer.GetContext(), "Open Scene failed", layer.OpenScene(handle));
					}
					ImGui::CloseCurrentPopup();
					break;
				}
			}
		}
		if (!any) ImGui::TextDisabled("This project holds no scenes yet.");

		if (ImGui::Button("Cancel", ImVec2(120.0F, 0.0F))) ImGui::CloseCurrentPopup();

		ImGui::EndPopup();
	}

	void EditorChrome::DrawNewSceneDialog(EditorLayer& layer)
	{
		SpendDialogRequest(NewSceneDialog, m_OpenNewScene);
		if (!ImGui::BeginPopupModal(NewSceneDialog, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
		CloseModalOnEscape();

		ImGui::SetNextItemWidth(280.0F);
		ImGui::InputText("Scene name", m_NewSceneName, sizeof(m_NewSceneName));
		ImGui::SetNextItemWidth(280.0F);
		ImGui::Combo("Template", &m_NewSceneTemplate, "Empty\0Default 3D\0");

		if (ImGui::Button("Create", ImVec2(120.0F, 0.0F)))
		{
			const std::string path = "Scenes/" + std::string(m_NewSceneName) + ".scene";
			m_PendingNewScenePath = path;
			m_PendingNewSceneTemplate = m_NewSceneTemplate;
			// Section 10.6.3: a new scene throws the unsaved one away, so a dirty editor is
			// asked first and the new scene waits for the answer. Asking and not asking both
			// end the popup below; a return from here would leave it open.
			if (AskBeforeDiscarding(layer, UnsavedAction::NewScene, SceneLabel(layer.GetContext())))
			{
				ImGui::CloseCurrentPopup();
			}
			else
			{
				const Result<AssetHandle> created = layer.NewScene(path, static_cast<SceneTemplate>(m_NewSceneTemplate), true, false);
				if (created.IsOk())
					ImGui::CloseCurrentPopup();
				else
					WarnFailedValue(layer.GetContext(), "New Scene failed", created);
			}
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel", ImVec2(120.0F, 0.0F))) ImGui::CloseCurrentPopup();

		ImGui::EndPopup();
	}

	void EditorChrome::DrawSaveSceneAsDialog(EditorLayer& layer)
	{
		SpendDialogRequest(SaveSceneAsDialog, m_OpenSaveSceneAs);
		if (!ImGui::BeginPopupModal(SaveSceneAsDialog, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
		CloseModalOnEscape();

		ImGui::SetNextItemWidth(280.0F);
		ImGui::InputText("Path", m_SaveScenePath, sizeof(m_SaveScenePath));
		ImGui::TextDisabled("Assets-relative, and it must end in .scene.");

		if (ImGui::Button("Save As", ImVec2(120.0F, 0.0F)))
		{
			const Result<AssetHandle> saved = layer.SaveScene(m_SaveScenePath);
			if (saved.IsOk())
			{
				layer.GetContext().GetUndoStack().MarkSaved();
				EditorChrome::AnnounceSaved(layer, FileSystem::ToUtf8(std::filesystem::path(m_SaveScenePath).filename()));
				ImGui::CloseCurrentPopup();
			}
			else
			{
				WarnFailedValue(layer.GetContext(), "Save Scene As failed", saved);
			}
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel", ImVec2(120.0F, 0.0F))) ImGui::CloseCurrentPopup();

		ImGui::EndPopup();
	}

	std::string EditorChrome::SceneLabel(const EditorContext& context)
	{
		// The same name the window-close prompt names (section 10.6.3): the file's name
		// when the scene came from one, the scene's own name otherwise.
		if (!context.GetEditScenePath().empty()) return FileSystem::ToUtf8(context.GetEditScenePath().filename());
		const Scene* scene = context.GetEditScene();
		return scene != nullptr ? scene->GetName() : "the scene";
	}

	bool EditorChrome::AskBeforeDiscarding(EditorLayer& layer, const UnsavedAction action, const std::string& sceneName)
	{
		// Section 10.6.3 asks only a windowed editor with unsaved changes; everywhere else
		// the caller runs the action and lets the layer's own refusal answer.
		EditorContext& context = layer.GetContext();
		if (layer.GetImGuiLayer() == nullptr || !context.GetUndoStack().IsDirty()) return false;
		m_Unsaved.Request(sceneName, action);
		return true;
	}

	void EditorChrome::DrawUnsavedChanges(EditorLayer& layer)
	{
		if (!m_Unsaved.IsShowing()) return;

		// A window rather than one of the menu's popups: the event that raises this
		// prompt does not come from a menu, and a popup belongs to the window that
		// opens it. It is centred, unfocused-around and cannot be collapsed.
		ImGui::SetNextWindowPos(
			ImVec2(ImGui::GetIO().DisplaySize.x * 0.5F, ImGui::GetIO().DisplaySize.y * 0.45F), ImGuiCond_FirstUseEver, ImVec2(0.5F, 0.5F));
		if (!ImGui::Begin(UnsavedDialog, nullptr,
				ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
					ImGuiWindowFlags_NoFocusOnAppearing))
		{
			ImGui::End();
			return;
		}

		const std::string question = "Save changes to '" + m_Unsaved.SceneName() + "'?";
		ImGui::TextUnformatted(question.c_str());
		ImGui::Spacing();

		const bool save = ImGui::Button("Save", ImVec2(120.0F, 0.0F));
		ImGui::SameLine();
		const bool discard = ImGui::Button("Don't Save", ImVec2(120.0F, 0.0F));
		ImGui::SameLine();
		const bool cancel = ImGui::Button("Cancel", ImVec2(120.0F, 0.0F));

		if (save)
		{
			const Result<AssetHandle> saved = layer.SaveScene();
			if (saved.IsOk())
			{
				const UnsavedAction action = m_Unsaved.Action();
				m_Unsaved.AnswerWith(UnsavedAnswer::Save);
				RunPendingAction(layer, action);
			}
			else
			{
				// Section 10.6.3: a save that fails shows its error and cancels the
				// action, so the work is still here when the user tries again.
				BS_CORE_WARN_TAG("Editor", "{}", saved.GetError().Message);
				m_Unsaved.Dismiss();
			}
		}
		else if (discard)
		{
			const UnsavedAction action = m_Unsaved.Action();
			m_Unsaved.AnswerWith(UnsavedAnswer::DontSave);
			RunPendingAction(layer, action);
		}
		else if (cancel || ImGui::IsKeyPressed(ImGuiKey_Escape))
		{
			// Escape is Cancel, the answer every other dialog of the editor gives to the
			// same key. It is a window rather than a modal, so ImGui would not do it here
			// either: only a non-modal popup closes on Escape by itself.
			m_Unsaved.Dismiss();
		}

		ImGui::End();
	}

	void EditorChrome::RunPendingAction(EditorLayer& layer, const UnsavedAction action)
	{
		// What the prompt was raised for. Force is true because the user just answered the
		// question the refusal asks (section 10.6.3): the layer's own rule stays the one
		// that decides, and this only says the changes may go.
		switch (action)
		{
			case UnsavedAction::OpenScene:
				WarnFailed(layer.GetContext(), "Open Scene failed", layer.OpenScene(m_PendingOpenScene, true));
				break;
			case UnsavedAction::NewScene:
				WarnFailedValue(layer.GetContext(), "New Scene failed",
					layer.NewScene(m_PendingNewScenePath, static_cast<SceneTemplate>(m_PendingNewSceneTemplate), true, true));
				break;
			case UnsavedAction::CloseProject:
				WarnFailed(layer.GetContext(), "Close Project failed", layer.CloseProject(true));
				break;
			case UnsavedAction::Quit:
			{
				const Result<void> quit = layer.RequestQuit(true);
				if (quit.IsError()) BS_CORE_WARN_TAG("Editor", "{}", quit.GetError().Message);
				break;
			}
		}
	}

	void EditorChrome::DrawAboutDialog()
	{
		SpendDialogRequest(AboutDialog, m_OpenAbout);
		if (!ImGui::BeginPopupModal(AboutDialog, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
		CloseModalOnEscape();

		ImGui::TextUnformatted("Basalt Editor");
		ImGui::TextUnformatted((std::string("Basalt ") + EngineVersionString + " editor").c_str());
		ImGui::Separator();
		ImGui::TextUnformatted("A C++20 3D game engine: NVRHI on Vulkan, Jolt physics, Lua 5.4.");
		ImGui::Spacing();
		if (ImGui::Button("Close", ImVec2(120.0F, 0.0F))) ImGui::CloseCurrentPopup();

		ImGui::EndPopup();
	}
} // namespace Basalt::Editor
