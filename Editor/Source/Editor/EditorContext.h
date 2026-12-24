// EditorContext, docs/design/10-Editor.md section 10.1.2: the single editor
// state object, owned by EditorLayer. Panels, commands and RPC handlers take an
// `EditorContext&` and never own editor state.
//
// M4.3 delivers the two fields the asset work needs, `ActiveProject` and
// `AssetManager`, plus `IsProjectOpen`. M9.2 adds `EditScene` and the undo
// stack the commands run on; M9.3 adds the selection the panels drive. The play
// the gizmo, the settings, the command registry, the jobs and the RPC dispatcher
// arrive with the editor milestones that first use them; see the NOTE comments.
// M9.5 adds the editor camera.

#pragma once

#include "AssetPipeline/EditorAssetManager.h"
#include "AssetPipeline/ThumbnailCache.h"
#include "Basalt/Audio/AudioEngine.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Clock.h"
#include "Basalt/Core/Input.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Core/Window.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Platform/FileWatcher.h"
#include "Basalt/Scene/RuntimeSession.h"
#include "Commands/UndoStack.h"
#include "EditorCamera.h"
#include "EditorSettings.h"
#include "Events/EditorEvents.h"
#include "ImGui/EditorIcons.h"
#include "ImGui/ToastStack.h"
#include "Jobs/JobManager.h"
#include "PlaySession.h"
#include "Project/Project.h"
#include "Selection.h"

#include <imgui.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;
	class Scene;
	class ThreadPool;
} // namespace Basalt

namespace Basalt::Editor
{
	// Section 11.6's registry. The short name is what the context and the handlers use.
	using Jobs = JobManager;

	class CommandRegistry;
	class ImGuiLayer;

	class EditorContext
	{
	public:
		// The context does not own the pool or the device; the application that
		// created them outlives it. `device` may be null under --null-gpu
		// (01-Architecture.md section 1.7).
		// `imguiLayer` is what section 10.3.5's thumbnails are drawn through: the
		// backend turns an engine texture into an ImTextureID and nothing else can.
		// Null under --null-gpu, where no panel shows an image.
		// `headless` decides whether the audio engine opens a device (08 section
		// 8.1.3). Tests construct the context without an Application, so it is a
		// parameter rather than an Application lookup; the editor layer passes the
		// application's own specification.
		// `window` is the editor's own window, which section 10.2.2's `Settings.Rendering`
		// writes: VSync is the window's, and section 6.2.6's device recreates the swapchain
		// when it sees the window's state move. Null in a test that has no window.
		EditorContext(ThreadPool& pool, GraphicsDevice* device, ImGuiLayer* imguiLayer = nullptr, VirtualFileSystem* fileSystem = nullptr,
			bool headless = true, Window* window = nullptr);
		~EditorContext();

		EditorContext(const EditorContext&) = delete;
		EditorContext& operator=(const EditorContext&) = delete;

		// Section 10.1.2's `ActiveProject` and `AssetManager`. EditorLayer's
		// project operations are the only writers.
		void SetActiveProject(Ref<Project> project, Scope<EditorAssetManager> assets);

		// Drops both: the asset manager first, then the project it reads from.
		void ClearActiveProject();

		// Section 11.2.1's `EditorContext::Commands`: every command this build
		// registered, immutable after start-up. EditorLayer owns the registry and
		// outlives every handler, so this is non-owning; it is null only before the
		// layer's OnAttach has run.
		void SetCommandRegistry(CommandRegistry* registry) { m_Commands = registry; }
		[[nodiscard]] CommandRegistry* GetCommandRegistry() const { return m_Commands; }

		// Section 11.3.1's content scale: physical pixels per logical one, measured by
		// the viewport while it draws (11-AgentControl.md 11.3.1). It is 1 in a headless
		// editor, which is every editor that answers over RPC before the first frame.
		void SetContentScale(float scale) { m_ContentScale = scale > 0.0f ? scale : 1.0f; }
		[[nodiscard]] float GetContentScale() const { return m_ContentScale; }

		// Section 4.7 step 1: starts the project's file watcher over its
		// `Assets/` directory with the section 3.8.5 poll and debounce. `clock`
		// drives both, and null means the process steady clock; a test drives the
		// debounce with the FakeClock of 13-Testing.md section 13.2.5. Calling
		// this twice without StopFileWatcher in between restarts the watcher.
		void StartFileWatcher(const IClock* clock = nullptr);
		void StopFileWatcher();

		// Null when no project is open or the watcher is not running.
		FileWatcher* GetFileWatcher() const { return m_FileWatcher.get(); }

