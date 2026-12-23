// EditorLayer, docs/design/10-Editor.md sections 10.1.1 and 10.1.2: the layer
// that owns the editor state, its operations and (later) the RPC server.
//
// M4.3 delivers the project operations `OpenProject`, `NewProject` and
// `CloseProject` and the lifecycle of sections 10.1.1 and 10.1.2. Everything
// the play session, the panels and the agent interface need is marked with a
// NOTE below.

#pragma once

#include "AutosaveService.h"
#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Clock.h"
#include "Basalt/Core/Events/InputEvents.h"
#include "Basalt/Core/Layer.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Core/Time.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Scene/Entity.h"
#include "Benchmark.h"
#include "EditorChrome.h"
#include "EditorSettings.h"
#include "PlaySession.h"
#include "Project/EditorState.h"
#include "Rpc/BatchFile.h"
#include "Rpc/CommandRegistry.h"
#include "Rpc/RpcDispatcher.h"
#include "Rpc/RpcError.h"
#include "Rpc/RpcServer.h"
#include "Rpc/SchemaValidator.h"
#include "SceneTemplate.h"
#include "SessionLock.h"
#include "Testing/ScriptTestBatch.h"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;
	class ThreadPool;
	class VirtualFileSystem;
} // namespace Basalt

namespace Basalt::Editor
{
	class EditorContext;
	class EditorPanel;
	class ImGuiLayer;
	class ViewportPanel;

	class EditorLayer final : public Layer
	{
	public:
		// The layer does not own the pool or the device: the application that
		// created them outlives it. `device` may be null under --null-gpu.
		// `imguiLayer` is null in headless mode, and the layer then owns no ImGui
		// frame of its own (10 section 10.1). EditorApplication creates the ImGui
		// layer because it owns the device and the virtual file system the layer
		// needs, and hands the pointer over here. `fileSystem` is the same one, and the
		// context hands it to the panel that reads the editor's own resources through
		// the engine scheme (06-Renderer.md section 6.12.4).
		EditorLayer(ThreadPool& pool, GraphicsDevice* device, ImGuiLayer* imguiLayer = nullptr, VirtualFileSystem* fileSystem = nullptr);
		~EditorLayer() override;

		// Editor operations (section 10.1.2's table). Each returns a Result and
		// runs on the main thread.
		//
		// OpenProject closes the current project first, then opens `path` (a
		// `.bsproj` or the folder that holds one) and its asset directory.
		[[nodiscard]] Result<void> OpenProject(const std::filesystem::path& path, bool force = false);

		// NewProject writes the section 10.2.3 skeleton and opens it when `open`
		// is set. `force` allows a non-empty directory.
		[[nodiscard]] Result<void> NewProject(
			const std::filesystem::path& directory, std::string_view name, bool open = true, bool force = false);

		[[nodiscard]] Result<void> CloseProject(bool force = false);

		// Section 10.1.2: replaces EditScene with the scene `handle` names, and clears
		// the selection and the undo stack. Refused with InvalidState while playing --
		// the runtime scene was copied from the edit scene -- and with NotFound when the
		// handle is not in the project.
		// Section 10.6.3: a dirty scene is not discarded without being asked. A windowed
		// caller asks first through EditorChrome's modal (UnsavedAction::OpenScene) and
		// passes `force` with the answer; RPC and the startup scene pass it directly and
		// get the refusal below, because nobody is there to answer a modal.
		[[nodiscard]] Result<void> OpenScene(AssetHandle handle, bool force = false);

		// Section 10.1.2's load step on its own: reads the scene asset `handle` names into
		// a fresh Scene and returns it, without touching the edit scene, the selection or
		// the undo stack. `OpenScene` is this plus installing the result; the script test
		// batch of section 9.8.2 step 1 needs the load alone, because a test runs on a
		// scene of its own and 11-AgentControl.md §11.4.19 promises the editor state is
		// unchanged afterwards.
		[[nodiscard]] Result<Ref<Scene>> LoadScene(AssetHandle handle);

		// Section 10.1.2: writes a new scene file at the assets-relative `path` and
		// opens it when `open` is set, returning its handle. `path` must end in
		// `.scene` and stay inside `Assets/`; an existing file needs `overwrite`.
		// `force` is the unsaved-changes answer OpenScene gives.
		[[nodiscard]] Result<AssetHandle> NewScene(std::string_view path, SceneTemplate sceneTemplate = SceneTemplate::Default3D,
			bool open = true, bool overwrite = false, bool force = false);