		bool IsProjectOpen() const { return m_Project != nullptr; }

		// Section 10.1.2's `EditScene`: the scene the commands edit. OpenProject
		// creates it and CloseProject drops it (10-Editor.md section 10.2); a null
		// scene means no scene is open and every command fails with InvalidState.
		// NOTE (M9.8): `EditSceneHandle` and `EditScenePath` join it when projects
		// and scene files arrive.
		void SetEditScene(Ref<Scene> scene);

		Scene* GetEditScene();
		const Scene* GetEditScene() const;

		// The context's own reference to the edit scene, for a caller that copies it
		// -- the play session of section 10.5.2 step 4 -- rather than editing through
		// it. Scene::Copy takes the reference, not the scene.
		[[nodiscard]] Ref<Scene> GetEditSceneRef() const { return m_EditScene; }

		// Section 10.1.2's `EditSceneHandle` and `EditScenePath`: the asset the edit
		// scene is, and its assets-relative path. Handle 0 and an empty path mean a
		// scene that has never been saved. EditorLayer's scene operations are the only
		// writers.
		void SetEditSceneIdentity(AssetHandle handle, std::filesystem::path path);

		[[nodiscard]] AssetHandle GetEditSceneHandle() const { return m_EditSceneHandle; }
		// Assets-relative; empty when the scene has never been saved.
		[[nodiscard]] const std::filesystem::path& GetEditScenePath() const { return m_EditScenePath; }

		// Section 10.1.2's `Camera`: the editor camera of section 10.3.13, which the
		// viewport renders with in Edit. Its pose is saved per scene with the editor
		// state (section 10.7.2), which arrives with the projects.
		EditorCamera& GetCamera() { return m_Camera; }

		// Section 10.1.2's `Settings` and `Gizmo`: the editor's own preferences of
		// section 10.7.1. OpenProject reads them from the project's
		// `.basalt/EditorSettings.json`, so they are the defaults until one is open,
		// and the View menu and the gizmo toolbar write them.
		EditorSettings& GetSettings() { return m_Settings; }
		const EditorSettings& GetSettings() const { return m_Settings; }
		GizmoState& GetGizmo() { return m_Settings.Gizmo; }
		const GizmoState& GetGizmo() const { return m_Settings.Gizmo; }

		// --- Play mode (sections 10.1.2 and 10.5) ---
		//
		// The context holds the state; EditorLayer owns the transitions, because they
		// reach the scene's runtime and the panels. The running scene itself is not
		// the context's: 09-Scripting.md section 9.3.1 gives it to the play session,
		// which owns it and the session's VM together, and section 10.5.2 step 4's copy
		// is what that session is started with. `RuntimeScene` is non-null only while
		// the state is not Edit.

		// Section 10.5.2 step 4: the session the run belongs to, or null in Edit.
		// EditorLayer's play operations are the only writers, as with the project and
		// the edit scene; passing null ends the session, which stops its scene and its
		// VM.
		void SetPlaySession(std::unique_ptr<RuntimeSession> session) { m_Session = std::move(session); }
		[[nodiscard]] RuntimeSession* GetSession() const { return m_Session.get(); }

		// Section 10.5.2's transitions write this; EditorLayer's play operations are
		// the only writers, as with the project and the edit scene.
		void SetPlayState(PlayState state) { m_PlayState = state; }
		void SetPlayOptions(const PlaySessionOptions& options) { m_PlayOptions = options; }

		PlayState GetPlayState() const { return m_PlayState; }
		bool IsPlaying() const { return m_PlayState != PlayState::Edit; }
		const PlaySessionOptions& GetPlayOptions() const { return m_PlayOptions; }

		// Section 10.1.2's `RuntimeScene`: null in Edit. The session owns it, so this
		// hands out a reference the caller does not keep.
		[[nodiscard]] Ref<Scene> GetRuntimeScene() const { return m_Session != nullptr ? m_Session->GetSceneRef() : nullptr; }

		// Section 10.1.2's `GetActiveScene`: the runtime scene while playing, the
		// edit scene otherwise. This is the scene every view renders.
		Scene* GetActiveScene();
		const Scene* GetActiveScene() const;

		// Section 10.1.2's `GetScene(SceneContext)`. `Play` asserts: an RPC handler
		// checks the state first and returns InvalidState instead.
		Scene* GetScene(SceneContext context);
		const Scene* GetScene(SceneContext context) const;

		// Section 10.5.2's `PendingStepFrames`: how many runtime frames the next
		// frames still owe while Paused. EditorLayer::StepPlay adds to it and the
		// frame's scene update takes one away.
		size_t GetPendingStepFrames() const { return m_PendingStepFrames; }
		void SetPendingStepFrames(size_t frames) { m_PendingStepFrames = frames; }