		// Section 10.1.2: writes the edit scene to its own path, or to `saveAsPath`
		// when one is given -- a save to a different file is a new asset, so it gets a
		// new handle and the editor switches to it. A scene that was never saved has no
		// path to write to and is refused with InvalidState. Returns the saved handle.
		[[nodiscard]] Result<AssetHandle> SaveScene(std::string_view saveAsPath = {}, bool overwrite = false);

		// Section 10.1.2's project.save: the `.bsproj` when it changed and the edit
		// scene when it is dirty and has a path. `savedScenePath` is empty when the
		// scene needed no writing.
		struct SaveProjectResult
		{
			std::string SavedScenePath;
			bool ProjectWritten = false;
		};
		[[nodiscard]] Result<SaveProjectResult> SaveProject();

		// Section 10.3's four selection actions, shared by the Edit menu and by
		// section 10.3.12's Ctrl+C / Ctrl+V / Ctrl+Shift+V / Ctrl+D so a shortcut and
		// the menu item that advertises it cannot disagree about what it does.
		// Copy writes the selection's subtree to the system clipboard, which needs a
		// Dear ImGui context and does nothing without one; Paste reads the clipboard
		// and creates what it holds, as children of the first selected entity when
		// `asChild` is set.
		void CopySelection();
		void PasteSelection(bool asChild = false);
		void DuplicateSelection();
		void DeleteSelection();

		// Section 10.3.3: double-clicking a hierarchy record frames the camera on that
		// one entity, at the three-quarter view, exactly as the F key frames the whole
		// selection. An invalid entity leaves the view alone.
		void FrameEntity(const Basalt::Entity& entity);

		// The clock the project's file watcher runs on (04-AssetSystem.md section
		// 4.7 step 1); null means the process steady clock. Set it before
		// OpenProject: the watcher is built when a project opens. A test drives
		// the debounce with the FakeClock of 13-Testing.md section 13.2.5.
		void SetFileWatcherClock(const IClock* clock) { m_FileClock = clock; }

		// --- autosave and crash recovery (section 10.6.1, 10.6.2) ---
		//
		// The same clock convention as the file watcher's: null is the process steady
		// clock, and a test drives the autosave interval with the FakeClock.

		void SetAutosaveClock(const IClock* clock) { m_AutosaveClock = clock; }

		// true once the write task of the last autosave has finished. Shutdown waits on
		// it, and a test that asserts on the file waits on it too: the editor itself
		// never does.
		[[nodiscard]] bool IsAutosaveSettled();

		// Section 10.6.2: the autosaves of the open project that belong to an earlier
		// session and are newer than the scene file they describe. Oldest first, and
		// never deleted by the editor itself.
		[[nodiscard]] std::vector<AutosaveRecord> RecoverableAutosaves() const;

		// Section 10.6.2's Recover, by assets-relative scene path or `untitled`: the
		// scene's content becomes the autosave's, the undo stack is cleared and the
		// scene is left dirty, then the two autosave files are deleted.
		[[nodiscard]] Result<void> RecoverAutosave(std::string_view scenePath);

		// Section 10.6.2's Discard: deletes the two files and nothing else.
		void DiscardAutosave(std::string_view scenePath);

		// --- Play mode (section 10.5) ---
		//
		// The state machine of section 10.5.1 lives here, on the main thread: the
		// transitions touch the runtime scene, the selection and the panels, and the
		// context only holds what they leave behind. Every one of them is called by the
		// toolbar and by the play.* commands alike (section 10.1.2).

		// Copies the edit scene, starts it running and enters Playing, or Paused when
		// `options.StartPaused` is set. Fails with InvalidState while already playing,
		// and when no project or scene is open.
		[[nodiscard]] Result<void> StartPlay(const PlaySessionOptions& options = {});

		// The same session started on a scene the caller brings rather than a copy of the
		// edit scene. The layer takes ownership of `scene`. Its only caller is the script
		// test batch, which per section 9.8.2 step 1 runs each test on its own scene -- so
		// nothing the batch loads here is ever the edit scene, and the scene the play
		// button starts is still §10.5.1's copy.
		[[nodiscard]] Result<void> StartPlayOnScene(const PlaySessionOptions& options, Ref<Scene> scene);

		// Stops the runtime scene and returns to Edit. Fails with InvalidState when
		// not playing.
		[[nodiscard]] Result<void> StopPlay();