		// Section 11.4.11: an injected event that releases a key, button or action the
		// session has already pressed. `input.key` and its relatives inject the press
		// and answer at once -- they do not advance frames -- so the release waits here
		// for the frame the caller asked for and EditorLayer injects it after that
		// frame's scene update. A session that stops drops them: nothing is left to
		// release them in.
		struct InputRelease
		{
			InjectedEvent Event;
			// The session frame the event applies at; 0 means "as soon as the next
			// frame is simulated".
			uint64_t Frame = 0;
		};

		std::vector<InputRelease>& GetPendingInput() { return m_PendingInput; }
		const std::vector<InputRelease>& GetPendingInput() const { return m_PendingInput; }

		// Section 10.4: the undo stack of this editor. Main thread only, like the
		// rest of the context.
		UndoStack& GetUndoStack() { return m_Undo; }

		// Section 10.1.2's `EditorSelection`. The panels own it: the hierarchy
		// selects, the inspector edits, and nothing about it is undoable.
		Selection& GetSelection() { return m_Selection; }
		const Selection& GetSelection() const { return m_Selection; }

		// Null when no project is open.
		const Project* GetActiveProject() const { return m_Project.get(); }
		// The same project, writable: SaveProject of section 10.1.2 rewrites the
		// `.bsproj` through it. The context owns the project, and only the layer that
		// owns the context writes it.
		Project* GetActiveProject() { return m_Project.get(); }

		// Null when no project is open.
		EditorAssetManager* GetAssetManager() const { return m_Assets.get(); }

		GraphicsDevice* GetDevice() const { return m_Device; }
		// Null under --null-gpu.
		ImGuiLayer* GetImGuiLayer() const { return m_ImGuiLayer; }
		// The engine scheme (`engine://`), which the editor's own resources are read
		// through: the icon textures of 06-Renderer.md section 6.12.4, and the fonts
		// through the ImGui layer. Set once by EditorLayer, which does not outlive the
		// application that owns it; null in a fixture that has no file system.
		VirtualFileSystem* GetFileSystem() const { return m_FileSystem; }
		ThreadPool& GetThreadPool() { return m_Pool; }

		// Section 11.6's jobs: the ids `asset.import`, `job.wait` and the rest answer
		// with. Owned here because a job's work reaches the asset manager and the
		// project, and both live and die with the context.
		Jobs& GetJobs() { return *m_Jobs; }
		const Jobs& GetJobs() const { return *m_Jobs; }

		// Section 11.4.17's event bus: what has happened in the editor, kept long
		// enough for an agent that was not connected at the time to ask afterwards.
		// Owned here because its life is the editor's, like the jobs'.
		EditorEvents& GetEvents() { return *m_Events; }
		const EditorEvents& GetEvents() const { return *m_Events; }

		// Section 10.3.6's Console Clear, over RPC: every record at or below this
		// sequence is hidden from the panel. `log.poll` reads the log's own ring and is
		// unaffected, which is the whole point of hiding rather than clearing.
		uint64_t GetConsoleClearedThrough() const { return m_ConsoleClearedThrough; }
		void SetConsoleClearedThrough(uint64_t sequence) { m_ConsoleClearedThrough = sequence; }

		// Section 10.3.5's thumbnail cache, owned here because its life is the
		// editor's: SetActiveProject points it at the new project's
		// `Cache/Thumbnails` and ClearActiveProject empties it.
		ThumbnailCache& GetThumbnails() { return *m_Thumbnails; }

		// 08-Audio.md sections 8.1 and 8.9: the editor's one audio engine, created with
		// the context and headless when the editor is headless. Updated once per frame
		// by the layer; every entry point of 08-Audio.md section 8.8 survives a failed
		// initialization, so this is only null before the constructor ran.
		AudioEngine* GetAudioEngine() const { return m_Audio.get(); }

		// 08-Audio.md section 8.7's three group volumes, applied to the running engine
		// without touching it: dragging a volume in the Project Settings panel is heard
		// on the next frame. `SetProjectSettingsCommand` calls this for the panel and the
		// RPC alike, so both paths give the engine one answer.
		void ApplyProjectAudioVolumes(const AudioProjectSettings& settings);

		// The editor's window, or null when there is none. Section 10.2.2's
		// `Settings.Rendering.VSync` is written here rather than read out of the
		// application, so a test can hand the context a window and watch the setting land.
		[[nodiscard]] Window* GetWindow() const { return m_Window; }