		// Section 10.5.2: a no-op that succeeds from the state it is asked for, and
		// InvalidState from the other one.
		[[nodiscard]] Result<void> PausePlay();
		[[nodiscard]] Result<void> ResumePlay();

		// Queues `frames` runtime frames (section 10.5.1: 1 to 100000), pausing first
		// when playing. Each following editor frame runs one. InvalidState from Edit,
		// ValidationFailed for a count out of range.
		[[nodiscard]] Result<void> StepPlay(uint32_t frames);

		// RequestQuit: the application exits at the end of the current frame, and the
		// shutdown order of section 10.1.1 runs in the destructor.
		//
		// Section 10.6.3: a scene with unsaved changes is not discarded without being
		// asked, and `force` is the "don't save" that RPC and the command line give.
		// The window's own close button goes through AskBeforeClosing, which raises
		// EditorChrome's modal (UnsavedAction::Quit) and passes `force` with the
		// answer; this refusal is what a caller with no window gets.
		[[nodiscard]] Result<void> RequestQuit(bool force);

		// --- the agent interface (section 11.2) ---
		//
		// Section 10.1.1 step 6 starts the server in OnAttach, so the command line
		// that decides it has to be read before the layer is pushed. EditorApplication
		// reads the options and hands them over here.

		struct RpcOptions
		{
			// `--no-rpc`. The default starts the server on an ephemeral port.
			bool Enabled = true;
			// `--rpc-port <n>`; empty is "auto".
			std::optional<std::uint16_t> Port;
			// `--rpc-info-file <path>`: a third copy of the connection info, for a
			// caller that watches a file rather than the config directory.
			std::filesystem::path InfoFile;
			// Where the per-process instance files live. The real editor uses
			// `<UserConfigDir>/BasaltEditor/instances`; a test points this at a
			// temporary directory, and empty skips the copy altogether.
			std::filesystem::path InstanceDirectory = PlatformUtils::GetUserConfigDirectory() / "BasaltEditor" / "instances";
		};

		void SetRpcOptions(const RpcOptions& options) { m_RpcOptions = options; }
		[[nodiscard]] const RpcOptions& GetRpcOptions() const { return m_RpcOptions; }

		// Section 10.1.4.2's `--run-batch`. EditorApplication parses the file before
		// the layer is pushed -- a file that does not parse is a usage error, and exit
		// 2 happens before a window or a GPU -- and hands the parsed requests over
		// here. The layer then runs them one per frame slice and closes the editor.
		struct BatchOptions
		{
			// `--run-batch <file>` was given.
			bool Requested = false;
			// Where the requests came from, for the log.
			std::filesystem::path SourcePath;
			// `--batch-output <file>`: empty writes the result to stdout.
			std::filesystem::path OutputPath;
			BatchSpecification Specification;
		};

		void SetBatchOptions(const BatchOptions& options);

		// Section 10.1.4's `--generate-docs <dir>` and 09-Scripting.md section 9.5.6's
		// `--generate-script-docs <dir>`: write the generated references into
		// `OutputDirectory` and exit. They need no project, only the registries, which
		// is why they run from the first frame rather than at start-up.
		struct DocsOptions
		{
			// Either flag was given.
			bool Requested = false;
			// `--generate-docs`: the agent command reference.
			bool AgentRequested = false;
			// `--generate-script-docs`: the scripting reference.
			bool ScriptRequested = false;
			std::filesystem::path OutputDirectory;
		};

		void SetDocsOptions(const DocsOptions& options);

		// Section 10.1.4's `--run-tests`: run the project's script tests and exit. The
		// layer waits for the project to be open -- EditorApplication opens it after the
		// layer exists -- and then runs the whole selection in one frame and closes.
		struct TestRunOptions
		{
			// `--run-tests` was given.
			bool Requested = false;
			// What the run itself was asked for. 09-Scripting.md section 9.8.
			TestBatchOptions Batch;
			// `--test-report <file>`, which lands in Batch.ReportPath. Empty takes
			// section 9.8.2 step 6's default, `<Project>/.basalt/test-results/junit.xml`.
			// `--coverage-report <file>`, which 13-Testing.md section 13.4.4 only allows
			// together with `--coverage`.
			std::filesystem::path CoverageReportPath;
		};

		void SetTestRunOptions(const TestRunOptions& options);

		// 13-Testing.md section 13.9's measurement, run as 10-Editor.md section 10.1.4's
		// `--benchmark <frames>`: the project's startup scene, played deterministically,
		// measured over `Frames` frames and written to `ReportPath`.
		void SetBenchmarkOptions(const BenchmarkOptions& options);

		// True once a benchmark run has written its report or failed to start. A test
		// ticks until this and then reads the file.
		[[nodiscard]] bool IsBenchmarkComplete() const { return m_BenchmarkComplete; }

		// True once the run has printed its lines, written its report and applied the
		// gate, whatever the outcome. A test ticks until this and then reads the files.
		[[nodiscard]] bool IsTestRunComplete() const { return m_TestRunComplete; }

		// True once the run has written its file, whatever the outcome. A test ticks
		// until this and then reads the file.
		[[nodiscard]] bool IsDocsComplete() const { return m_DocsComplete; }

		// True while a `--run-batch` run is still working through its requests.
		[[nodiscard]] bool IsBatchRunning() const { return m_BatchRunning; }
		// The `BatchResult` of the run that finished; empty while one is running and
		// null when none has finished. A test reads this.
		[[nodiscard]] const Json::Document* GetBatchResult() const { return m_BatchResult.has_value() ? &m_BatchResult.value() : nullptr; }

		// Section 11.2.1's server and dispatcher. Null when `--no-rpc` was given or
		// the server failed to start; the dispatcher always exists, because the frame
		// runs its queue whether or not anything is listening.
		[[nodiscard]] RpcServer* GetRpcServer() const { return m_RpcServer.get(); }

		// Section 11.2.4's Busy rules hang on these: a `test.run` job owns the play
		// machinery, so while one is under way the mutating commands and `play.*` and
		// `input.*` answer Busy rather than changing the scene a test is testing.
		// `job` is what `data.Reason` names.
		void StartTestRun(std::shared_ptr<ScriptTestRun> run, UUID job);
		void EndTestRun();
		[[nodiscard]] bool IsTestRunActive() const { return m_ActiveTestRun != nullptr; }
		[[nodiscard]] RpcDispatcher* GetRpcDispatcher() const { return m_RpcDispatcher.get(); }
		[[nodiscard]] CommandRegistry& GetCommandRegistry()
		{
			BS_CORE_ASSERT(m_Commands != nullptr, "no command registry");
			return *m_Commands;
		}
		// Section 11.2.2: what the editor did when the server started. `Busy` with the
		// message "RPC port <n> is in use" is the exit code 4 of section 10.1.4.
		[[nodiscard]] const Error& GetRpcStartError() const { return m_RpcStartError; }

		// The context this layer owns. Only valid while the layer is attached.
		[[nodiscard]] EditorContext& GetContext();

		// Section 10.3's menu bar, status bar and dialogs. Public because a dialog the
		// keyboard asks for is only observable as the request the layer left it (section
		// 10.3.12's Ctrl+O and Ctrl+Shift+O).
		[[nodiscard]] EditorChrome& GetChrome() { return m_Chrome; }

		// Section 10.3: the panels, in the order they were created and in the order
		// they draw. The View menu toggles IsOpen; nothing outside the layer owns a
		// panel.
		[[nodiscard]] std::vector<EditorPanel*> GetPanels() const;

		// Section 10.3: the Agent Activity panel opens on the first RPC request of a
		// session unless the person closed it in this project before, which is
		// EditorState.json's `AgentActivityClosedByUser`.
		void SetAgentActivityClosedByUser(bool closed);

		// The viewport panel, which owns the SceneRenderer the frame is drawn with and
		// so the stats of 06-Renderer.md section 6.15 that section 10.3.8's panel reads.
		// Null before OnAttach.
		[[nodiscard]] ViewportPanel* GetViewportPanel() const { return m_ViewportPanel; }

		// Section 11.4.18: what `stats.get` reports for the frame time. The mean is over
		// the last 60 frames, which is what the section names, and the count is every
		// editor frame since the layer started.
		[[nodiscard]] uint64_t GetFrameCount() const { return m_FrameCount; }
		[[nodiscard]] double GetMeanFrameTimeMs() const;

		// The layer that owns the ImGui context and the dockspace, or null in
		// --headless where there is no UI at all (10 section 10.1).
		[[nodiscard]] ImGuiLayer* GetImGuiLayer() const { return m_ImGuiLayer; }

		// Section 10.3's status bar: how many asset imports are in flight. Zero with no
		// project open.
		[[nodiscard]] size_t GetRunningJobCount() const;

		// The world-space box of one entity, or a point at its position when it has no
		// mesh. Section 11.4.12's `viewport.focus` frames one entity; the F shortcut
		// frames the selection, which is this over the selected entities.
		[[nodiscard]] Basalt::AABB GetEntityBounds(const Basalt::Entity& entity) const;