		// The rest of section 8.7, which 08-Audio.md section 8.1.2 fixes at Initialize:
		// the sample rate and the one-shot voice count cost a re-initialisation, so this
		// runs at the moments a user asks for something -- a project opens or closes, a
		// play session starts -- and never on a drag. A preview in flight goes with the
		// engine it plays in.
		void ReconfigureAudio(const AudioProjectSettings& settings);

		// 08-Audio.md section 8.9's content browser preview: one dedicated sound, 2D,
		// in the Master group. Starting a preview stops the one before it; the content
		// browser calls StopClipPreview when the selection moves to another asset.
		void StartClipPreview(std::string_view path);
		void StopClipPreview();
		[[nodiscard]] bool IsClipPreviewPlaying() const { return m_PreviewVoice.IsValid(); }
		[[nodiscard]] const std::string& GetClipPreviewPath() const { return m_PreviewPath; }

		// The glyphs the panels and the toolbar draw (10-Editor.md sections 10.3.3,
		// 10.3.5 and 10.3.11). Never null; `IsReady` is false under --null-gpu and every
		// call then draws nothing.
		EditorIcons& GetIcons() { return *m_Icons; }

		// 20-EditorUX.md section 20.3: the character a concept is drawn with. 0 when the
		// concept has no Lucide icon or the pinned mapping could not be read, which draws
		// nothing rather than the wrong picture.
		[[nodiscard]] ImWchar UiIconGlyph(UiIcon icon) const;

		// Section 20.7.1's toasts. The context owns the stack because a toast is raised
		// by whatever happened -- a command, an import, a failed save -- and every one of
		// those already holds the context; none of them holds the chrome that draws it.
		ToastStack& GetToasts() { return m_Toasts; }

		// Section 10.3.4's "Select Asset" asks the Content Browser to select one of its
		// files, and a panel cannot reach another panel's selection, so the request is
		// left here and the browser takes it on the next frame. One request is enough:
		// a panel asking twice in one frame wants the same file both times.
		void RequestAssetSelection(std::string path) { m_AssetSelectionRequest = std::move(path); }

		// The request, if one is pending, and the pending request is cleared either way.
		[[nodiscard]] std::optional<std::string> TakeRequestedAssetSelection();

	private:
		// The Content Browser's next selection when another panel asked for one.
		std::optional<std::string> m_AssetSelectionRequest;

		ThreadPool& m_Pool;
		GraphicsDevice* m_Device;
		ImGuiLayer* m_ImGuiLayer = nullptr;
		VirtualFileSystem* m_FileSystem = nullptr;
		// Section 10.2.2's `Settings.Rendering.VSync`; non-owning, the application's.
		Window* m_Window = nullptr;
		CommandRegistry* m_Commands = nullptr;
		float m_ContentScale = 1.0f;
		Ref<Project> m_Project;
		Scope<EditorAssetManager> m_Assets;
		std::unique_ptr<Jobs> m_Jobs;
		std::unique_ptr<AudioEngine> m_Audio;
		// Whether the editor runs headless, remembered so a re-configuration keeps it:
		// section 8.1.3's simulated time is what a headless editor runs on whatever the
		// project asks for.
		bool m_AudioHeadless = false;
		VoiceHandle m_PreviewVoice;
		std::string m_PreviewPath;
		std::unique_ptr<EditorEvents> m_Events;
		uint64_t m_ConsoleClearedThrough = 0;
		std::unique_ptr<ThumbnailCache> m_Thumbnails;
		std::unique_ptr<EditorIcons> m_Icons;
		// Declared after the icons: a toast draws its glyph out of them.
		ToastStack m_Toasts;
		Ref<Scene> m_EditScene;
		// Section 10.1.2: which file the edit scene is.
		AssetHandle m_EditSceneHandle = AssetHandle(0);
		std::filesystem::path m_EditScenePath;
		// Section 10.5.2 step 4's play session: the running scene and the VM that owns
		// its scripts (09-Scripting.md section 9.3.1). Null in Edit.
		std::unique_ptr<RuntimeSession> m_Session;
		PlayState m_PlayState = PlayState::Edit;
		PlaySessionOptions m_PlayOptions;
		size_t m_PendingStepFrames = 0;
		std::vector<InputRelease> m_PendingInput;
		EditorCamera m_Camera;
		// Section 10.7.1's settings, read when a project opens.
		EditorSettings m_Settings;
		UndoStack m_Undo;
		Selection m_Selection;
		// Section 4.7: the watcher of the open project, owned here because its
		// life is the project's. StopFileWatcher joins its thread.
		Scope<FileWatcher> m_FileWatcher;
	};
} // namespace Basalt::Editor