		void OnAttach() override;
		void OnDetach() override;
		void OnUpdate(Timestep ts) override;
		void OnImGuiRender() override;
		void OnEvent(Event& event) override;

	private:
		// Section 10.1.4.2: one step of the `--run-batch` run. Started from OnAttach,
		// advanced from OnUpdate before the RPC queue so a batch request sees the
		// state the previous frame left, and finished by closing the application.
		void StartBatch();
		void UpdateBatch();

		// Section 10.1.4's `--generate-docs` and section 9.5.6's `--generate-script-docs`:
		// write once, then close.
		void UpdateDocs();
		// Section 10.1.4's `--run-tests`, which waits for the project and then runs.
		void UpdateTestRun();
		// 13-Testing.md section 13.9's `--benchmark`, one frame at a time.
		void UpdateBenchmark();

		// Section 10.3's "opens on the first RPC request of a session".
		void UpdateAgentActivityPanel();
		// Sends one request of the run -- the request itself, or the `job.wait` that
		// follows a job command -- and keeps its future for the next frame.
		void EnqueueBatchStep(size_t index, const std::string& method, const Json::Document& params, bool forJob);
		// Records the answer to request `index` and moves on to the next one.
		void FinishBatchRequest(size_t index, const Json::Document& answer);
		// Records a request that never ran -- a `$ref` that resolved to nothing, or an
		// answer that was already an error -- and stops the run when it must.
		void FailBatchRequest(size_t index, std::string_view method, Json::Document error);
		void CompleteBatch();

		// The per-frame asset import step of section 4.3.1, split out so the ImGui
		// frame of section 10.1.1 step 9 runs whether or not a project is open.
		void UpdateAssetImports();

		// Section 10.1.1 step 8: the autosave timer check. Runs after the scene update
		// and before the ImGui frame, so an autosave holds the state the frame just
		// produced.
		void UpdateAutosave();

		// Waits, briefly, for the autosave write in flight (section 10.6.1).
		void WaitForAutosaveWrite();

		// Section 10.6.2's recovery check, which OpenProject runs for a project whose
		// previous session did not shut down cleanly. Windowed mode would offer a modal;
		// headless logs each one, which is what a test and an agent read.
		void CheckRecoverableAutosaves(const std::filesystem::path& projectDirectory) const;

		// Section 10.3's menu bar, status bar and their dialogs.
		EditorChrome m_Chrome;
		// This frame's length, which the status bar's frame rate is computed from.
		float m_LastDeltaTime = 0.0F;

		// Section 10.6.1's service, built when a project opens because it borrows the
		// context's thread pool, and destroyed with it.
		std::unique_ptr<AutosaveService> m_Autosave;
		// Section 10.6.2's lock: held for as long as a project is open, and released
		// by its destructor when the layer goes, so a clean shutdown always deletes it.
		SessionLock m_SessionLock;
		// Null means the process steady clock (13-Testing.md section 13.2.5).
		const IClock* m_AutosaveClock = nullptr;

		// Section 10.1.1 step 5: the scene update, by play state.
		void UpdateScene(Timestep ts);
		// Section 11.4.11: injects the input releases whose frame has been simulated.
		void ReleaseDueInput();
		void RecordFrameTime();
		// Section 11.4.18's frame-time window.
		static constexpr size_t StatsWindowFrames = 60;
		std::deque<double> m_FrameTimesMs;
		uint64_t m_FrameCount = 0;

		// Section 10.3.12's shortcuts that need no panel: redo's second binding,
		// save, select all, delete and frame the selection. Runs from OnEvent, so it
		// works with the window unfocused, and does nothing while a text field takes
		// the keys.
		void HandleEditorShortcuts(const KeyPressedEvent& pressed);

		// The world-space box of the selection, for section 10.3.12's frame action:
		// the union of the selected entities' mesh bounds, or a point box at the
		// entity when it has no mesh. Empty when nothing is selected.
		[[nodiscard]] Basalt::AABB GetSelectionBounds() const;

		// OpenProject's step: the project's `StartupScene` becomes the edit scene, or
		// the empty scene OpenProject made stays.
		void OpenStartupScene();

		// Section 10.7.2's `.basalt/EditorState.json`: what the last session left
		// behind, read when the project opens and written when it closes.
		[[nodiscard]] EditorState LoadEditorStateOrDefaults(const std::filesystem::path& projectDirectory) const;
		[[nodiscard]] EditorState CaptureEditorState() const;
		// Whether the asset manager knows a scene file behind the handle.
		[[nodiscard]] bool SceneExists(AssetHandle handle) const;
		// Section 10.6.3: raises the unsaved-changes prompt instead of letting a close
		// request through. Nothing happens in a headless editor, which has no one to ask.
		void AskBeforeClosing();

		// Applies the state's `OpenPanels` to the panels this build has.
		void RestoreOpenPanels();

		EditorState m_EditorState;

		// Section 10.7.1: the project's `.basalt/EditorSettings.json`, or the defaults,
		// with the camera subset applied to the context's camera.
		[[nodiscard]] EditorSettings LoadEditorSettingsOrDefaults(const std::filesystem::path& projectDirectory) const;

		// NewScene's and SaveScene's checks on an assets-relative path: it names a
		// `.scene` file inside `Assets/`, and `path` is the reason a failure gives.
		[[nodiscard]] Result<std::string> ValidateScenePath(std::string_view path) const;

		// The scene asset at `assetsRelativePath`, if the project has one.
		[[nodiscard]] const AssetMetadata* FindSceneAsset(std::string_view assetsRelativePath) const;

		// Section 10.3's panels, owned here and drawn in order by OnImGuiRender.
		std::vector<std::unique_ptr<EditorPanel>> m_Panels;
		// The one panel another panel needs by type: the render stats read the
		// viewport's renderer. Kept as a pointer rather than looked up, because the
		// list holds base pointers.
		ViewportPanel* m_ViewportPanel = nullptr;
		std::unique_ptr<CommandRegistry> m_Commands;
		std::unique_ptr<RpcDispatcher> m_RpcDispatcher;
		std::unique_ptr<RpcServer> m_RpcServer;
		// Rows of the Agent Activity table this layer has already seen, so "the first
		// request of this session" is one comparison rather than a scan of the log.
		uint64_t m_AgentRequestsSeen = 0;
		RpcOptions m_RpcOptions;

		// The `--run-batch` run of section 10.1.4.2. One request is in flight at a
		// time: `BatchStep` holds its future, and a job command's run holds the
		// `job.wait` that follows it.
		struct BatchStep
		{
			size_t Index = 0;
			// True while waiting for the job a job command started.
			bool ForJob = false;
			std::future<Json::Document> Answer;
		};

		BatchOptions m_BatchOptions;
		bool m_BatchRunning = false;
		bool m_BatchFinished = false;
		size_t m_BatchIndex = 0;
		std::optional<BatchStep> m_BatchStep;
		std::vector<BatchResultEntry> m_BatchResults;
		// The result of each request that ran, which is what a later `$ref` reads.
		std::vector<Json::Document> m_BatchAnswers;
		std::optional<Json::Document> m_BatchResult;

		DocsOptions m_DocsOptions;
		bool m_DocsComplete = false;
		TestRunOptions m_TestRunOptions;
		// The `test.run` job's selection, or null when none is running.
		std::shared_ptr<ScriptTestRun> m_ActiveTestRun;
		UUID m_ActiveTestRunJob = UUID::Invalid();
		// The selection under way, one frame at a time. Null until the project is open.
		std::unique_ptr<ScriptTestRun> m_TestRun;
		bool m_TestRunComplete = false;

		// The `--benchmark` run, or null when the command line did not ask for one.
		BenchmarkOptions m_BenchmarkOptions;
		std::unique_ptr<BenchmarkRun> m_Benchmark;
		bool m_BenchmarkComplete = false;

		// What Start returned, so the application can turn it into an exit code.
		Error m_RpcStartError;

		// Section 10.1.1 steps 1-2's own objects. The session lock (section 10.6.2) and
		// the autosave service (section 10.6.1) are members further down, both owned here.
		ThreadPool& m_Pool;
		GraphicsDevice* m_Device;
		// Non-owning: the layer stack owns the ImGui layer, and the application
		// pops both before the device dies.
		ImGuiLayer* m_ImGuiLayer = nullptr;
		// Non-owning, and the application outlives the layer: the context reads the
		// engine scheme through it for the icons of 06-Renderer.md section 6.12.4.
		VirtualFileSystem* m_FileSystem = nullptr;
		std::unique_ptr<EditorContext> m_Context;
		// SetFileWatcherClock's value; non-owning, so it has to outlive the
		// project the watcher watches.
		const IClock* m_FileClock = nullptr;
	};
} // namespace Basalt::Editor
