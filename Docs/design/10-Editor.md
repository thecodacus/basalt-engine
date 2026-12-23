# 10 — Editor

This chapter specifies the `BasaltEditor` executable: its classes, its lifecycle, the project file, every panel and shortcut, undo/redo, play mode, autosave and the batch command-line modes. The agent-facing RPC API built on top of it is in [11-AgentControl.md](11-AgentControl.md).

## 10.1 Structure

`BasaltEditor` = `Application` + `EditorLayer`, plus `ImGuiLayer` as an overlay in windowed mode.
- UI: Dear ImGui (docking branch, the version pinned in [§2.3](02-RepoAndBuild.md)) with an in-house **NVRHI renderer backend** (§10.1.5) and ImGui's stock GLFW platform backend (`imgui_impl_glfw.cpp`).
- **In `--headless` mode there is no ImGui at all.** `ImGuiLayer` is not pushed, panels are not created, and `OnImGuiRender` is never called. Everything an agent needs is reachable through RPC.
- `EditorContext` (§10.1.2) is the single editor state object, owned by `EditorLayer` through a `Scope`. Panels and RPC handlers receive `EditorContext&` and never own editor state.

**ImGui configuration** (every ImGui, GLFW, NVRHI, ImGuizmo and nativefiledialog-extended name in this chapter was checked against the pinned sources; the "API verified against" lines are in §10.1.5 and §10.3.1):
- `ImGuiConfigFlags_DockingEnable` and `ImGuiConfigFlags_NavEnableKeyboard` are on.
- `ImGuiConfigFlags_ViewportsEnable` (multi-viewport, floating OS windows) is **off**. It doubles the swapchain/surface work and is unreliable on Wayland and macOS. All panels dock inside the main window.
- `io.ConfigMacOSXBehaviors = true` on macOS, so `Ctrl` in shortcuts means `Cmd`.
- `io.IniFilename` = `<Project>/.basalt/layout.ini`. With no project open (launcher only), `io.IniFilename = nullptr`, so nothing is saved.

### 10.1.1 Lifecycle and frame order

**Init order** (`EditorLayer::OnAttach`, main thread):
1. Load the per-user recent-projects list `<UserConfigDir>/BasaltEditor/RecentProjects.json` (§10.7.3). `EditorSettings` starts with defaults; the project's own file replaces them when a project opens (step 4).
2. Create `EditorContext` and register all editor commands in `CommandRegistry` (§11.4).
3. Windowed only: create `ImGuiLayer` (ImGui context, GLFW backend, `ImGuiRendererNvrhi`, fonts, theme), then create the panels (§10.3). `EditorApplication` creates and pushes `ImGuiLayer` and hands the pointer to `EditorLayer`, because the layer needs the graphics device and the virtual file system the application owns; the order and the ownership are unchanged.
4. Load per-project editor files when a project is opened (in `OpenProject`, after the asset manager is created): `.basalt/EditorSettings.json` (§10.7.1) and `.basalt/EditorState.json` (§10.7.2).
5. Process project CLI options:
   - `--new-project <dir> --name <N>` → `NewProject(dir, N)`, which also opens it;
   - otherwise `--project <path>` → `OpenProject(path)`.

   If either fails, the editor exits with code 3 (§10.1.4) when `--headless` or a batch mode is set. In windowed mode it shows the launcher with the error instead.
6. Start the RPC server unless `--no-rpc` is given (§11.2). If it fails to start → exit code 3.
7. Run the batch mode if one was requested (`--run-tests`, `--run-batch`, `--export`, `--generate-script-docs`, `--generate-docs`, `--benchmark`; see §10.1.4).

`UserConfigDir` is `%APPDATA%` on Windows, `~/Library/Application Support` on macOS, and `$XDG_CONFIG_HOME` (default `~/.config`) on Linux.

**Per-frame order** (`EditorLayer::OnUpdate(Timestep ts)`, main thread). This runs after `Application` has polled window events and drained its main-thread queue ([§1.6](01-Architecture.md)):
1. `RpcDispatcher::ProcessQueue()`: run queued RPC requests within the frame budget (§11.2.4).
2. `JobSystem::Update()`: advance the main-thread steps of running jobs: GPU uploads for finished imports, export phases, test-run frames.
3. `EditorAssetManager::ProcessFileChanges()`: hot reload of changed assets ([§4.3](04-AssetSystem.md)).
4. `EditorCamera::OnUpdate(ts)`. Only if the Viewport panel is hovered or focused, the state is not a focused game in play mode, and no text field is active. **The mouse is stricter than the keys: the wheel, the drag and the pointer's movement all need the pointer over the Viewport.** ImGui delivers a wheel notch, a button press and a drag to the focused window wherever the pointer happens to be, so a Viewport that was clicked once would otherwise keep zooming and orbiting while the user scrolls the Console, drags a Hierarchy row or resizes a panel — gestures the user aimed at another panel. Hover means the Viewport's *own* window; asking whether *any* window is hovered makes every panel hand its mouse to the Viewport.
5. Scene update, by state:
   - `Edit` → `EditScene->OnUpdateEditor(ts)`;
   - `Playing` → `RuntimeScene->OnUpdateRuntime(dt)`, where `dt = FixedDeltaTime` if the session is deterministic, else `ts`;
   - `Paused` → no update, unless step frames are pending, in which case run one `OnUpdateRuntime(FixedDeltaTime)` and decrement the counter.
6. `RpcDispatcher::UpdateContinuations()`: advance frame-spanning requests, such as counting frames for `play.runFrames` and evaluating `play.waitUntil` conditions (§11.2.4).
7. Render each visible view through `SceneRenderer` into its offscreen target: the Viewport panel, then the Game view panel if open. In headless mode nothing renders unless an RPC request asks for an image.
8. Autosave timer check (§10.6.1).
9. Windowed only: `OnImGuiRender()` draws the panels, then `ImGuiLayer::End()` renders ImGui into the swapchain.

**Shutdown order** (`EditorLayer::OnDetach`):
1. If playing, `StopPlay()`.
2. `RpcServer::Stop()`:
   - every queued, pending or newly arriving request is answered with JSON-RPC error `−32009` `Busy` (`data.Reason: "ShuttingDown"`, message `"editor shutting down"`);
   - stop the listener;
   - join the HTTP threads.
3. Cancel all jobs and wait up to 10 s for them to finish. Jobs still running after that are abandoned; their worker tasks are told to cancel and their results are discarded.
4. Write `.basalt/EditorState.json` and `.basalt/EditorSettings.json` (§10.7).
5. `CloseProject(force = true)`: the asset manager is destroyed, then the scenes.
6. Delete `.basalt/rpc.json` and `.basalt/session.lock` (§11.2.2, §10.6).
7. Windowed only: destroy panels, `ImGuiRendererNvrhi`, ImGui context.
8. Write `RecentProjects.json`. (`EditorSettings.json` was written in step 4, before the project closed.)

### 10.1.2 Core editor types

All of these live in `Editor/Source/Editor/`, in namespace `Basalt`. They are used on the **main thread only**, except where the threading table (§10.1.3) says otherwise. Field names below are exact; structs have public PascalCase fields ([§14.1](14-CodeStyle.md)).

**Enumerations** (all `uint8_t`, first value = 0):

| Enum | Values | Meaning |
|---|---|---|
| `PlayState` | `Edit`, `Playing`, `Paused` | editor play state (§10.5) |
| `CommandSource` | `UI`, `Rpc`, `Internal` | who issued an `EditorCommand` (§10.4); shown in the Agent Activity panel and `editor.history` |
| `SceneTemplate` | `Empty`, `Default3D` | content of a new scene (§10.2.3) |
| `SelectionMode` | `Replace`, `Add`, `Toggle`, `Remove` | how `Selection::Select` combines with the current selection |

**`PlaySessionOptions`** (value type):

| Field | Type | Default | Meaning |
|---|---|---|---|
| `Deterministic` | bool | false | `dt = FixedDeltaTime` every frame; `Random` seeded from `Settings.Test.Seed` |
| `Simulate` | bool | false | render with the editor camera instead of the scene's primary camera |
| `StartPaused` | bool | false | enter `Paused` immediately after `OnRuntimeStart` |

**`EditorSpecification`** (filled from the command line, §10.1.4; read-only after start-up):

| Field | Type | Default | Source |
|---|---|---|---|
| `ProjectPath` | path | empty | `--project` |
| `NewProjectDirectory` | path | empty | `--new-project` |
| `NewProjectName` | string | empty | `--name` |
| `Headless` | bool | false | `--headless` |
| `NullGpu` | bool | false | `--null-gpu` |
| `RpcPort` | optional uint16 | empty = ephemeral port | `--rpc-port` |
| `RpcEnabled` | bool | true | false with `--no-rpc` |
| `RpcInfoFile` | path | empty = none | `--rpc-info-file` (§11.2.2) |
| `Batch` | `BatchMode` | none | which batch mode, with its options (§10.1.4) |

**`EditorContext`** — the single state holder shared by panels, commands and RPC handlers. Owned by `EditorLayer` (one instance, created in `OnAttach`, destroyed in `OnDetach`).

| Field | Type | Default | Meaning / ownership |
|---|---|---|---|
| `ActiveProject` | `Ref<Project>` | null | null when no project is open |
| `AssetManager` | `Scope<EditorAssetManager>` | null | created by `OpenProject`, destroyed by `CloseProject` |
| `EditScene` | `Ref<Scene>` | null | non-null whenever a project is open |
| `EditSceneHandle` | `AssetHandle` | 0 | 0 = a new scene never saved |
| `EditScenePath` | path | empty | assets-relative; empty when `EditSceneHandle == 0` |
| `RuntimeScene` | `Ref<Scene>` | null | non-null only while `State != Edit` |
| `State` | `PlayState` | `Edit` | |
| `PlayOptions` | `PlaySessionOptions` | defaults | options of the current or last play session |
| `PendingStepFrames` | uint32 | 0 | frames still to run while `Paused` (`play.step`, F6) |
| `EditorSelection` | `Selection` | empty | |
| `Undo` | `UndoStack` | empty | §10.4 |
| `Camera` | `EditorCamera` | §10.3.13 defaults | |
| `Gizmo` | `GizmoState` | §10.3.1 defaults | |
| `Settings` | `EditorSettings` | §10.7.1 defaults | |
| `Commands` | `CommandRegistry` | all commands registered at start-up | §11.4 |
| `Jobs` | `JobSystem` | empty | §11.6 |
| `Dispatcher` | non-owning pointer to `RpcDispatcher` | null | owned by `EditorLayer`; null with `--no-rpc` |
| `FileSystem` | non-owning pointer to `VirtualFileSystem` | null | the application's, set at construction. Editor content the viewport reads at run time -- the icons of §6.12.4 -- goes through the `engine://` scheme rather than the asset pipeline, so it is engine content that has to be readable before any import has run |
| `Headless` | bool | false | copy of `EditorSpecification::Headless` |

| Operation | Returns | Behaviour |
|---|---|---|
| `GetActiveScene()` | `Scene&` | `RuntimeScene` if `State != Edit`, else `EditScene` |
| `GetScene(SceneContext)` | `Scene&` | `Edit` → `EditScene`; `Play` → `RuntimeScene` (asserts it exists; RPC handlers check first and return `InvalidState`) |
| `IsProjectOpen()` | bool | `ActiveProject != null` |

**`EditorLayer`** — a `Layer` ([§3.5.2](03-CoreSystems.md)) that owns the context, the RPC server and dispatcher, the panels, the session lock (§10.6.2) and the autosave service (§10.6.1). It overrides `OnAttach`, `OnDetach`, `OnUpdate`, `OnImGuiRender` and `OnEvent`; their order of work is §10.1.1. Its public operations are called by the UI and by RPC handlers, on the main thread only. Each returns `Result` ([§3.1](03-CoreSystems.md)).

The RPC command named in the last column calls the operation directly, so its parameter rules and error list (in [§11.4](11-AgentControl.md)) are the operation's contract; the UI calls the same operation.

| Operation | Inputs | Output | Behaviour | Contract |
|---|---|---|---|---|
| `NewProject` | directory, name, `Open` (default true), `Force` (default false) | — | writes the skeleton of §10.2.3; opens it when `Open` | `project.new` |
| `OpenProject` | `.bsproj` path or its folder, `Force` (default false) | — | closes the current project first, then opens it and its startup scene | `project.open` |
| `CloseProject` | `Force` (default false) | — | closes the project; play must already be stopped | `project.close` |
| `SaveProject` | — | — | writes the `.bsproj` if changed and the edit scene if dirty and saved before | `project.save` |
| `NewScene` | assets-relative path, `SceneTemplate`, `Open`, `Overwrite`, `Force` | new scene `AssetHandle` | creates and imports the scene file; opens it when `Open` | `scene.new` |
| `OpenScene` | scene `AssetHandle`, `Force` (default false) | — | replaces `EditScene`; clears the selection and the undo stack | `scene.open` |
| `SaveScene` | optional save-as assets-relative path, `Overwrite` | saved scene `AssetHandle` | without a path saves to `EditScenePath`; a never-saved scene needs a path | `scene.save` |
| `StartPlay` | `PlaySessionOptions` | — | §10.5 | `play.start` |
| `StopPlay` | — | — | §10.5 | `play.stop` |
| `PausePlay`, `ResumePlay` | — | — | §10.5 | `play.pause`, `play.resume` |
| `StepPlay` | frames | — | adds to `PendingStepFrames` | `play.step` |
| `RequestQuit` | `Force` | — | the application exits at the end of the current frame (shutdown order §10.1.1) | `editor.quit` |
| `GetContext` | — | `EditorContext&` | | — |

**`Selection`** — an ordered list of entity UUIDs; the last one is the **active** entity.

| Operation | Inputs | Output | Behaviour |
|---|---|---|---|
| `Select` | UUID, `SelectionMode` (default `Replace`) | — | `Replace` = only this entity; `Add` = append if absent; `Toggle` = remove if present else append; `Remove` = remove if present |
| `Set` | list of UUIDs | — | replaces the selection; order kept; duplicates removed (first occurrence kept) |
| `Clear` | — | — | empties the selection |
| `Contains` | UUID | bool | |
| `IsEmpty`, `GetCount` | — | bool, count | |
| `GetAll` | — | the UUIDs in selection order | |
| `GetActive` | — | UUID | the last selected; 0 when empty |
| `Validate` | `Scene` | — | drops UUIDs not present in the scene |

**Selection rules:**
- The selection stores UUIDs, never `Entity` handles, so it survives `Scene::Copy` into play mode (UUIDs are preserved by the copy).
- `Validate` runs once per frame, before panels draw.
- Selection changes are not undoable.

**Implementation notes (M9.8):**
- `OpenProject` opens the project's `StartupScene` through `OpenScene`; when that handle is 0 or its file cannot be read it logs a warning and leaves an empty `Untitled` scene open, so §10.1.2's "non-null whenever a project is open" holds and a play session always has something to copy. `EditSceneHandle` and `EditScenePath` are set by `OpenScene` and cleared with the project.
- `OpenScene` reads the scene file itself rather than going through the asset manager's loaded assets: a scene is a document, not an asset the runtime loads, and the editor needs the entities, not a handle.
- `EditorPanel` carries a public `EditorLayer* Layer`, set when `EditorLayer` creates the panel, instead of one `SetLayer` per panel: §10.1.2 puts `OpenScene`, the play transport and the quit on the layer, and every panel that offers one of them needs the pointer. Everything else still reaches editor state through `EditorContext`.
- The content browser's "open scene" is that one `OpenScene`: a scene file the registry does not know, or one that is refused because the open scene has unsaved changes, lands in the panel's error line instead of replacing the scene behind the editor's back.
- `NewScene` writes the document of §10.1.2's `SceneTemplate` (`SceneTemplate.h`, whose `Default3D` is §10.2.3 item 2 and what `Project::New` writes into `Main.scene`) through `EditorAssetManager::CreateAsset`, which now takes a `Scene` and checks `Format` before writing. Overwriting keeps the handle, because the project's `StartupScene` and `BuildScenes` name it.
- `SaveScene` serializes the edit scene and writes it through `SetAssetData` when the path is the scene's own, and through `CreateAsset` when it is a save-as — a save to another file is a new asset with a new handle (§11.4.4), and the editor follows it. Either way the undo stack is marked saved, which is what §10.6.3 reads as "no unsaved changes".
- `SaveProject` writes the dirty edit scene first and then the `.bsproj`, whose `Project::Save` compares the file with what the project last read or wrote and skips an unchanged one. A dirty scene that was never saved refuses with §11.4.4's message rather than saving the project and losing the work.
- A scene asset has no importer until §4.4.5's arrives, so `SetAssetData` does not ask for a reload of one: the editor reads a scene file itself, and an import of a type with no importer would fail the asset.

### 10.1.3 Threading rules

| Object | Owner thread | Other threads |
|---|---|---|
| `EditorLayer`, `EditorContext` and everything in it, panels, `UndoStack`, scenes | main | never touched |
| `RpcServer` HTTP worker threads (2, §11.2.1) | own threads | parse, authenticate and validate requests only; enqueue to `RpcDispatcher` through its mutex-protected queue; wait on a `std::future` |
| `JobSystem` worker steps | `ThreadPool` workers | pure CPU work on data copied into the job; results are handed back through `Application::SubmitToMainThread` |
| `AutosaveService` file writes | one `ThreadPool` task per autosave | receives an already-serialized `std::string`; touches nothing else |

### 10.1.4 Command-line options and batch modes

**[01-Architecture.md §1.9.1](01-Architecture.md) is the authoritative list** of `BasaltEditor` options, their value kinds, defaults and cross-option rules, and §1.9.3 gives the exit codes. This section specifies only the **editor behaviour** behind them, plus the editor-only options below, which §1.9.1 must also list.

| Option | Value | Default | Behaviour |
|---|---|---|---|
| `--rpc-info-file <path>` | NewPath | none | Also write the RPC connection info here (§11.2.2). Used by `basaltctl start/new/mcp`. Incompatible with `--no-rpc`. |
| `--batch-output <path>` | NewPath | stdout | Where `--run-batch` writes its result JSON. Requires `--run-batch`. |
| `--export-config <Dist\|Release>` | Choice | `Dist` | Runtime configuration packaged by `--export`. Requires `--export`. |
| `--coverage` | Flag | off | With `--run-tests`: count script API calls and fail the run if any `ScriptApiRegistry` entry is uncovered ([§9.8.2](09-Scripting.md), [§13.4](13-Testing.md)). Requires `--run-tests`. |
| `--generate-script-docs <dir>` | NewPath | — | Batch mode: write `ScriptingAPI.md` and `engine.d.lua` from `ScriptApiRegistry` into the directory, then exit ([§9.7](09-Scripting.md)). Needs no project; normally run with `--headless --null-gpu`. Mutually exclusive with the other batch modes. |
| `--generate-docs <dir>` | NewPath | — | Batch mode: write the generated agent command reference into the directory, then exit: `AgentCommands.md` (every `CommandRegistry` entry sorted by method: description, params schema, result schema, and the command's `Example`, [§11.2.1](11-AgentControl.md)). Each flag writes its own file: `--generate-script-docs` is the scripting reference ([§9.7](09-Scripting.md)). Needs no project; normally run with `--headless --null-gpu`. |
| `--coverage-report <path>` | NewPath | none (no file) | Write the `ScriptApiCoverage` JSON of [§13.6.1](13-Testing.md) after the run, whether or not the gate passed. Requires `--coverage`. |
| `--benchmark <frames>` | Integer [1, 100000] | — | Batch mode: the performance run of [§13.9](13-Testing.md) (steps below). Requires `--project` and a GPU (not `--null-gpu`). |
| `--benchmark-report <path>` | NewPath | `<Project>/.basalt/perf.json` | Where `--benchmark` writes its `PerfReport` JSON (below). Requires `--benchmark`. |

**`--size <W>x<H>`** (defined in [§1.9.1](01-Architecture.md): default `1600x900` windowed, `1280x720` headless). Windowed: the initial main-window size in screen coordinates. Headless: the size of the offscreen backbuffer ([§6.2](06-Renderer.md)), which is also the output size of the Game view render in `--benchmark`. Each dimension is 64–7680 (a value outside is a usage error, exit 2).

**`--demo-scene` is not an editor option.** It is a temporary `BasaltRuntime` flag (Debug only) that exists from milestone M5 until it is removed in M15 ([16-ImplementationPlan.md](16-ImplementationPlan.md) M5.7, M15.3); `BasaltEditor` rejects it as an unknown option (exit 2).

**`--benchmark <frames>` steps:**
1. Open the project and its `StartupScene` (not `LastScene`).
2. Disable VSync and the frame-rate limit for the run, so frames are uncapped.
3. Start play with `Deterministic = true` (§10.5).
4. Run 120 warm-up frames; nothing is recorded.
5. Run `<frames>` measured frames. For each, record the CPU frame time (wall clock from frame start to frame start) and the frame's `RendererStats` ([§6.15](06-Renderer.md)); GPU timings arrive 2 frames late, so after the last measured frame, 2 more frames run to collect them.
6. Stop play, write the report, exit 0. The run is non-gating: script errors are counted in the report and do not change the exit code. Exit 1 only if play cannot start or the report cannot be written.

**`PerfReport`** (the `perf.json` of [§13.9](13-Testing.md), compared by `Tools/ci/compare_perf.py`). Percentiles use the nearest-rank method over the measured frames.

| Field | Type | Value |
|---|---|---|
| `Format` / `Version` | string / int | `"PerfReport"` / `1` |
| `EngineVersion`, `Commit` | string | as printed by `--version` |
| `Gpu` | string | the physical device name |
| `Scene` | string | assets-relative path of the startup scene |
| `Size` | `[W, H]` | output size in pixels |
| `Quality` | enum | `Settings.Rendering.Quality` |
| `WarmupFrames`, `Frames` | int | 120, `<frames>` |
| `CpuFrameMs` | `{ Mean, P95, P99 }` | floats |
| `GpuFrameMs` | `{ Mean, P95 }` | floats, from `RendererStats::GpuFrameMs` |
| `GpuPassMs` | array of `{ Name, Mean }` | per pass, in pass order, from `RendererStats::PassGpuMs` |
| `DrawCalls`, `Instances`, `Triangles` | float | means per frame |
| `GpuMemoryBytes` | int | maximum over the measured frames |
| `LuaMemoryKB` | int | maximum over the measured frames |
| `ScriptErrors` | int | script errors logged during the run |

**Batch modes:** `--run-tests` (with `--test-filter`, `--test-report`, `--coverage`, `--coverage-report`), `--run-batch`, `--export`, `--generate-script-docs`, `--generate-docs` and `--benchmark`.
- They are mutually exclusive, and each exits when done.
- They work with or without `--headless`. CI and agents always pass `--headless`.
- `--test-filter` accepts a glob over test names (`*`, `?`) or `tag:<Tag>` ([§9.8.2](09-Scripting.md)).
- The default `--test-report` path is `<Project>/.basalt/test-results/junit.xml`, as in [§9.8.2](09-Scripting.md).

**NOTE (implementation).** All six batch modes are implemented, and the two generated references are
checked against the code that generates them. Four points:

- The run needs no project, and neither does the document: `AgentCommands.md` is rendered from the
  `CommandRegistry`, which the layer builds whether or not a project is open. The write happens in the
  first frame (`EditorLayer::UpdateDocs`), because the registry does not exist until the layer is attached.
- `Editor/Source/Editor/Rpc/AgentCommandsDoc.{h,cpp}` holds the rendering as a function of the registry
  (`BuildAgentCommandsMarkdown`), so a test can render a registry of its own and check every rule of the
  file without running an editor.
- The file's **Example** is the command's *params*. [§11.2.1](11-AgentControl.md) says an `Example` is
  `{ "Params": ..., "Result": ... }`, and the registry stores the params alone; every command would have
  to grow a result each before the file could claim otherwise. The header of the generated file says so, and
  the section is called "Example params" rather than "Example".
- The committed `Docs/AgentCommands.md` and `Docs/ScriptingAPI.md` are the generated files and nothing
  edits them by hand. `Editor: the committed references are the ones the registry renders` writes both
  from a running editor and compares them with the checked-in copies line by line, and CI regenerates
  `ScriptingAPI.md` with the `GenerateScriptDocs` target and fails on any diff. A command registered
  without the file being regenerated therefore fails a test rather than misleading every agent.

**Exit codes** (the meanings of [§1.9.3](01-Architecture.md), applied to the editor):

| Code | Editor situations |
|---|---|
| 0 | normal quit; `--run-tests` matched ≥ 1 test and all passed (and, with `--coverage`, the coverage is complete); `--run-batch` every request succeeded; `--export` succeeded including the smoke test; `--generate-script-docs` or `--generate-docs` wrote its files; `--benchmark` wrote its report |
| 1 | a test failed or errored, no test matched the filter, the coverage is incomplete, a batch request failed, the export or its smoke test failed, the docs could not be written, or `--benchmark` could not start play or write its report |
| 2 | usage error, including a batch file that does not parse or does not match the schema of §10.1.4.2 |
| 3 | fatal startup error: the project could not be created or opened (missing, invalid, newer format, or locked by another editor, §10.6.2), the RPC server could not start (port in use, info file not writable), or no suitable Vulkan device was found (without `--null-gpu`) |
| other | crash (re-raised by the crash handler, [§1.9.3](01-Architecture.md)) |

#### 10.1.4.1 `--run-tests` output

The run goes through the same code path as `test.run` (§11.4.19). For each test, one line goes to stdout as it finishes:

```
PASS  Movement           (412 frames, 0.84 s)
FAIL  LineClear          (300 frames, 0.61 s)  Tests/LineClear.test.lua:9: expected 1, got 0
FAIL  GameOver           (3600 frames, 6.02 s)  timed out after 3600 frames
FAIL  Pause              (12 frames, 0.03 s)    Scripts/Board.lua:88: attempt to index a nil value (field 'Text')
ERROR Broken             (0 frames, 0.00 s)     Tests/Broken.test.lua: test file must define exactly one of Run or Tests
```

- Statuses follow [§9.8.2](09-Scripting.md): a timeout or a script error is a failure (`FAIL`), and `ERROR` means the test file itself is invalid.
- Then a summary line: `Tests: 1 passed, 3 failed, 1 errored (5 total) in 7.50 s`. With `--coverage`, a final line `Coverage: 412/412 API entries` follows. If coverage is incomplete, the line is `Coverage: 409/412 API entries; uncovered: Physics.SphereCast, UI.DrawImage, Storage.Delete`.

- The JUnit XML is written to `--test-report`: one `<testsuite name="<ProjectName>">` with one `<testcase classname="<ProjectName>" name="<TestName>" time="<seconds>">` per test, and a `<failure message="...">` element carrying the last 50 log records for failed tests.
- Exit code 0 only if at least one test matched and every matched test passed.

#### 10.1.4.2 `--run-batch` file and output

```json
{
  "Format": "Batch",
  "Version": 1,
  "StopOnError": true,
  "Requests": [
    { "Method": "project.new", "Params": { "Directory": "/home/ci/Games/Demo", "Name": "Demo" } },
    { "Method": "entity.create", "Params": { "Name": "Floor", "Components": { "Mesh": { "Mesh": "engine://Meshes/Plane" } } } },
    { "Method": "component.set", "Params": { "Entity": { "$ref": "1.ID" }, "Component": "Transform", "Fields": { "Scale": [20, 1, 20] } } },
    { "Method": "project.save", "Params": {} }
  ]
}
```

- Requests run **in order** through the normal dispatcher. Frame-spanning commands and job commands are allowed: each request waits until it completes (for jobs, until the job finishes) before the next one starts.
- `$ref` uses the grammar in §11.4.22. The index refers to an earlier request in this file.
- With `StopOnError: true` (the default), the first failure stops the batch. With `false`, every request runs.
- There is no implicit save: unsaved changes are discarded at exit, with a `Warn` log.
- Output (stdout, or `--batch-output`):

```json
{
  "Format": "BatchResult",
  "Version": 1,
  "Ok": false,
  "Results": [
    { "Index": 0, "Method": "project.new", "Ok": true, "Result": { "Path": "/home/ci/Games/Demo/Demo.bsproj", "Directory": "/home/ci/Games/Demo" } },
    { "Index": 1, "Method": "entity.create", "Ok": true, "Result": { "ID": "4f0c2a9b8d7e6f51", "Path": "Floor", "UndoIndex": 1 } },
    { "Index": 2, "Method": "component.set", "Ok": false, "Error": { "code": -32003, "message": "Field 'Scale' expects Vec3", "data": { "Name": "ValidationFailed", "Errors": [ { "Path": "Fields.Scale", "Message": "expected array of 3 numbers" } ] } } }
  ]
}
```

- Exit code 0 only if every executed request succeeded. A file that does not parse or does not match this schema is a usage error (exit 2).

> **NOTE (implementation, M10.10)** — `--run-batch` is implemented as described, with four things recorded:
>
> 1. **The file is not the `batch` command.** The `batch` command (§11.4.22) runs its requests inside one handler call and is atomic: a failure anywhere rolls the whole batch back. A file runs one request per frame slice, through the real dispatcher, so a frame-spanning or a job command finishes before the next request starts and nothing is rolled back. Both use the same `$ref` grammar, whose implementation now lives in `Editor/Source/Editor/Rpc/BatchFile.{h,cpp}` and is shared.
> 2. **A request validates its own parameters before it runs.** Parameters only reach a handler through `RpcServer`, which validates them there; a request that arrives from a file is not on that path, so the runner looks the method up in the registry (`-32601` if absent) and runs `SchemaValidator` (`-32003` with the same `Errors` list if it does not match). A bad request therefore appears in `Results` as an error rather than as a crash or as a handler's own complaint.
> 3. **The file is read twice.** `EditorApp` reads it before the application exists, so a malformed file is a usage error printed to stderr with exit 2 and no window or GPU context. `EditorApplication` reads it again, the way the RPC options are read, and logs Critical instead of throwing at a caller already inside a running editor.
> 4. **The result is written last, whole.** Every request's entry is kept in order; when the last one is answered the `BatchResult` document is written to `--batch-output` (or dumped to stdout), the process exit code is set to 0 or 1, and the editor closes on the following frame. `--batch-output` without `--run-batch` is a usage error.

#### 10.1.4.3 `--export` output

The export runs as `export.build` (§11.4.20) with `OutputDir` = the option value. Progress lines go to stdout:

```
[export] Validate ... ok (0 errors, 2 warnings)
[export] Collect ... 143 assets
[export] Cook ... 143/143
[export] Pak ... Tetris.pak (12.4 MB)
[export] Package ... /home/ci/Games/Tetris/Build/Linux/Tetris
[export] Smoke test ... passed (300 frames)
```

Each warning is printed as `[export] warning: <message>`. On failure the last line is `[export] FAILED: <message>`, and up to 50 log-tail lines are printed after it.

### 10.1.5 ImGui NVRHI renderer backend

API verified against: Dear ImGui `v1.93.1-docking` (`144727f`) — `imgui.h`, `backends/imgui_impl_glfw.h`, and `backends/imgui_impl_vulkan.cpp` read as the reference for the texture protocol.
API verified against: NVRHI `main` (`648f745`) — `include/nvrhi/nvrhi.h`.

`ImGuiRendererNvrhi` (`Editor/Source/Editor/ImGui/ImGuiRendererNvrhi.{h,cpp}`) draws ImGui's `ImDrawData` with NVRHI. It is created once by `ImGuiLayer` in windowed mode and destroyed at shutdown. Main thread only. It uses the **new texture protocol** (`ImGuiBackendFlags_RendererHasTextures`, `ImTextureData`): 02 compiles ImGui with `IMGUI_DISABLE_OBSOLETE_FUNCTIONS`, which removes the legacy `ImFontAtlas::GetTexDataAsRGBA32` and the `ImDrawCallback_ResetRenderState` macro, so neither may be used.

**Public operations:**

| Operation | Inputs | Output | Behaviour |
|---|---|---|---|
| `Initialize` | `nvrhi::IDevice*`, the swapchain `nvrhi::IFramebuffer*` (for its `getFramebufferInfo()`) | `Result<void>` | Creates every object in the resource table below. Sets `io.BackendRendererName = "EngineNvrhi"` and `io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures`. Sets `ImGui::GetPlatformIO().DrawCallback_ResetRenderState` to the backend's own empty marker function (used only as an identity to compare against). If a shader blob is missing or any NVRHI object is null it returns `ErrorCode::DeviceError`; the editor logs Critical and exits with code 3 (§10.1.4). |
| `Shutdown` | — | — | For every `ImTextureData*` in `ImGui::GetPlatformIO().Textures` with `RefCount == 1`: destroys its texture (below). Clears the texture cache, calls `ImGui::GetPlatformIO().ClearRendererHandlers()`, clears both backend flags and `io.BackendRendererName`. |
| `Render` | `nvrhi::ICommandList*` (open), target `nvrhi::IFramebuffer*`, `ImDrawData*` | — | Steps below. Does nothing when `DisplaySize × FramebufferScale` is 0 in either axis (minimized window). |
| `GetTextureID` | `nvrhi::ITexture*` | `ImTextureID` | For engine textures shown with `ImGui::Image` (`ImTextureRef` is constructible from `ImTextureID`). Inserts or refreshes the cache entry with `LastUsedFrame = FrameIndex`. |
| `DeclareTextureState` | `nvrhi::ITexture*`, `nvrhi::ResourceStates` | — | The prior state of a texture the backend did not create (below). Recorded per texture; `Render` applies every declaration of the frame to the command list before it samples anything, and `EndFrame` drops them. |
| `EndFrame` | — | — | Increments `FrameIndex`; erases unpinned cache entries unused for more than 3 frames. |

**Resources** (all owned by the backend, created in `Initialize` unless noted):

| Resource | NVRHI type | Description |
|---|---|---|
| Vertex and pixel shaders | `nvrhi::ShaderHandle` ×2 | `ImGuiVS`, `ImGuiPS` (below) |
| Input layout | `nvrhi::InputLayoutHandle` | 3 `nvrhi::VertexAttributeDesc` in buffer 0, stride 20: `POSITION` `RG32_FLOAT` offset 0, `TEXCOORD` `RG32_FLOAT` offset 8, `COLOR` `RGBA8_UNORM` offset 16 (the default `ImDrawVert`) |
| Binding layout | `nvrhi::BindingLayoutHandle` | `Texture_SRV(0)`, `Sampler(0)`, `PushConstants(0, 16)` |
| Sampler | `nvrhi::SamplerHandle` | linear min/mag/mip (`setAllFilters(true)`), clamp-to-edge on U, V, W |
| Pipeline | `nvrhi::GraphicsPipelineHandle` | state table below; recreated when the target framebuffer's info differs from the one it was built for |
| Vertex and index buffers | `nvrhi::BufferHandle`, one pair per frame in flight (2) | device-local; `isVertexBuffer` / `isIndexBuffer`; initial state `VertexBuffer` / `IndexBuffer`, `keepInitialState = true`. Initial capacity 65,536 vertices and 131,072 indices (`ImDrawIdx` = 16-bit, the ImGui default). When a frame needs more, the buffer is recreated at the next power of two ≥ the need; buffers never shrink. |
| Texture cache | map `ImTextureID` → entry `{ TextureHandle, BindingSetHandle, LastUsedFrame (uint32), Pinned (bool) }` | the `TextureHandle` keeps the texture alive while cached; `Pinned` entries belong to ImGui-owned textures and are never aged |
| `FrameIndex` | uint32, starts 0 | frame counter used for ageing |

`ImTextureID` (64-bit by default) holds the `nvrhi::ITexture*` value, cast through `uintptr_t`. The same rule applies to engine textures and to ImGui-owned textures.

**Shaders:** `Editor/Shaders/ImGui.hlsl` defines `ImGuiVS` and `ImGuiPS`. It is listed in `Editor/Shaders/Shaders.cfg`, compiled by the `EditorShaders` ShaderMake run ([§2.2](02-RepoAndBuild.md)) and loaded as `engine://Shaders/Editor/ImGui_ImGuiVS.spirv` and `engine://Shaders/Editor/ImGui_ImGuiPS.spirv` (`ShaderLibrary::Get("Editor/ImGui", "ImGuiVS", nvrhi::ShaderType::Vertex)` and `Get("Editor/ImGui", "ImGuiPS", nvrhi::ShaderType::Pixel)`, [§6.3](06-Renderer.md)). Their contract:
- VS input: position float2, UV float2, colour float4 (from RGBA8_UNORM).
- Push constants (16 bytes): `Scale` float2 at offset 0, `Translate` float2 at offset 8. Clip position = `pos × Scale + Translate`, with `Scale = (2 / DisplaySize.x, 2 / DisplaySize.y)` and `Translate = (−1 − DisplayPos.x × Scale.x, −1 − DisplayPos.y × Scale.y)`. The renderer's projection convention ([§6.2](06-Renderer.md)) decides the sign of the Y axis; the golden test below verifies it.
- PS output = vertex colour × the sampled texture, with no colour-space conversion: ImGui colours are sRGB values and the swapchain is UNORM ([§6.10](06-Renderer.md)).

**Pipeline state:**

| State | Value |
|---|---|
| Primitive | triangle list |
| Rasterizer | cull none, scissor enabled, fill solid |
| Depth / stencil | disabled |
| Blend, render target 0 | colour `SrcAlpha` / `InvSrcAlpha` / `Add`; alpha `One` / `InvSrcAlpha` / `Add` |
| Target format | the swapchain format (`BGRA8_UNORM`) |

**ImGui-owned textures** (the font atlas, including glyphs added on demand). At the start of `Render`, for each `ImTextureData* tex` in `*drawData->Textures` (when the pointer is non-null) whose `Status != ImTextureStatus_OK`:

| `tex->Status` | Action |
|---|---|
| `ImTextureStatus_WantCreate` | Create an `nvrhi::Texture` of `tex->Width × tex->Height`, `RGBA8_UNORM` (only `ImTextureFormat_RGBA32` is accepted; any other format asserts in Debug and the texture is skipped in Release with one Error), initial state `ShaderResource`, `keepInitialState = true`. Upload all pixels with `commandList->writeTexture(texture, 0, 0, tex->GetPixels(), tex->Width × 4)`. Create its binding set, add a **pinned** cache entry, then `tex->SetTexID(id)` and `tex->SetStatus(ImTextureStatus_OK)`. |
| `ImTextureStatus_WantUpdates` | Upload the **whole** texture again with `writeTexture` (NVRHI writes whole subresources; `tex->UpdateRect` and `tex->Updates` are not used), then `tex->SetStatus(ImTextureStatus_OK)`. |
| `ImTextureStatus_WantDestroy` | Only when `tex->UnusedFrames ≥ 2` (frames in flight): erase the cache entry, `tex->SetTexID(ImTextureID_Invalid)`, `tex->SetStatus(ImTextureStatus_Destroyed)`. Otherwise wait for a later frame. |

**Basalt textures** shown through `GetTextureID`: the Viewport and Game View `Output` targets (RGBA8_UNORM, already sRGB-encoded), thumbnails (RGBA8_UNORM) and editor icons (RGBA8_UNORM). Because a cache entry holds a `TextureHandle`, a texture shown by a panel stays alive for at least 3 frames after its last use.

An engine texture has no history in the backend's command list, and NVRHI refuses to bind one whose prior state it does not know, so the code that wrote it declares the state its last pass left it in with `DeclareTextureState` before the panel draws it: `RenderTarget` for a Viewport `Output` (the editor never presents it, so the post chain leaves it as a colour attachment) and `ShaderResource` for a texture the asset pipeline uploaded. Without the declaration the frame logs one Error per texture and the image is not drawn.

**`Render` steps:**
1. Process ImGui-owned texture requests (table above).
2. Copy every draw list's vertices and indices, concatenated in list order, into this frame's buffer pair with `commandList->writeBuffer` (growing the buffers first if needed).
3. For each draw list, for each `ImDrawCmd`, with running offsets `globalVtx` and `globalIdx` (the totals of the previous lists):
   1. If `UserCallback` is set: when it equals the marker stored in `DrawCallback_ResetRenderState`, mark the graphics state dirty; otherwise call `UserCallback(drawList, cmd)`. Continue with the next command. (`DrawCallback_SetSamplerLinear` / `DrawCallback_SetSamplerNearest` are left null; the editor never uses them.)
   2. Scissor = `(ClipRect − DisplayPos) × FramebufferScale`, clamped to the framebuffer. Skip the command if it is empty.
   3. Look up `cmd->GetTexID()` in the cache. A missing entry asserts in Debug; in Release the command is drawn with the atlas texture and one Error is logged.
   4. `setGraphicsState` with the pipeline, the target framebuffer, one viewport covering `DisplaySize × FramebufferScale`, the scissor, the texture's binding set, vertex buffer slot 0 and the 16-bit index buffer; then `setPushConstants` with the 16 bytes above.
   5. `drawIndexed` with `vertexCount = ElemCount`, `instanceCount = 1`, `startIndexLocation = IdxOffset + globalIdx`, `startVertexLocation = VtxOffset + globalVtx`.

**Platform backend (GLFW):** `ImGui_ImplGlfw_InitForVulkan(window, true)` is called after the engine `Window` has installed its own GLFW callbacks, so ImGui chains to them. `ImGui_ImplGlfw_NewFrame()` runs in `ImGuiLayer::Begin()`, before `ImGui::NewFrame()`; `ImGui_ImplGlfw_Shutdown()` runs at shutdown before the ImGui context is destroyed. API verified against: GLFW `3.5.1` (`d9d6f0f`) — `include/GLFW/glfw3.h`.

**Fonts and DPI** (ImGui 1.92+ dynamic fonts: the atlas grows on demand, so it is never rebuilt by hand):
- Inter Regular and Inter Bold (`engine://Resources/Fonts/Inter-Regular.ttf`, `engine://Resources/Fonts/Inter-Bold.ttf`, OFL), resolved to file paths and added with `io.Fonts->AddFontFromFileTTF(path)` (size argument left at its default 0). `engine://` is mounted at the executable directory (02 §2.3.4), which is why the fonts sit under `Resources/`.
- `style.FontSizeBase = EditorSettings.FontSize` (default 15, range 10–24).
- **ImGui works in logical window coordinates.** `ImGui_ImplGlfw_NewFrame` reports `io.DisplaySize` as the window size in screen coordinates and `io.DisplayFramebufferScale` as the framebuffer/window ratio, and its mouse input is in that same space, so the renderer maps ImGui pixels to target pixels with `FramebufferScale` (step 3.2 above) and `style.FontScaleDpi` stays at 1. Setting it to `Window::GetContentScale().y` as well would scale every widget twice, and a `WindowContentScaleEvent` therefore needs no ImGui work at all; the window resize the scale arrives with is what `Begin` picks up.

**Theme** (`ImGuiLayer::ApplyTheme`). `ImGui::StyleColorsDark()` first, so a colour the table below does not name is still a sensible one, then four greys and the accent `#E8A33D`:

| | `#0E1013` | `#16191D` | `#21252B` | `#2E333B` |
|---|---|---|---|---|
| name | deepest | surface | raised | lifted |
| used for | what shows between panels, scrollbar troughs | a window or child's own surface | a control on it | a control under the cursor, a hovered header |

- `line` `#2E333B` is `Border`, `Separator` and the only edge anything gets; `BorderShadow` is transparent.
- The accent is spent on state, never on decoration: `CheckMark`, `SliderGrab`, `NavCursor`, `ButtonActive` at 45%, `SeparatorActive`, `ResizeGripActive`, `TabSelectedOverline`, and a 28% wash (`accentDim`) for `HeaderActive` (the selected row of a list), `TextSelectedBg` and `SeparatorHovered`. A selected row is therefore a wash of the accent and not a solid block of it, and the selected tab is marked by its overline and not by filling it.
- Text `#E0E3E8`, disabled `#8B919B`.
- Shapes: `WindowRounding` and `PopupRounding` 6, `ChildRounding` / `FrameRounding` / `GrabRounding` 4, `ScrollbarSize` 12, `GrabMinSize` 12, `WindowBorderSize` and `PopupBorderSize` 1, `ChildBorderSize` / `FrameBorderSize` / `TabBorderSize` 0, `WindowPadding` (10, 10), `FramePadding` (6, 4), `ItemSpacing` (8, 5), `ItemInnerSpacing` (6, 4), `IndentSpacing` 18, `TabBarBorderSize` 0, `WindowTitleAlign` (0, 0.5).
- `ImGuiCol_CheckboxSelectedBg` is `raised`: ImGui 1.93 gives a *checked* checkbox a background of its own, and leaving it at the default makes every ticked control in the editor look selected.

**Panel shadows** (`ImGuiLayer::DrawPanelShadows`, end of `BeginDockFrame`). ImGui has no shadow and a shadow belongs *under* its window, so the rings go into the **dockspace host's** draw list: the host is submitted first, so what is appended there lands over its background and under every panel, and only the ring outside a panel survives. Five concentric filled rects per visible window, 1.6 px apart, 2 px down and right, alpha 0.055 rising to 0.19 at the innermost, rounded with `WindowRounding`. Docked panels tile the dockspace, so between two of them the neighbour covers the ring and the 1 px border is the separation; what the shadow is for is the windows that float -- the launcher, the modals, the popups -- and the outer edge of the dock.

**Editor icons** (`Editor/Source/Editor/ImGui/EditorIcons`). Every glyph the editor draws in its own chrome lives in `Editor/Resources/Icons/*.png`, 32×32 white-on-transparent, generated by `Tools/generate_editor_icons.py` and drawn by `UiIcon`'s 46 names. They are packed into **one** 256×192 `RGBA8_UNORM` atlas (8 columns, 32 px cells) at start-up and drawn as sub-rects, because the ImGui backend's sampler is linear with clamped edges, so 32→16 px filtering is smooth and one texture is one binding. `RGBA8`, not `SRGBA8`, to match `ThumbnailCache`'s texture format: a glyph and the picture beside it must decode the same way. UVs are inset by half a *texel* so a linear tap at the border of one glyph cannot reach the glyph beside it.
- `EditorIcons::DrawAt(position, icon, size, tint)`; `EditorIcons::Button(id, icon, tooltip, size, state)` draws an `InvisibleButton` with a frame and the glyph, and returns whether it was pressed. `ButtonState` is `Normal`, `Accent` (the accent glyph, no fill -- Play) or `On` (a filled frame with an accent glyph -- the selected gizmo mode, the Stats toggle). Two independent booleans would read as four states, one of them nonsense.
- An icon button is an `InvisibleButton` and a drawn frame, not `ImGui::Button("")`: a textless button collapses to the frame padding, so every icon button would be a different size from the next. `ImGui::BeginDisabled` works on it and `GetStyleColorVec4` already applies `Style.Alpha`, so a disabled glyph dims for free.
- The atlas is uploaded through `EditorIcons`' own command list and every draw names it through `ImGuiRendererNvrhi::GetTextureID`, which is what keeps the backend's cache entry alive; a draw command naming the raw texture trips the backend's assertion.
- With no device (a `--null-gpu` process) the atlas is never built, `IsReady()` is false, and every caller falls back to a text button or a first letter.

**Tree rows** (`Editor/Source/Editor/ImGui/TreeRows`). The editor has two trees -- the hierarchy (§10.3.3) and the folder navigation (§10.3.5) -- and they are the same widget, so the layout is written once here: the metrics (an 18 px glyph column, a 16 px step per level, the gaps), `LayoutRow` for where a row's arrow, glyph and label go, `NodeFlags` for the tree node, `PlaceNode` for putting the cursor on the node, `LabelPosition`/`TextCentreY`/`GlyphTop` for the vertical alignment, and `Record`/`DrawLines` for the guide lines.
- **A tree node is submitted with an empty label.** ImGui draws a node's arrow and its text as one item, so a glyph cannot go between them by moving the cursor; giving the node no label takes the arrow, the open state and the hit box from ImGui and lets the panel draw the glyph and the label where it wants them.
- `NoTreePushOnOpen` comes with it: the indent is then the panel's business alone. Left to ImGui, `IndentSpacing` (18) stacks on the panel's step (16) and a tree opens at nearly twice the depth it was saved at.
- The node is placed with a **screen** position and not `ImGui::SameLine`: SameLine's offset is measured from the window's origin, and a panel's rows live inside a docked child window, so an offset from the row puts the node a window-width to the right of the row it belongs to.

**Native file dialogs** (nativefiledialog-extended). API verified against: nativefiledialog-extended `v1.4.1` (`65b2f07`) — `src/include/nfd.h`, `src/include/nfd_glfw3.h`.
- `ImGuiLayer` calls `NFD_Init()` at creation (windowed only) and `NFD_Quit()` at shutdown. On Linux it calls `NFD_SetDisplayPropertiesFromGLFW()` after `NFD_Init()`.
- Every dialog uses the UTF-8 `_With` variants (`NFD_OpenDialogU8_With`, `NFD_PickFolderU8_With`), with `parentWindow` filled by `NFD_GetNativeWindowFromGLFWWindow` (from `nfd_glfw3.h`, included with the platform's `GLFW_EXPOSE_NATIVE_*` define). Returned paths are freed with `NFD_FreePathU8`.
- Results: `NFD_OKAY` → use the path; `NFD_CANCEL` → do nothing; `NFD_ERROR` → log Error with `NFD_GetError()` and show it in the status bar.
- Uses: Open Project… (filter name "Basalt Project", spec `bsproj`), New Project… (folder picker for the parent directory) and Export… (folder picker for `OutputDir`, then the same job as `export.build` with its defaults, §11.4.20).
- **A folder dialog has a second half.** `ImGuiLayer::TryPickNativeFolder(title, start, out)` is the platform half and returns false when NFD has no backend -- which is every headless and container Linux process, and every process §10.9 drives. `ImGui/FolderBrowser` is the editor's own modal folder browser for that case: a path field (Enter navigates), a list of sub-folders with folder glyphs (dot-folders hidden, `..` first, single-click selects, double-click enters) and "Choose this folder". It is a peer of the dialog, not a fallback of last resort: an agent with no desktop has to be able to choose a folder too.
- **One browser, one raiser.** The browser is a single instance and its popup is raised by the window that draws it, on the first frame after
  `Open` rather than on every frame: Dear ImGui resolves a popup's id against the id stack of the window that is current when it is asked for,
  so a `OpenPopup` from a Browse button and a `BeginPopupModal` from the browser named two different popups and the button did nothing at all,
  and re-raising it every frame re-opened the picker the moment its answer closed it. The chrome therefore tracks which window raised the
  browser and only that window draws it.

**Tests** (in `BasaltEditorTests`, `Gpu` suite):
- `ImGuiRenderer: golden frame`: given a fixed ImGui frame (a window with text, a coloured button and an image), when it is rendered through the backend into an offscreen target, then it matches the golden image.
- `ImGuiRenderer: buffer growth`: given a draw list with more than 65,536 vertices, when it is rendered, then the buffers grow to the next power of two and no validation error occurs.
- `ImGuiRenderer: texture cache ageing`: given an engine texture shown once, when 3 more frames pass, then the cache still holds it; after the 4th frame it is released.
- `ImGuiRenderer: atlas updates`: given new glyphs requested at runtime, when the frame renders, then `WantUpdates` is handled and the texture status returns to `ImTextureStatus_OK`.

## 10.2 Project format

### 10.2.1 Folder layout

```
MyGame/
├── MyGame.bsproj            # project file (§10.2.2)
├── Assets/                 # every asset the game uses, each with a .meta sidecar (§4.1)
│   ├── Scenes/  Prefabs/  Scripts/  Materials/  Models/  Textures/  HDRIs/  Audio/  Fonts/
├── Tests/                  # *.test.lua (§9.8); not assets, not exported
├── .luarc.json             # LuaLS configuration (generated)
├── .gitignore              # generated
├── Cache/                  # derived data and thumbnails (gitignored)
├── Build/                  # export output (gitignored)
└── .basalt/                # per-machine editor state (gitignored)
    ├── rpc.json            # RPC connection info (§11.2.2)
    ├── session.lock        # editor instance lock (§10.6.2)
    ├── EditorState.json    # last scene, camera per scene, panel state (§10.7)
    ├── layout.ini          # ImGui dock layout
    ├── Storage.json        # Lua Storage during play-in-editor (§9.6)
    ├── autosave/           # autosaves (§10.6.1)
    ├── screenshots/        # viewport.screenshot output
    ├── test-results/       # junit.xml and test screenshots (§9.8)
    ├── logs/               # editor log files; editor-stdout.log when started by basaltctl
    └── types/engine.d.lua  # generated LuaLS type stubs (§9.7)
```

### 10.2.2 `.bsproj` file

The `.bsproj` is JSON, written with the rules in [§3.11](03-CoreSystems.md): pretty-printed, keys in this order, fields equal to their default omitted on save. Asset references are 16-hex-digit handles.

This chapter owns the file. The semantics of each section belong to the subsystem that consumes it, so the tables below point to the owning chapter. **The exporter copies the sections `Window`, `Input`, `Physics`, `Rendering`, `Audio` and `Scripting` verbatim into `game.json`** ([§12.4](12-Export.md)), so their keys must be identical in both files. `Settings.Test` and `Settings.Export` are not copied. `Settings.Test`'s `Seed` is written instead as the manifest-only top-level `game.json` key `SmokeTestSeed` (int, used only with `--smoke-test`, [§12.4](12-Export.md)). `SmokeTestSeed` is never a `.bsproj` key.

**Top-level fields:**

| Field | Type | Default | Rules |
|---|---|---|---|
| `Format` | string | `"Project"` | must equal `"Project"` |
| `Version` | int | `1` | project file format version. Newer than supported → open fails (`ValidationFailed`; CLI exit code 3). |
| `Name` | string | — (required) | `^[A-Za-z][A-Za-z0-9 _-]{0,63}$`. Also the exported package name ([§12.2.1](12-Export.md) E009). |
| `EngineVersion` | string | engine version that created it | semver. Informational; the editor logs `Warn` if the major version differs. |
| `Company` | string | `"DefaultCompany"` | 1–64 chars from `[A-Za-z0-9 _-]`. Used in `user://` paths ([§3.8](03-CoreSystems.md)); export warns while it is the default (W006). |
| `GameVersion` | string | `"0.1.0"` | `^\d{1,5}\.\d{1,5}\.\d{1,5}$` |
| `BundleIdentifier` | string | `""` | empty = derived at export as `com.<company>.<name>` ([§12.4](12-Export.md)); otherwise reverse-DNS `^[a-z][a-z0-9-]*(\.[a-z0-9-]+)+$`, checked by `ProjectFile::FromJson` |
| `Icon` | asset handle (Texture2D) or null | null | null = the engine's default icon; must be a square PNG ≥ 256×256 (E012) |
| `StartupScene` | asset handle (Scene) | the `Main.scene` created by `project.new` | must be in `BuildScenes` (E002) |
| `BuildScenes` | array of asset handles (Scene) | `[StartupScene]` | 1–256, unique |
| `AlwaysInclude` | array of asset handles | `[]` | assets packed even if nothing references them ([§4.6](04-AssetSystem.md)) |
| `Settings` | object | all defaults | sections below |

**`Settings.Window`** (consumer: `Window`, [§3.6](03-CoreSystems.md) and [§12.4](12-Export.md))

| Field | Type | Default | Range / values |
|---|---|---|---|
| `Title` | string | project `Name` | 1–128 chars |
| `Width` | int | 1280 | 320–7680 |
| `Height` | int | 720 | 240–4320 |
| `Fullscreen` | bool | false | |
| `Resizable` | bool | true | |

`VSync` is not a `Window` field; it is in `Settings.Rendering` below.

**`Settings.Input`** (owner: [§3.6.4](03-CoreSystems.md))

| Field | Type | Default | Range / values |
|---|---|---|---|
| `Actions` | array of `{ Name, Bindings }` | the 7 defaults in §10.2.3 | names `^[A-Za-z][A-Za-z0-9_]{0,63}$`, unique; 0–16 bindings each |

A binding object has exactly the fields of the binding JSON schema in [§3.6.4](03-CoreSystems.md):

| Field | Type | Used when `Type` is | Values |
|---|---|---|---|
| `Type` | enum | all | `Key`, `MouseButton`, `GamepadButton`, `GamepadAxis` |
| `Key` | enum | `Key` | a `KeyCode` name (`A`–`Z`, `D0`–`D9`, `Space`, `Escape`, `Enter`, `Left`, `Right`, `Up`, `Down`, `LeftShift`, `LeftControl`, `F1`–`F25`, `KP0`–`KP9`; the complete list is the `KeyCode` enum in [§3.6.3](03-CoreSystems.md)) |
| `Button` | enum | `MouseButton` | `Left`, `Right`, `Middle`, `Button4`–`Button8` |
| `Button` | enum | `GamepadButton` | `A`, `B`, `X`, `Y`, `LeftBumper`, `RightBumper`, `Back`, `Start`, `Guide`, `LeftThumb`, `RightThumb`, `DpadUp`, `DpadRight`, `DpadDown`, `DpadLeft` |
| `Axis` | enum | `GamepadAxis` | `LeftX`, `LeftY` (+ = up), `RightX`, `RightY` (+ = up), `LeftTrigger`, `RightTrigger` (0–1) |
| `Threshold` | float, default 0.5 | `GamepadAxis` | signed, `|Threshold|` in 0.05–1. A positive value is active when `axis ≥ Threshold`; a negative value is active when `axis ≤ Threshold`. |

- Gamepad bindings read every connected gamepad.
- **Actions are one-directional with values in [0, 1].** Opposite directions are two actions (`MoveLeft` / `MoveRight`).
- Down, pressed, released and injection semantics are defined in [§3.6.3](03-CoreSystems.md).
- Stick and trigger dead zones are fixed there (radial 0.15, triggers 0.05) and are not a project setting.

**`Settings.Physics`** (owner: [§7.9](07-Physics.md))

| Field | Type | Default | Range / values |
|---|---|---|---|
| `Gravity` | Vec3 (m/s²) | `[0, -9.81, 0]` | each component −1000–1000. A scene's `Settings.Gravity` overrides it ([§5.5](05-ECS-Scene.md)). |
| `FixedRate` | int (Hz) | 60 | 30–240. `FixedDeltaTime = 1 / FixedRate` ([§3.7](03-CoreSystems.md)). |
| `MaxFixedStepsPerFrame` | int | 5 | 1–16 |
| `Layers` | array of string | `["Default", "Static"]` | 2–16 unique names `^[A-Za-z0-9_]{1,32}$`. Index = Jolt object layer. Entries 0 and 1 are fixed as `Default` and `Static`. |
| `Collisions` | object: layer name → array of layer names | every layer collides with every layer | Names must exist. Symmetrised on load (union). A layer missing as a key collides with everything. |
| `MaxBodies`, `MaxBodyPairs`, `MaxContactConstraints` | int | 65536, 65536, 10240 | 1024–1048576 |
| `TempAllocatorMB` | int | 16 | 4–512 |
| `WorkerThreads` | int | −1 | −1 (hardware threads − 1) or 1–64 |

**`Settings.Rendering`** (owner: [§6.11](06-Renderer.md); exactly the four `RenderSettings` keys)

| Field | Type | Default | Range / values |
|---|---|---|---|
| `Quality` | enum | `Medium` | `Low`, `Medium`, `High`, `Ultra` |
| `VSync` | bool | true | Forwarded to `Window::SetVSync`, applied at the next `BeginFrame`. Same value as `Renderer.Settings.VSync` ([§9.6](09-Scripting.md)). |
| `RenderScale` | float | 1.0 | 0.5–2.0 |
| `MaxShadowedPointLights` | int | 4 | 0–4 |

**`Settings.Audio`** (owner: [§8.7](08-Audio.md))

| Field | Type | Default | Range |
|---|---|---|---|
| `MasterVolume`, `MusicVolume`, `SFXVolume` | float | 1.0 each | 0–1 |
| `SampleRate` | int | 48000 | 22050–192000 |
| `MaxOneShotVoices` | int | 64 | 8–256 |
| `MuteWhenUnfocused` | bool | true | |

**`Settings.Scripting`** (owner: [§9.9](09-Scripting.md))

| Field | Type | Default | Range |
|---|---|---|---|
| `SoftMemoryLimitMB` | int | 512 | 64–8192 |
| `HardMemoryLimitMB` | int | 1024 | 128–16384; must exceed `SoftMemoryLimitMB` (else it is set to soft + 128 with a Warn, [§9.9](09-Scripting.md)) |
| `EditorTimeBudgetMs` | int | 2000 | 100–60000 (watchdog budget per top-level script call in the editor) |
| `RuntimeTimeBudgetMs` | int | 10000 | 0 (disabled) or 100–600000; Dist always uses 0 |

**`Settings.Test`** (owner: [§9.9](09-Scripting.md); not copied into `game.json`)

| Field | Type | Default | Range |
|---|---|---|---|
| `Seed` | int | 1 | 0–2^53. Seeds `Random`/`math.random` in deterministic play and in test runs. |
| `DefaultTimeoutFrames` | int | 3600 | 1–1000000. Used when a test file has no `TimeoutFrames`. |

**`Settings.Export`** (owner: [§12.2](12-Export.md); not copied into `game.json`)

| Field | Type | Default | Range / meaning |
|---|---|---|---|
| `SigningCommand` | string | `""` | 0–4096 bytes. Empty = no signing step. Otherwise a shell command line that the exporter runs after laying out the package, with the quoted absolute package path appended as the last argument ([§12.2](12-Export.md) step 9, `RunSigningCommand`). A non-zero exit code or a 600 s timeout fails the export (`job.wait` → `JobFailed`). `ProjectFile::FromJson` refuses a command longer than the limit, so the exporter is never handed one it cannot run; the panel draws it as `MaxSigningCommandBytes`. This is the hook behind Open Question Q7 ([17-OpenQuestions.md](17-OpenQuestions.md)). |

**Validation:**
- On load, any field outside its range or of the wrong type makes `OpenProject` fail with `ValidationFailed`, listing each JSON path and the reason. The editor never silently clamps a project file. The two exceptions are the ones the owning chapters define: `Collisions` symmetrisation, and unknown `Collisions` names (logged `Error`, entry ignored, [§7.9](07-Physics.md)).
- Unknown keys are preserved and re-saved, with one `Warn` log, as for scenes ([§5.5](05-ECS-Scene.md)).
- `project.setSettings` validates the merged result the same way before applying anything.

### 10.2.3 `project.new` skeleton (exact contents)

`NewProject(directory, name)` creates the following. Handles shown as `<new>` are fresh random UUIDs.

1. `<directory>/<name>.bsproj`:

```json
{
  "Format": "Project",
  "Version": 1,
  "Name": "Tetris",
  "EngineVersion": "1.0.0",
  "StartupScene": "<new: Main.scene handle>",
  "BuildScenes": [ "<new: Main.scene handle>" ],
  "Settings": {
    "Input": {
      "Actions": [
        { "Name": "MoveLeft",  "Bindings": [ { "Type": "Key", "Key": "Left" }, { "Type": "Key", "Key": "A" }, { "Type": "GamepadButton", "Button": "DpadLeft" }, { "Type": "GamepadAxis", "Axis": "LeftX", "Threshold": -0.5 } ] },
        { "Name": "MoveRight", "Bindings": [ { "Type": "Key", "Key": "Right" }, { "Type": "Key", "Key": "D" }, { "Type": "GamepadButton", "Button": "DpadRight" }, { "Type": "GamepadAxis", "Axis": "LeftX", "Threshold": 0.5 } ] },
        { "Name": "MoveUp",    "Bindings": [ { "Type": "Key", "Key": "Up" }, { "Type": "Key", "Key": "W" }, { "Type": "GamepadButton", "Button": "DpadUp" }, { "Type": "GamepadAxis", "Axis": "LeftY", "Threshold": 0.5 } ] },
        { "Name": "MoveDown",  "Bindings": [ { "Type": "Key", "Key": "Down" }, { "Type": "Key", "Key": "S" }, { "Type": "GamepadButton", "Button": "DpadDown" }, { "Type": "GamepadAxis", "Axis": "LeftY", "Threshold": -0.5 } ] },
        { "Name": "Jump",      "Bindings": [ { "Type": "Key", "Key": "Space" }, { "Type": "GamepadButton", "Button": "A" } ] },
        { "Name": "Fire",      "Bindings": [ { "Type": "MouseButton", "Button": "Left" }, { "Type": "Key", "Key": "LeftControl" }, { "Type": "GamepadAxis", "Axis": "RightTrigger", "Threshold": 0.5 } ] },
        { "Name": "Pause",     "Bindings": [ { "Type": "Key", "Key": "Escape" }, { "Type": "GamepadButton", "Button": "Start" } ] }
      ]
    }
  }
}
```

   - Every other field takes its default and is therefore omitted: `Company` `"DefaultCompany"`, `GameVersion` `"0.1.0"`, every other settings section.
   - `Window.Title` defaults to the project name.
   - Gamepad sticks report +Y = up ([§3.6.2](03-CoreSystems.md)), so `MoveDown` uses `Threshold: -0.5`.

2. `Assets/Scenes/Main.scene`: the `Default3D` scene template:

```json
{
  "Format": "Scene",
  "Version": 1,
  "Name": "Main",
  "Settings": {},
  "Entities": [
    {
      "ID": "<new>",
      "Name": "Main Camera",
      "Parent": null,
      "Components": {
        "Transform": { "Translation": [0, 2, 8], "Rotation": [-0.0871557, 0, 0, 0.9961947] },
        "Camera": {},
        "PostProcess": { "ExposureCompensation": 1.5, "Tonemapper": "KhronosNeutral" }
      }
    },
    {
      "ID": "<new>",
      "Name": "Directional Light",
      "Parent": null,
      "Components": {
        "Transform": { "Translation": [0, 5, 0], "Rotation": [-0.408218, 0.23457, 0.109382, 0.875426] },
        "DirectionalLight": {}
      }
    },
    {
      "ID": "<new>",
      "Name": "Sky Light",
      "Parent": null,
      "Components": {
        "SkyLight": { "Environment": "000000000000000f", "Intensity": 1.33, "_path": "engine://Environments/DefaultSky" }
      }
    }
  ]
}
```

   - The camera is pitched −10° (looking slightly down at the origin), with default perspective settings: FOV 60°, near 0.1, far 1000, `Primary`.
   - The light is yaw 30° then pitch −50°, intensity 3, with shadows.
   - `000000000000000f` is `DefaultSky`'s fixed built-in handle ([§4.2](04-AssetSystem.md)).
   - `SkyLight.Intensity` is 1.33, and `PostProcess` carries `ExposureCompensation` 1.5
     and `Tonemapper` `KhronosNeutral` rather than the component defaults of §6.4.3 and
     [06-Renderer.md §6.10.4](06-Renderer.md). The built-in sky is a photograph, and a
     partly cloudy sky photographs at close to middle grey already, so a frame metered to
     0.18 ([06-Renderer.md §6.10.3](06-Renderer.md)) reads a bright sky, treats it as over
     exposed and pulls the whole world down to grey — the first thing a new project sees
     looks dull through no fault of the renderer. The tone curve is the other half of it:
     ACES rolls a bright sky off toward white, so over the viewport's sky band the same
     radiance measures 0.098 saturation under ACES and 0.160 under Khronos PBR Neutral,
     with a wider spread of luma too; AgX is worse still at 0.074. It is the right curve
     for a frame with a sun in it and the wrong one for a sky, which is why the component
     default stays ACES and only the template changes. The stop and a half is what the sky
     is worth on top of the meter. Exposure is the lever that shows, because auto exposure
     follows a change in the sky's own radiance straight back down; the third of a stop of
     sky intensity is what the sky is worth next to the sun's default 3. All three are
     scene values in the template, so a project edits or removes them like any other
     setting, and none is an engine default.
   - The `Empty` template has `"Entities": []`.

3. `Assets/Scenes/Main.scene.meta`: `{ "Format": "AssetMeta", "Version": 1, "Handle": "<new>", "Type": "Scene", "ImporterVersion": 1, "Settings": {} }`.

4. Empty folders `Assets/Prefabs`, `Assets/Scripts`, `Assets/Materials`, `Assets/Models`, `Assets/Textures`, `Assets/HDRIs`, `Assets/Audio`, `Assets/Fonts` and `Tests`. Each contains an empty `.gitkeep` so git keeps it. The asset scanner ignores every file or folder whose name starts with `.`.

5. `.gitignore`:

```
Cache/
Build/
.basalt/
```

6. `.luarc.json`:

```json
{
  "runtime.version": "Lua 5.4",
  "workspace.library": [ ".basalt/types" ],
  "workspace.checkThirdParty": false,
  "workspace.ignoreDir": [ "Cache", "Build", ".basalt/autosave" ]
}
```

7. `.basalt/` with `types/engine.d.lua`, generated from `ScriptApiRegistry` ([§9.7](09-Scripting.md)).

**Failure handling:**
- If the directory exists and is not empty → `ValidationFailed` ("directory is not empty"), and nothing is written.
- Any write failure → everything created so far is deleted (`std::filesystem::remove_all` on the directory, but only if this call created it), and the error is returned as `ValidationFailed` with the OS message.

## 10.3 Panels

Every panel is an `EditorPanel` (abstract base class, `Editor/Source/Editor/Panels/`), owned by `EditorLayer` in a list in creation order, drawn in that order.

| Member | Kind | Contract |
|---|---|---|
| `GetName()` | pure virtual, returns `const char*` | unique; also the ImGui window name and the View menu label |
| `OnImGuiRender(EditorContext&)` | pure virtual | draws the panel's ImGui window; called once per frame in windowed mode when `IsOpen` |
| `OnEvent(EditorContext&, Event&)` | virtual, default does nothing | receives engine events ([§3.5](03-CoreSystems.md)) from `EditorLayer::OnEvent` |
| `IsOpen` | bool field, default true | toggled from the View menu; persisted in `EditorState.json` (§10.7.2) |

**Default dock layout** (also what View → Reset Layout restores):
- left column 20%: Scene Hierarchy;
- right column 25%: Inspector;
- bottom strip 28% of the height, as tabs: Content Browser (active), Console and Agent Activity;
- centre: Viewport.

Game View, Project Settings, Render Stats, Agent Activity and Editor Preferences start closed. Agent Activity opens automatically on the first RPC request of a session, unless the user has closed it in this project before (a flag in `EditorState.json`).

**Implementation notes (M9.8, panels that start closed):** `EditorPanel::IsOpenByDefault` is the panel's answer to "does the editor open
with this one showing"; `EditorLayer` applies it once when it creates the panels and View > Reset Layout applies it again, so the list of
closed panels lives with the panels rather than in the menu. Render Stats overrides it to false and docks in the right column beside the
inspector, where it appears when the View menu opens it.

**Implementation notes (M9.8, Render Stats):** the panel reads `RendererStats` from the viewport's `SceneRenderer`, which
`EditorLayer::GetViewportPanel` hands out, and smooths the per-pass GPU times with the section's alpha = 0.1, showing the raw sample in
the tooltip. The CPU frame time is the gap between two draws of the panel, because no subsystem publishes it. On a device that reports no
GPU timing the pass list is empty and the panel says so; the counts, the exposure read-back and the entity count are always there.

**Implementation notes (M9.8, Console):** the panel owns a copy of every record it has seen and pulls the rest out of the log's ring
buffer a page at a time with `Log::Query` -- the buffer is a ring, so a record the panel has not drawn yet can be evicted by a burst,
and re-querying from the start would redraw up to 10,000 rows a frame. The filters, Clear's sequence cut-off and the Collapse runs are
`ConsoleFilter::Matches` and `SelectConsoleRows`, which take the record vector and the filter and return the rows to draw; that is the
part the test of 13-Testing.md section 13.3.3 exercises, because ImGui itself is not driven by the suite. Rows are drawn through an
`ImGuiListClipper` so a full console costs the same as an empty one, and Clear hides records rather than dropping them: the ring buffer
belongs to `log.poll` as well.

**Implementation notes (M9.8):** the default dock layout of the table above is built by `ImGuiLayer::BeginDockFrame`, which the editor layer
calls after the menu bar and before the panels: it lays out the four regions once with ImGui's dock builder and records where each panel's
window goes. The layout is built before the first panel exists -- ImGui applies a dock request recorded for a window that does not exist yet
when that window is created -- so every panel is created in its region and the viewport's render target is never resized on startup.
`View > Reset Layout` rebuilds it.

The menu bar and the status bar are `EditorChrome`, which the layer draws around the panels: the menu bar first,
then the status bar's strip is taken out of the viewport's work area so the dockspace lays the panels out above it, then the panels, then the
dialogs and the status bar. The Entity menu and the hierarchy's create menu share `EntityFactory`, which turns one `BuiltinEntity` into one
scene-format document; the menu pushes it through `CreateEntityCommand`, so a created entity is undoable like any other edit.

**`Export…`** raises the folder picker of §10.3.11 over the project's `Build` directory and submits `export.build` ([§11.4.20](11-AgentControl.md))
with its defaults, `OutputDir` being the folder that was picked. It is the same job an agent gets -- the same validation, the same cook and the
same smoke test, refused with `Busy` while another export runs -- because it goes through the same dispatcher rather than a second copy of the
pipeline. The reply carries the job id and the job is then watched until it finishes: a failure opens no dialog of its own, it is logged as
`Export failed: <message>` under the `Editor` tag like every other menu action, which is where the Console panel reads it from.

`Project Settings` and `Editor Preferences` wait for the panels of §10.3.7 and §10.3.9, and Copy, Paste, Duplicate and Delete wait for the
hierarchy's clipboard to be reachable from outside the panel.

**Main menu bar:**

| Menu | Items |
|---|---|
| File | New Project…, Open Project…, Save Project, Close Project, New Scene, Open Scene…, Save Scene, Save Scene As…, Export…, Exit |
| Edit | Undo, Redo, Copy, Paste, Duplicate, Delete, Select All, Deselect, Project Settings, Editor Preferences |
| Entity | Create Empty, Create Camera, Create Directional Light, Create Point Light, Create Spot Light, Create Sky Light, Create Cube, Create Sphere, Create Plane, Create Capsule, Create Cylinder, Create Cone, Create Audio Source, Create Text |
| View | one toggle per panel, Reset Layout, Show Grid, Show Icons, Show Colliders |
| Play | Play/Stop, Pause/Resume, Step, Simulate (toggle), Deterministic (toggle) |
| Help | Open Documentation Folder, Open Logs Folder, About |

**Status bar** (bottom of the window): play state, current scene path with `*` when dirty, RPC endpoint (`RPC 127.0.0.1:51234`, or `RPC off`), number of running jobs, and FPS.

### 10.3.1 Viewport

**Contents:**
- A toolbar row, left to right:
  - Play/Stop, Pause/Resume and Step buttons (Step only enabled while Paused);
  - gizmo mode buttons: None (Q), Translate (W), Rotate (E), Scale (R);
  - Local/World toggle (T);
  - Snap toggle with three number fields: translate 0.5 m (range 0.001–100), rotate 15° (0.1–180), scale 0.1 (0.001–10);
  - camera speed slider (0.1–200 m/s, logarithmic);
  - a Debug View combo (`Lit`, `Normals`, `AmbientOcclusion`, `ShadowCascades`, `Overdraw`, `Wireframe`: the `DebugViewMode` names of [§6.17](06-Renderer.md); the combo shows "AO" as the label for `AmbientOcclusion`);
  - Stats overlay toggle;
  - while a session is running (`Playing` or `Paused`), an **Editor overlays** toggle (§10.3.1's play-mode gate). It is not drawn in `Edit`, where it changes nothing.
- At the right end of that row, [§20.8.3](20-EditorUX.md#2083-exposure-in-the-edit-view)'s **Exposure** control: an **Auto** / **Locked** combo whose popover holds an **EV offset** slider (−5 to +5 EV, step 0.1, default 0) and a **Re-meter** button. The EV offset and Re-meter are only drawn enabled while Locked, because neither does anything in Auto.
- **The stats overlay** sits over the scene image's top-left corner while its toggle is on: three lines of text on a dark plate, read from the renderer's `RendererStats` — the editor's own frame time and the renderer's `GpuFrameMs` ("CPU 4.21 ms   GPU 3.10 ms"), the draw calls, and the triangles. It takes no pointer and does not affect the panel's layout. [§10.3.8](#1038-render-stats)'s window stays the detailed one.
- The scene image fills the rest of the panel. The render target is resized to the panel's content size × content scale when that size changes; recreation is deferred to the next frame.
- **The orientation gizmo** sits in the image's top-right corner: a dark disc 64 px in radius with 20 px of margin from the corner, holding the three world axes as lines out to a 44 px radius, each ending in a 12 px round label lettered X, Y and Z in red, green and blue. The directions come from the camera's own basis, so the tripod turns with the view; an axis that points straight at the viewer is drawn pointing down, where a camera pitched slightly down would have put it. Its geometry and its hit test are `Gizmos/ViewAxisGizmo.h`, which needs no window, and its drawing is the Viewport window's draw list.

**NOTE (implementation, M9.5):** the panel does not render inside `OnImGuiRender`. `ImGuiLayer::End` owns the one GPU frame of an editor frame — `GraphicsDevice::BeginFrame` acquires a swapchain image and calling it twice per frame would acquire two — so the layer takes a frame-render callback, `EditorLayer` registers the viewport's `RenderView` on it, and it runs after the frame opens and before ImGui's draw list is submitted. The panel therefore shows the image the frame produced, not the one a frame ago. The callback is null under `--headless` and `--null-gpu`, where no view renders (§10.1.1 step 7).

**Editor overlays in play mode.** What the editor draws over the scene is the editor's, and an exported game draws none of it: an operator who presses Play to see the game is looking for the game. So while a session runs the viewport hides the **grid**, the **entity and frame icons**, the **selection outline**, [§6.12.4](06-Renderer.md)'s **collider wireframes and light ranges**, the **transform gizmo**, the **orientation gizmo** and the **stats overlay**. `EditorSettings::ShowEditorOverlaysInPlay` (§10.7.1) puts all of them back, and defaults to false. The toolbar button and the Play menu's "Editor Overlays in Play" item are the two controls for it.

**The exposure lock.** `EditorSettings::Viewport.Exposure` decides what the edit view does with the frame's exposure, and `ViewportPanel::ApplyExposureView` is the whole of it. **Auto** — the default — leaves the frame's `PostProcess` exactly as the scene wrote it, auto adaptation included. **Locked** asks the renderer for §6.10.3's `Manual` mode with `ExposureCompensation` zeroed and `ManualExposure` set to `-(log2(held) + ExposureEvOffset)`, which reproduces the multiplier the scene metered to and then keeps it. The held number is the renderer's own exposure read-back ([§6.15](06-Renderer.md)), taken three frames after the meter is asked for so the read-back of two frames has landed; asking for it is what choosing the mode, opening a scene and pressing **Re-meter** all do. Auto keeps no held number, so locking again after a different scene or a different light rig meters again rather than resuming.

The lock is a view and not an edit: `ApplyExposureView` writes the frame's extracted `RenderScene`, never the scene's `PostProcessComponent`, so nothing is undoable, nothing is saved and nothing reaches the runtime. Play mode ignores the setting entirely and uses the scene's own.

What the game itself draws stays: the scene's lights and meshes, world text a script wrote, and [§6.6](06-Renderer.md)'s debug lines. So does the 2 px orange border and the "No primary camera" text — the border says a session is running, and the text says why the image is black, and neither is in the scene.

**Camera:** in `Edit`, or in play mode with Simulate on, the viewport renders with `EditorCamera`. In play mode without Simulate it renders with the scene's primary camera. If there is none, it renders a black image with the centred text "No primary camera". The viewport border is 2 px orange while playing.

**Interactions:**
- The orientation gizmo takes the mouse before the camera and before picking:
  - **drag inside the disc** → orbit the view, one to one with the cursor, by `OrbitSensitivity` per pixel around the focal point (§10.3.13's Orbit); immediate, because a drag is a direct manipulation;
  - **click an axis label** → the camera turns to look at its subject from that axis, animated over the 0.2 s transition of §10.3.13, about the point the user was looking at. `+X` is the right-hand view (yaw 90, pitch 0), `−X` the left (yaw 270), `+Z` the front (yaw 0), `−Z` the back (yaw 180), and the two vertical views stop at the pitch limit of ±89° keeping the current yaw, because a camera with no roll cannot look straight up or down and "from above" says nothing about which way is north;
  - a click anywhere over the disc belongs to the gizmo, so it neither picks an entity nor flies the camera.
- Left click on an empty gizmo area: pick the entity under the cursor with `EntityPicker::RequestPick` ([§6.12.2](06-Renderer.md)). Each frame the Viewport calls `PollResult`: an empty optional means the result is not ready yet (it arrives at least 2 frames after the request); a UUID applies the click (click selects with `Replace`, Ctrl+click `Toggle`, Shift+click `Add`); UUID 0 means empty space and clears the selection. A click while a pick is still pending is ignored.
- Gizmo drag: `ImGuizmo::Manipulate` on the active entity's world matrix. During the drag:
  - each frame submits a `SetComponentFieldsCommand` with `Continuous = true` (merged, §10.4.2) for the entity's `Transform`, converting world back to local;
  - with multiple selected entities, every selected entity is moved by the same world-space delta around the active entity's pivot, all in one `CompositeCommand` (`GizmoTransform::DragTargets` picks them: every selected entity with a `Transform` and no selected ancestor, since a selected entity under a selected one is carried by its ancestor's move; the active one comes first so the frames fold into one undo entry);
  - holding Ctrl inverts the Snap toggle while dragging.
- Drag-and-drop from the Content Browser. The drop point is the `scene.raycast` hit under the cursor (Edit context), else the intersection with the plane y = 0, else 10 m in front of the camera.

| Dropped asset | Result |
|---|---|
| `Prefab` (incl. model prefabs) | `InstantiatePrefabCommand` at the drop point, root level |
| `Mesh` | `CreateEntityCommand` named after the mesh, with `Transform` at the drop point and `Mesh { Mesh = handle }` |
| `Material` | If an entity with `Mesh` is under the cursor, set all of its `Materials` slots to the material (one `SetComponentFieldsCommand`); otherwise ignored |
| `EnvironmentMap` | Set `Environment` on the first `SkyLight` in the scene, or create a "Sky Light" entity with one |
| `AudioClip` | Create an entity named after the clip with `AudioSource { Clip = handle }` at the drop point |
| `Scene` | Open it, with the unsaved-changes prompt (§10.6.3) |

- Mouse and keyboard input go to the game only when the state is `Playing` and the Viewport (or Game View) is focused. Shift+Escape releases a `Locked`/`Hidden` cursor and unfocuses the viewport.

**`GizmoState`** (`GizmoMode` enum, `uint8_t`: `None` = 0, `Translate`, `Rotate`, `Scale`):

| Field | Type | Default | Range / unit |
|---|---|---|---|
| `Mode` | `GizmoMode` | `Translate` | `None` hides the gizmo |
| `LocalSpace` | bool | false | false = world axes |
| `SnapEnabled` | bool | false | |
| `TranslateSnap` | float | 0.5 | metres, 0.001–100 |
| `RotateSnap` | float | 15 | degrees, 0.1–180 |
| `ScaleSnap` | float | 0.1 | 0.001–10 |

Mapping to ImGuizmo (API verified against: ImGuizmo `master` (`5b473bc`) — `src/ImGuizmo.h`): `Translate` → `ImGuizmo::TRANSLATE`, `Rotate` → `ImGuizmo::ROTATE`, `Scale` → `ImGuizmo::SCALE`; `LocalSpace` → `ImGuizmo::LOCAL`, else `ImGuizmo::WORLD`. `ImGuiLayer::Begin()` calls `ImGuizmo::BeginFrame()` once per frame, right after `ImGui::NewFrame()`. The Viewport then calls `ImGuizmo::SetDrawlist()` (the Viewport window's draw list) and `ImGuizmo::SetRect(x, y, width, height)` with the scene image's screen rect, then `ImGuizmo::Manipulate(view, projection, operation, mode, matrix, nullptr, snap)`, where `view`/`projection` are the editor camera's column-major glm matrices and `snap` points to `(TranslateSnap, TranslateSnap, TranslateSnap)`, `(RotateSnap)` or `(ScaleSnap)` when snapping is active, else null. The gizmo has priority over picking while `ImGuizmo::IsOver()` or `ImGuizmo::IsUsing()` is true. ImGuizmo is given a conventional perspective projection (depth 0–1, **not** reversed-Z) built from the editor camera's FOV, aspect, near and far, never the renderer's reversed-Z matrix ([§6.1.2](06-Renderer.md)); this keeps the gizmo independent of the renderer's depth convention.

`GizmoState` is saved in `EditorSettings`.

### 10.3.2 Game View

- A second view rendering the primary camera, with an aspect combo: `Free`, `16:9`, `16:10`, `4:3`, `1:1`, or `9:16`. The image is letterboxed inside the panel.
- In play mode it receives game input when focused (as the Viewport does).
- In Edit it shows the primary camera's view of the edit scene.

### 10.3.3 Scene Hierarchy

**Contents:**
- A search field (substring, case-insensitive, on `Name`; a match shows its whole subtree, and its
  ancestors are shown so the row is reachable. `HierarchyPanel.h`'s `SearchMatches` is the filter, and
  `Hierarchy: search shows a match, its ancestors and its subtree` is what holds it.)
- A "+" button opening the Entity create menu (the same items as the Entity menu).
- A tree of root entities in `RelationshipComponent` order. A row reads, left to right: the tree's **guide lines**, the expand arrow, the entity's **type icon**, the name, and at the right edge the **active checkbox**.
  - The type icon is the glyph of §6.12.4 for an entity with a light, camera or audio source -- the same picture the viewport draws for it, in the same order of precedence -- and `Mesh`, `Text`, `Prefab`, `Scene`, `Script` or `Empty` for the rest. It is tinted the way the name is.
  - A node is open the first time it is drawn; collapsing one stays collapsed. A hierarchy that arrives collapsed is not a tree anyone can read.
  - The panel owns the row's indent and does not take ImGui's own on top of it (`ImGuiTreeNodeFlags_NoTreePushOnOpen`), so one level is one step however deep the tree goes.
  - **The guide lines** (`Editor/Source/Editor/ImGui/TreeRows.h`, shared with the folder navigation of §10.3.5). One vertical rule per ancestor level, down the middle of that level's arrow, and a horizontal **elbow** from the deepest of them into the row. A rule belongs to one node and runs between *that node's own children*: it is drawn on the rows nested below them only on the way to a further child, and the last child's elbow is where it ends. A rule never runs on past the children it belongs to because of a grandchild, and it never crosses its own row's arrow. A leaf has no arrow, so its elbow runs the whole way to the icon instead of stopping short of the arrow.
  - The rules are drawn **after** every row, in one pass: whether a rule is still needed on a row is only knowable once the rows below it are known.
  - The elbow and the icon are centred on the **label's text**, not on the row: the spacing under a row is not part of it, and anything centred on both sits low against the label.
  - Prefab instance entities are drawn in blue (`#5DA9E9`), inactive ones in grey (50% alpha), icon and name alike.

**Interactions:**
- Click selects, Ctrl+click toggles, Shift+click selects the range between the active entity and the clicked row in visible order.
- Double-click frames the viewport camera on the entity at the perspective view (as `F` does).
- F2 or a slow second click starts rename; Enter commits `RenameEntityCommand`, Escape cancels.
- Drag a row onto another row to reparent: `SetParentCommand`, `KeepWorld = true`, appended as the last child. Dropping between rows reorders: `SetParentCommand` with an explicit `SiblingIndex`. Dropping on the empty area makes the entity a root.
- The active checkbox at the right edge of the row issues `SetActiveCommand`. It is drawn as an outlined box with a tick in the text colour, because almost every row is active and a filled accent box on every row is noise; an inactive row is the exception and says so on its own.
- Right-click menu: Create Child (submenu as Entity menu), Rename, Duplicate, Delete, Copy, Paste, Paste as Child, Create Prefab… (save dialog under `Assets/Prefabs`), and, for prefab instances, Apply Overrides, Revert Overrides, Unpack Prefab.
- Dropping a Prefab asset from the Content Browser onto a row instantiates it as that row's last child, and onto the empty area as a
  root. The drag carries the file's path, which the panel turns into the project's asset handle; a file that is not a prefab of the project is
  refused with one warning in the Console and changes nothing. "Unpack Prefab" acts on the whole instance, so a click on a child of one unpacks
  its root; "Apply Overrides" and "Revert Overrides" are greyed while the instance has nothing overridden, because an item that would do nothing
  says so rather than disappearing.

**Copy/Paste:**
- Copy writes the selected subtrees to the system clipboard as JSON: `{ "Format": "EntityClipboard", "Version": 1, "Entities": [ ...pre-order scene-format entities... ] }`.
- Paste parses the clipboard. If it is not that format, nothing happens. Otherwise it creates the entities with fresh UUIDs (internal `EntityRef`s remapped as in `DuplicateEntity`) as root entities, or as children of the active entity for Paste as Child, in one `CompositeCommand` of `CreateEntityCommand`s.

### 10.3.4 Inspector

The Inspector shows the **active selection** (or the selected asset, if the Content Browser was the last panel to select something).

**Entity inspector:**
1. Header row:
   - active checkbox;
   - name field (`RenameEntityCommand` on Enter or focus loss);
   - tag field (`SetTagCommand`);
   - UUID shown read-only, with a copy button.
2. For prefab instances: a bar "Instance of `<path>`" with buttons Select Asset, Apply All, Revert All, Unpack. Select Asset asks the
   Content Browser to select the prefab, which means opening the browser on the asset's folder as well — a selection the grid is not showing is
   a button that appears to have done nothing. Apply All and Revert All are greyed while the instance has nothing overridden.
3. One collapsible section per component, in registry order. Each header has a context menu: Reset (sets every field to its default), Copy Component, Paste Component Values (only when the clipboard holds the same component type), and Remove (hidden for `Transform`, `ID`, `Name` and `Relationship`, which are always present).
4. An "Add Component" button: a searchable popup listing components the entity does not have. Components that conflict with existing ones are disabled with a tooltip (`RigidBody` ↔ `CharacterController`, [§5.2](05-ECS-Scene.md)).

**Field widgets** (generic, driven by reflection, [§3.10](03-CoreSystems.md)):

| `FieldType` | Widget | Commit |
|---|---|---|
| `Bool` | Checkbox | on click |
| `Int32`, `UInt32` | `DragInt`, speed 0.1, clamped to `Range` | continuous while dragging, merged |
| `Float` | `DragFloat`, speed = `Step` metadata or 0.01, clamped to `Range` | continuous, merged |
| `Vec2/3/4` | One `DragFloat` per axis with coloured labels (X red `#D64545`, Y green `#4CAF50`, Z blue `#4A90D9`, W grey). Clicking the label resets that axis to its default. | continuous, merged |
| `Quat` | Shown as Euler degrees (pitch X, yaw Y, roll Z). For `Transform` the editor keeps a per-entity Euler cache so values don't flip while dragging. | continuous, merged |
| `Color3/4` | `ColorEdit3/4` with `ImGuiColorEditFlags_Float \| ImGuiColorEditFlags_HDR`. The value is linear; the swatch shows its sRGB encoding. | continuous, merged |
| `String` | `InputText` | Enter or focus loss |
| `Enum` | Combo of enum names | on select |
| `AssetHandle` | A button with the asset name (or "None"), drag-drop target, "…" picker popup listing assets of the field's `AssetType` with a search box, and a "×" clear button | on select / drop / clear |
| `EntityRef` | A button with the entity name (or "None"); drop target for hierarchy rows; picker popup listing scene entities; "×" clear | on select / drop / clear |
| `UUIDList` | Read-only list | — |
| `Custom` | The component's registered widget function | as defined by that widget |

- **Read-only fields** (`FieldFlags::ReadOnly`) are drawn disabled.
- **Script component:** the script asset slot, then one widget per declared property from the script schema ([§9.2](09-Scripting.md)). A property whose value is an override (stored in `Properties`) has a reset button that removes the override.
  - **NOTE (implementation, M11.3):** the row is drawn from the schema's *resolved* values (09 §9.2.3) -- the override where there is one of the right type, the schema default otherwise, clamped -- so the number on screen is the number the script gets. An edit goes through `AssignScriptProperty` first, which refuses a value the property is not and stores nothing, and then through the `Properties` field like any other write. A reference property shows the handle it holds: turning it into an `Entity` or an asset is 09 §9.3.5's object model (M11.5), not this panel's. With no script asset, or one whose import errored, the field shows the JSON the serializer produces rather than a blank panel; with several entities selected it does the same, because a map written to every selected entity has no defined merge.
- **Multi-selection:** only components present on every selected entity are shown. Fields whose values differ show a mixed state: the widget is drawn between `ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, true)` and `ImGui::PopItemFlag()` (a `[BETA]` flag in the pinned ImGui). Editing a field writes the same value to all selected entities, as one `CompositeCommand`.
- **Prefab overrides:** overridden fields (paths listed in `PrefabComponent.Overrides`) have a bold label and a 2 px blue bar at the left. Right-clicking the field — the label or the widget, one target for the row — offers Revert to Prefab and Apply to Prefab (`RevertPrefabOverridesCommand` / `ApplyPrefabOverridesCommand` for that single field path, where the empty path list those two take from the bar and the hierarchy menu means every override).
- **In play mode** the inspector edits the runtime scene directly through `ComponentDescriptor::Set` (no undo, no prefab overrides), and the panel shows the note "Changes made during play are discarded on Stop".

**Asset inspector:**
- **Material:** every material field ([§6.5](06-Renderer.md)) with the widgets above, plus a 160 px preview sphere lit by `DefaultSky`, re-rendered when a value changes. Edits issue `SetAssetDataCommand`, which writes the `.mat` file.
- **Other assets:** path, handle, type, import status/error, the import settings as editable fields with an Apply button (`asset.reimport`), dependencies and dependents (clickable).

### 10.3.5 Content Browser

**Contents:**
- Left: a folder tree of `Assets/`, rooted at a row for `Assets` itself. The rows are the **same tree row the hierarchy draws** (`ImGui/TreeRows.h`): arrow, folder glyph, name, one step per level and the same guide lines, on the same rule that a node's rules end at its own children. The tree is open by default, for the reason §10.3.3 gives.
- Right: a grid of the current folder:
  - breadcrumb path bar;
  - search box (filters by file name, recursively in the current folder);
  - thumbnail size slider (48–256 px, default 96);
  - items sorted folders first, then by name (case-insensitive).
- Each item shows a thumbnail and its name, truncated with "…". Sub-assets of a model are shown when the model item is expanded (arrow on the item).
- An item with no thumbnail draws the glyph of its type from the editor icon atlas (§10.1.5): Scene, Prefab, Mesh, Material, Texture, Environment Map, Audio Clip, Font or Script. A folder draws a folder glyph, and the folder the browser stands in draws the open one. The first letter of the name is the last resort, for a process with no atlas at all.

**Thumbnails:**
- Meshes, materials, prefabs, model prefabs and environment maps are rendered offscreen at 256² by `ThumbnailRenderer`: an isolated `RenderScene` with the asset framed by a 30° yaw / −20° pitch camera. A material is drawn on the built-in sphere; a prefab (which is also what a model file resolves to, [04-AssetSystem.md §4.4.4](04-AssetSystem.md)) is instantiated with `SceneSerializer::DeserializeEntities`; an environment map is its own skybox.
- Lighting: `DefaultSky` plus one directional key light behind and above the camera, turned slightly to one side, and `SceneSettings.AmbientColor` at 0.04 linear. `DefaultSky` is the outdoor environment of [04-AssetSystem.md §4.9](04-AssetSystem.md), which the editor cooks at start-up, so a metal/roughness material is lit by it and by the key light; a process with no device (a thumbnail renderer under `--null-gpu`) gets sizes only and no sky, and the key light is what makes the thumbnail a picture there. Exposure is manual at EV 0 with bloom, AO and FXAA off, so the same asset always renders the same pixels.
- A render takes **two frames**: the renderer records the frame and a copy of `Output` into a staging texture without waiting, and the pixels are collected `FramesUntilReadable` (2) frames later with one `waitForIdle`, which is §6.12.2 step 3's schedule and why. Only one render is ever in flight, so the wait finds a GPU that finished long ago.
- The copy reads `Output`, whose alpha is luminance (§6.6.9); the thumbnail is opaque, so alpha is set to 1 before the pixels are used.
- An asset with nothing to draw -- the empty prefab of §4.9, a prefab whose meshes are all missing -- gets **no** thumbnail, and the item draws its type's icon. A thumbnail that failed once is not retried until the asset's key changes, so a browser over a folder of undecodable files decodes each once.
- At most **2 per frame**, in the order they become visible.
- Results are cached as PNG in `Cache/Thumbnails/<handle>-<derivedDataKey>.png`. A changed asset gets a new key, so stale thumbnails are never reused.
- Textures use a downscaled copy of the texture. Other types use fixed icons.

**Interactions:**
- Click selects (Inspector shows the asset).
- Double-click:
  - Scene → open;
  - Script → open in the external editor (`EditorSettings.ExternalScriptEditor` command, with `{file}` and `{line}` substituted; empty = the OS default application);
  - folder → enter;
  - other types → select only.
- F2 renames: the file and its `.meta` are moved together, and the handle is kept.
- Delete → confirmation modal (it lists dependents when there are any) → moves the file and its `.meta` to the OS trash.
- Drag items onto a folder (tree or grid) to move them.
- Right-click on the background: Create → Folder, Scene (the `Default3D` document of [§10.1.2](10-Editor.md), the template File ▸ New Scene offers by default), Prefab (empty, a root entity named after the file), Material (defaults), Script (the `Behaviour` skeleton of [§9.7.2](09-Scripting.md), the one `script.create` writes too), and Show in Explorer/Finder/File Manager. A name the folder already uses takes the next free one, with the number **before** the extension: the browser decides what kind of file to create from the name's ending, so a "Board.lua 2" would come out as a material. The script's class is the file name made into a Lua identifier ([§9.2.1](09-Scripting.md)), so "Board 2.lua" holds `local Board_2`. The ending decides the kind of file, so the menu offers the five names they belong to and an unknown ending makes a material.
- Dropping files from the OS (`FileDrop` event) imports them into the current folder as `asset.import` jobs, one per file. Unsupported extensions are skipped with a `Warn` log.

### 10.3.6 Console

**Contents:**
- Toolbar:
  - level filter toggles (Trace, Info, Warn, Error; Critical is always shown);
  - tag filter combo (multi-select of the tags seen so far);
  - search box (substring);
  - toggles: Collapse (adjacent identical messages shown once with a count), Clear on Play (default on), Auto-scroll (default on);
  - Clear button.
- Rows show time (`HH:MM:SS.mmm`), a level icon/colour, the tag and the message. The record list scrolls both ways: a line longer than the docked panel is reachable with the horizontal scrollbar rather than cut off, which Dear ImGui does not show unless the list asks for it.
- Source: the log ring buffer ([§3.2](03-CoreSystems.md)), up to 10,000 records. Clear only hides records with a sequence ≤ the current one; it does not touch the ring buffer, which `log.poll` also reads.

**Interactions:** double-clicking a record with `File`/`Line` (script errors) opens the external script editor at that line. Ctrl+C copies the selected rows as text.

### 10.3.7 Project Settings

One collapsible section per `Settings` group of §10.2.2, using the field widgets of §10.3.4:
- **Input:** an action list, where each action expands to its bindings. A binding row has a Type combo and the fields of that type. The "Listen" button on Key and MouseButton rows arms that row, reads "Stop" while it is armed, and takes the next key or mouse button press as the binding's value; Escape, or the button again, gives the capture up without binding anything. A press a row has captured is the row's alone: the workspace's shortcuts do not run on it (§10.4.1). The row's controls are sized from the width the window has, so a narrow window narrows the combos instead of pushing the Listen button out of sight.
- **Physics:** `Layers` as an editable list (first two fixed) and the collision matrix as a triangular checkbox grid.
- **Project** (the top-level fields of §10.2.2): `Company`, `GameVersion`, `BundleIdentifier` and `Icon` as fields; `StartupScene` as an asset slot; `BuildScenes` and `AlwaysInclude` as asset lists with add/remove/reorder.

Each change issues one `SetProjectSettingsCommand` and writes the `.bsproj` immediately.

**Implementation notes (M9.8):** the section is delivered as `SetProjectSettingsCommand`
(`Editor/Source/Editor/Commands/ProjectCommands.h`), which stores the whole project document except the four identity fields, rebuilds a
complete document with `ProjectFile::FromJson` for validation, and writes the `.bsproj` through `Project::SetFile` + `Project::Save` — so an
invalid change never reaches memory or disk. `MakeSettingsDocument` gives a panel the document to edit and `ApplySettingsChanges` merges a
change into it.

The panel is `Editor/Source/Editor/Panels/ProjectSettingsPanel.cpp`, closed by default like the rest of §10.3's secondary panels, and edits
the project's settings document through `GetJsonPath` / `WithJsonPath` — dotted paths such as `Settings.Window.Title`, since the document
stays verbatim. It draws **Project** (Company, GameVersion, BundleIdentifier as fields committed on Enter, `StartupScene` as a combo over
the project's scene assets with a warning when it is not one of `BuildScenes`, and `BuildScenes` as a list showing each scene's path), **Window**
(Title, Width, Height, Fullscreen, Resizable) and **Physics** (`Layers` with the first two fixed and an add field); every edit is one
`SetProjectSettingsCommand`, and a change that leaves the document as it was pushes nothing. **Every read goes through one document, `MakeSettingsDocument(file)`**:
`ProjectFile::Settings` *is* the value under the `Settings` key, so reading it with a `"Settings."` prefix looks one level too deep and gets
nulls, and a section then draws its defaults instead of the project's values.

The groups that have no subsystem behind them stay as collapsed headers with a disabled line: a field with nothing to validate it against is
worse than no field. The live "apply" half follows the same subsystems (section 10.2.2's NOTE).

**Implementation notes (Rendering):** the **Rendering** section draws §10.2.2's `Settings.Rendering`, which is exactly the four `RenderSettings`
keys of 06-Renderer.md §6.11 and which the exporter copies verbatim into `game.json` (§12.4). Two of them have a subsystem the editor can reach
and are drawn: **Quality** as a combo over the names `FrameQuality` reflects, and **VSync** as a checkbox. `ReadRenderingSettings`
(`Editor/Source/Editor/Project/Project.h`) is the one place the section becomes values -- an absent key, a key of the wrong JSON type or a
preset name no enumerator carries is the default, with one Warn for the last two, and the render scale and the point-light cap clamp to their
ranges. **`ViewportPanel::ApplyProjectRendering` applies both every frame**, the same way it applies §10.3's View-menu toggles: the quality goes
to the `SceneRenderer` the panel owns and the VSync to the window the `EditorContext` carries, whose state §6.2.6's device sees move and
rebuilds the swapchain for at the next `BeginFrame`. Applying it in the viewport rather than in `SetProjectSettingsCommand` is what makes a
change from any of the three entry points -- the panel, `Ctrl+Z`, or `project.setSettings` over RPC -- reach the running editor without the
command having to know who owns the renderer. `RenderScale` and `MaxShadowedPointLights` have no renderer behind them yet (06-Renderer.md
§6.13.5's NOTEs), so a disabled line names them instead of drawing fields that would change nothing.

**Implementation notes (Input):** the **Input** section draws §10.2.2's `Settings.Input.Actions` -- one tree node per action labelled with its
name and its binding count, and inside it the action's name field, its bindings and an "Add Binding" button. A binding row is a Type combo over
`AllBindingTypes()` (`Key`, `MouseButton`, `GamepadButton`, `GamepadAxis`), a value combo over the names the key-code conversions of §3.6.4
already use (`AllKeyCodeNames()`, `AllMouseButtonNames()`, `AllGamepadButtonNames()`, `AllGamepadAxisNames()` -- so a combo cannot offer a name
the decoder does not read), the `Threshold` field on a `GamepadAxis` row, and a remove button. A new action is named `Action<N>` with the first
free `N`. The array is edited through the helpers in `Editor/Source/Editor/Commands/ProjectCommands.h` (`AddAction`, `WithBindingType`, ...),
which write exactly the one value key §3.6.4 allows -- changing a binding's type replaces the whole binding, because a leftover key is refused
-- and every row pushes the whole array back through one `SetProjectSettingsCommand`, so the decoder validates it, a refusal is logged and the
widget reverts on the next frame rather than the panel re-implementing the schema. The bindings go live with the rest of the settings (§3.6.4's
owner applies them). **Listen** -- capturing the next press instead of picking it from a combo -- arms the row, and
`ProjectSettingsPanel::OnEvent` takes the press: while a row is armed it takes the next `KeyPressed` or
`MouseButtonPressed` whose event type matches the row's binding type, writes the name the key-code conversions of §3.6.4 give it, marks the event
handled so the workspace's shortcuts do not run on it too, and offers Escape as the way to give the capture up (§10.4.1). The button reads
"Stop" while it is armed and clicking it again cancels. The capture is driven by events rather than by polling `Input`, which a panel can never
see because the game does not have input focus outside the viewport (§3.6.3's focus gating).

**Implementation notes (M12.8):** the **Physics** section now draws the whole of §10.2.2's `Settings.Physics` -- `Gravity` as a `DragFloat3`,
`FixedRate`, `MaxFixedStepsPerFrame`, the four budget fields and `WorkerThreads` as `DragInt`s over the section's ranges -- plus the collision
matrix as the lower triangle of a checkbox grid. Each cell is one `WithCollisionPair` (`Editor/Source/Editor/Commands/ProjectCommands.cpp`),
which writes the pair on **both** sides: §7.9 symmetrises by union and a layer with no `Collisions` entry collides with everything, so a pair
can only be excluded by naming it on both layers, and switching a pair off materialises the keyless layer's whole list first. A value the
section's ranges refuse never reaches the file: the widget's range is the section's range and `SetProjectSettingsCommand` validates the merged
document again. **The project's physics settings do reach a running simulation**: `RuntimeSessionOptions::Physics` carries a `PhysicsSettings`,
`RuntimeSession` points `RuntimeContext::Physics` at it, `EditorLayer::StartPlay` fills it from the project document's `Settings.Physics` with
`ReadPhysicsSettings` (§7.9, which reads the collision matrix too), and the scene's own `Settings.Gravity` overrides the project's on top --
so the gravity, the five layers and the matrix of `FeatureTest.bsproj` are what a game played here runs with, exactly as the packed build runs.
What is still unreachable is the rest of the project document: `RuntimeContext::Settings` is a `ProjectSettings` no milestone has defined.

**Implementation notes (Scripting):** the three numbers a play session is configured with -- `SoftMemoryLimitMB`, `HardMemoryLimitMB` and
`EditorTimeBudgetMs` -- are fields in the **Scripting** section, and `EditorLayer::StartPlay` hands them to the session it creates through
`ReadScriptingSettings` (`Editor/Source/Editor/Project/Project.h`). Without that the exported game enforced limits play mode did not, and a
script that leaked was invisible until it was too late. The reader clamps to the ranges of section 9.9 with one Warn each and lifts a hard
limit that does not exceed the soft one to soft + 128, so the panel's fields and the session's limits cannot disagree; `RuntimeTimeBudgetMs` is
not a field, because the editor's own budget is what a play session runs on and Dist always disables the watchdog (section 9.9).

**Implementation notes (Audio):** the **Audio** section draws all six keys of 08-Audio.md section 8.7, in the two groups the section
splits them into. The three volumes are heard at once -- `SetProjectSettingsCommand` hands them to the engine's groups on execute and on
undo alike, so the panel and `project.setSettings` give the engine one answer -- and the panel says so. The rate and the voice count are
fixed when the engine initialises (section 8.1.2), so `EditorContext::ReconfigureAudio` applies them when a project opens and when a play
session starts rather than on every step of a drag, which would re-open the sound device forty times; the panel's line above them says
"Applied to the next play." `MuteWhenUnfocused` is a checkbox with a line saying a *game* mutes itself when its window loses focus, because
that is `RuntimeSession::SetWindowFocused`'s rule (08-Audio.md section 8.8) and not an editor setting. Before this the exported game
enforced the section and play mode did not, so a project that asked for 22050 Hz played at 48000 in the editor and at 22050 in the build.

**Implementation notes (Test):** the **Test** section draws `Seed` as a 64-bit drag field over 0 -- 2^53-1, because play mode and the
exporter both seed the script VM with it (`--smoke-test` reads the value the exporter writes as `SmokeTestSeed`). `DefaultTimeoutFrames` is
named in a disabled line instead of drawn: nothing reads it yet.

### 10.3.8 Render Stats

Shows the values of `stats.get` (§11.4.18), refreshed every frame:
- CPU frame time with a 120-frame graph;
- GPU frame time and GPU time per pass (`Renderer.Passes`), smoothed values (α = 0.1) with the raw value in a tooltip;
- `DrawCalls`, `OpaqueDrawCalls`, `Instances`, `Triangles`, `VisibleSubmeshes`, `CulledSubmeshes`, `CulledObjects`, `Lights`, `ShadowViews`;
- GPU memory (`GpuMemoryBytes`, shown in MB and labelled "estimated");
- entity count, physics body count, Lua memory (when playing).

Also a Quality preset combo whose entries are the names `FrameQuality` reflects (03 section 3.10.2), so the combo cannot drift from the
enum. Picking one writes `Settings.Rendering.Quality` through one `SetProjectSettingsCommand` (section 10.3.7's Rendering section), so the
choice is undoable like every other edit, survives a restart, and is the value the exporter copies into `game.json`; the viewport then applies
it to the renderer every frame -- with it the shadow map sizes and the PCSS sample counts of section 6.10.6.

The physics body count is the running scene's `PhysicsSystem`, and the Lua memory is the running session's VM; both are zero and absent in
Edit, because the edit scene has neither.

### 10.3.9 Agent Activity

**Contents:**
- Header:
  - the RPC endpoint;
  - connected clients (distinct `User-Agent` values seen in the last 10 s);
  - a **Pause agent** toggle. While paused, the dispatcher leaves requests queued (§11.2.4) and their HTTP clients keep waiting, subject to their timeouts;
  - a Clear button.
- A table of the last 200 RPC requests, newest first: time, client, method, a params summary (first 80 chars of compact JSON), duration in ms, and the status (`OK`, the error name, or `…` while pending).
- Selecting a row shows the full params and result/error JSON (each truncated to 64 KB) in a read-only text area below.

**Implementation notes (M10.10):** `Editor/Source/Editor/Panels/AgentActivityPanel.{h,cpp}` draws the table; the rows come from
`Editor/Source/Editor/Rpc/AgentActivityLog.{h,cpp}`, owned by `RpcDispatcher` because the dispatcher is the only thing that sees every
request arrive and every answer leave. `RpcDispatcher::Enqueue` opens a row -- pending, with the first 80 characters of the compact
parameters -- and `Complete`/`CompleteWithError` close it with the answer's `data.Name` as the status, so a frame-spanning request's
duration covers every frame it spanned. Two refinements the section does not name:

- **A request refused at the door is a row too.** Parameters are validated on the HTTP thread (§11.2.4 step 6) and an unknown method is
  rejected there before the request is queued, so `RpcServer` opens and closes those rows itself. This is the first place an agent looks
  when its call "did nothing", and an empty table would be the wrong answer.
- **The pending status is drawn as `…`** (20-EditorUX.md section 20.2.2). It used to be three dots, because ImGui's *default* font has no ellipsis glyph; the editor loads Inter, which does, and `UI: the editor font has the ellipsis glyph` checks the font the editor ships rather than the one ImGui would fall back to.

"Connected clients" is the distinct `User-Agent` of the rows within the last 10 s: an HTTP client holds no connection open between calls,
so the recent traffic is the only evidence there is. **Clear** empties the table. The **Pause agent** toggle is
`RpcDispatcher::SetPaused`, and while it is set the header says `paused` and the status bar reads `RPC paused <endpoint>`.

**Status bar (section 10.4).** The RPC field now shows the endpoint the server is listening on rather than the constant `RPC off` the
M9.8 note left it at, and the bar's fields follow one another with a fixed gap instead of sitting at fixed offsets -- the scene path and
the endpoint are both variable width, and a five-digit port ran into the job count.

### 10.3.10 Editor Preferences

Edits `EditorSettings` (§10.7.1) with the field widgets of §10.3.4. Changes apply immediately and are written to `EditorSettings.json`.

**Implementation notes (M9.8):** `Editor/Source/Editor/Panels/EditorPreferencesPanel.cpp`, closed by default. It edits
`EditorContext::GetSettings()` in place — the copy the panels and the viewport read every frame, so `ShowGrid`, `ShowIcons`, the gizmo mode
and the camera sensitivities need no notification — and after every widget calls `Clamp` and `SaveEditorSettings`, so no field can leave the
struct outside its range and a preference is on disk before the project closes. The font size is the one field the theme owns:
`ImGuiLayer::SetFontSize` clamps to 10–24 and restyles only when it changed, and `EditorLayer::OpenProject` pushes the project's value in
after reading the file. `ShowColliders` defaults to false so a fresh project is not covered in wireframes.

### 10.3.11 Project launcher

Shown in windowed mode when no project is open:
- the recent projects list (`RecentProjects.json`, §10.7.3, newest first; missing paths are shown greyed out with a "Remove" button);
- a name field and a directory field with a **Browse…** button (New Project), a project-file field with a **Browse…** button (Open Project); `OpenProject` takes the `.bsproj` path or the folder that holds one, so both buttons open the folder dialog.

**Implementation notes (M9.10):** `EditorChrome::DrawLauncher` is the launcher. It draws only while `IsProjectOpen()` is false, is
submitted after the menu bar and before the dockspace so the window floats over the workspace instead of docking into it, and disappears
by itself the frame a project opens. Both fields are **seeded the first frame the launcher is drawn** -- the directory from the parent of
the most recent project that exists, or the working directory when there is none; the project file from the most recent project itself --
so "the next project, here" is one button instead of a typed path. **Every path field has a Browse… button**
(`EditorChrome::DrawPathField` → `PickFolder`), which tries `ImGuiLayer::TryPickNativeFolder` first and falls back to `ImGui/FolderBrowser`
when the platform has no dialog of its own (§10.1.5). The File menu's New Project… and Open Project… are the same two dialogs
(`DrawNewProjectDialog`, `DrawOpenProjectDialog`) with the same rows. It is presentation over `LoadRecentProjects` /
`RememberProject` / `ForgetProject`, which the suite covers.

**Escape cancels every dialog** (20-EditorUX.md §20.4's "Escape = Cancel"). `ImGui/ModalDialog.h`'s `CloseModalOnEscape()` is called after
every `BeginPopupModal`, and Dear ImGui does not do this itself: `NavUpdateCancelRequest` closes the top of the popup stack only when the
window on it is **not** modal, so a modal that wants Escape has to say so. The six chrome dialogs and the folder browser all call it, and the
unsaved-changes window of §10.6.3 dismisses on it as on Cancel.

### 10.3.12 Keyboard shortcuts (complete list for 1.0)

`Ctrl` is `Cmd` on macOS. Shortcuts do nothing while an ImGui text field is active (`io.WantTextInput`).

While the game has input focus (state `Playing`, Viewport or Game View focused), **only** the rows marked "Always" work; every other key goes to the game.

The "Where" column names the panel a shortcut is *for*, not one it checks at run time. The
editor keeps one selection (`EditorContext::GetSelection()`), so Ctrl+A, Ctrl+C, Ctrl+V,
Ctrl+Shift+V, Ctrl+D, Delete, F and Escape act on it whichever panel has focus, and the only
gate is the text-field rule above. A panel-specific row -- F2 and the Content Browser's Delete
-- is a panel's own key handler, not the layer's.

| Shortcut | Where | Action |
|---|---|---|
| Ctrl+N | global | New Scene |
| Ctrl+O | global | Open Scene… |
| Ctrl+S | global | Save Scene (Save As if never saved) |
| Ctrl+Shift+S | global | Save Scene As… |
| Ctrl+Z | global | Undo |
| Ctrl+Y, Ctrl+Shift+Z | global | Redo |
| Ctrl+C / Ctrl+V | Hierarchy or Viewport focused | Copy / Paste entities |
| Ctrl+Shift+V | Hierarchy focused | Paste as Child |
| Ctrl+D | Hierarchy or Viewport focused | Duplicate selection |
| Delete (also Cmd+Backspace on macOS) | Hierarchy or Viewport focused | Delete selection |
| Delete | Content Browser focused | Delete asset (with confirmation) |
| F2 | Hierarchy or Content Browser focused | Rename |
| Ctrl+A | Hierarchy focused | Select all entities |
| Escape | Hierarchy or Viewport focused | Clear selection |
| F | Viewport or Hierarchy focused | Frame the selection at the three-quarter view (§10.3.13); with nothing selected, return the view to the default pose. Both animate |
| Q / W / E / R | Viewport focused, not flying | Gizmo None / Translate / Rotate / Scale |
| T | Viewport focused | Toggle Local/World |
| Ctrl (hold during gizmo drag) | Viewport | Invert snap |
| G | Viewport focused | Toggle grid |
| Ctrl+P | Always | Play / Stop |
| Ctrl+Shift+P | Always | Pause / Resume |
| F6 | Always (only while Paused) | Step one frame |
| F12 | Always (only when RenderDoc is loaded, `--renderdoc`) | Capture one frame with RenderDoc (`viewport.captureRenderDoc`, [§11.4.12](11-AgentControl.md)); the capture path is shown in the status bar |
| Shift+Escape | Always (while playing) | Release cursor and unfocus the game |
| Right mouse (hold) + W/A/S/D/Q/E | Viewport | Fly camera (§10.3.13) |
| Shift (hold while flying) | Viewport | ×3 fly speed |
| Mouse wheel (while flying) | Viewport | Change fly speed |
| Mouse wheel (not flying) | Viewport | Dolly towards the focal point |
| Alt + left mouse drag | Viewport | Orbit around the focal point |
| Middle mouse drag | Viewport | Pan |

**Implementation notes (M9.8, shortcuts):** `EditorLayer::HandleEditorShortcuts` runs from the layer's key events, before the undo and
play keys below it, and does nothing while an ImGui text field is active. Wired: Ctrl+Z, Ctrl+Y and Ctrl+Shift+Z, Ctrl+S, Ctrl+A, Delete
and F. Not yet: the clipboard family (Ctrl+C/V/Shift+V, Ctrl+D) waits for the hierarchy's clipboard, Ctrl+N/O and Ctrl+Shift+S open ImGui
popups that cannot be raised from an event handler and so are reached through the menus for now, F2 stays with the hierarchy panel that
owns the rename field, F12 waits for the RenderDoc capture path, and Shift+Escape waits for a cursor-release API. While the game has
focus the play-mode rules of this section apply: the transport keys are marked "Always" and the rest belong to the game.

### 10.3.13 Editor camera

`EditorCamera` (`Editor/Source/Editor/EditorCamera.{h,cpp}`) is the free camera of the Viewport in `Edit` and Simulate. Main thread only. It has no roll.

**`EditorCameraSettings`** (field `Settings` of the camera; persisted as `EditorSettings.Camera`, §10.7.1):

| Field | Type | Default | Range / unit |
|---|---|---|---|
| `FlySpeed` | float | 5.0 | m/s, 0.1–200 |
| `BoostMultiplier` | float | 3.0 | 1–10, applied while Shift is held |
| `LookSensitivity` | float | 0.15 | degrees per pixel, 0.01–1 |
| `OrbitSensitivity` | float | 0.3 | degrees per pixel, 0.01–2 |
| `PanFactor` | float | 0.0015 | metres per pixel per metre of focal distance, 0.0001–0.1 |
| `DollyFactor` | float | 0.9 | distance multiplier per wheel notch towards the target, 0.5–0.99 |
| `FieldOfView` | float | 60 | degrees, vertical, 10–120 |
| `NearClip` | float | 0.05 | metres, 0.001–10 |
| `FarClip` | float | 5000 | metres, greater than `NearClip`, up to 1,000,000 |

**Camera state** (initial values = the pose of a scene opened for the first time):

| State | Type | Initial | Rules |
|---|---|---|---|
| Position | Vec3 (m) | `[0, 3, 10]` | |
| Pitch | float (degrees) | −15 | clamped to −89..89 |
| Yaw | float (degrees) | 0 | wrapped to [0, 360); 0 = looking along −Z |
| FocalDistance | float (m) | 10 | 0.05–100000 |
| Viewport size | uint32 × 2 (pixels) | 1280 × 720 | set by the Viewport panel |
| View transition | the pose it started from and the one it moves to, elapsed time | inactive | |
| Perspective view | yaw 45°, pitch −30° | constant | the angle `F` frames a selection at |

**Operations:**

| Operation | Inputs | Output | Behaviour |
|---|---|---|---|
| `OnUpdate` | `Timestep`, `ViewportInput` (mouse delta and wheel in viewport pixels, buttons, keys, modifiers) | — | applies the behaviour below; called only under the conditions of §10.1.1 step 4 |
| `Focus` | world `AABB` | — | starts a transition to that box (below), keeping the orientation |
| `FocusAt` | world `AABB` | — | the same box at the perspective view (below); what `F` does |
| `ResetView` | — | — | a transition to the default pose above; what `F` does with nothing selected |
| `MoveTo` | focal point, pitch (deg), yaw (deg), focal distance | — | a transition to that pose |
| `OrbitBy` | mouse delta in pixels | — | the Orbit behaviour of below, applied immediately; what the orientation gizmo's disc does |
| `IsAnimating` | — | bool | true while a transition runs |
| `SetPose` | position, pitch (deg), yaw (deg), focal distance | — | sets the state directly (clamped); cancels a running transition |
| `SetViewportSize` | width, height | — | updates the aspect ratio |
| `GetViewMatrix` | — | `glm::mat4` | inverse of the camera's world transform |
| `GetProjectionMatrix` | — | `glm::mat4` | reversed-Z perspective of [§6.1.2](06-Renderer.md) with `FieldOfView`, aspect, `NearClip`, `FarClip` |
| `GetGizmoProjection` | — | `glm::mat4` | the same field of view, aspect, near and far with the conventional 0–1 depth range (§10.3.1: ImGuizmo never sees the renderer's reversed-Z matrix) |
| `GetPosition`, `GetRotation` | — | Vec3, quaternion | rotation = yaw about +Y, then pitch about +X, no roll |
| `GetPitch`, `GetYaw` | — | degrees | |
| `GetFocalPoint` | — | Vec3 | `position + forward × FocalDistance` |
| `GetFocalDistance` | — | float | |

**Behaviour:**
- **Fly** (right mouse held):
  - mouse delta changes yaw (`−dx × LookSensitivity`) and pitch (`−dy × LookSensitivity`), with pitch clamped to ±89°;
  - W/S move along forward, A/D along right, E/Q along world +Y/−Y, at `FlySpeed` (× `BoostMultiplier` with Shift) m/s;
  - the wheel multiplies `FlySpeed` by 1.25 per notch up and by 0.8 per notch down, clamped to 0.1–200;
  - the cursor is hidden and locked while flying.
- **Orbit** (Alt + LMB): rotate yaw/pitch by `OrbitSensitivity` per pixel around the focal point (`position + forward × FocalDistance`), keeping the focal point fixed.
- **Pan** (MMB): move the position and focal point along camera right/up by `delta × PanFactor × FocalDistance`.
- **Dolly** (wheel, not flying): `FocalDistance *= DollyFactor` per notch towards the target (÷ away), clamped to 0.05–100000. The position moves so the focal point stays fixed.
- **Transitions** (F, double-click, `viewport.focus`, an orientation-gizmo click, and anything else that moves the view): one 0.2 s ease-out (`1 − (1 − t)³`) that moves the whole pose — focal point, pitch, yaw and focal distance — with the yaw taking the shortest way round, so a snap to an axis behind the camera does not sweep all the way around it. The position is derived from the pose every frame rather than interpolated, which lets one mechanism cover a move that keeps its orientation and a move that turns the camera. Any input ends a transition, and so does `SetPose`.
  - `Focus` (double-click, `viewport.focus`) frames the box and **keeps the orientation**, because an agent framing a subject from the angle the user was already looking at should not turn the view under their cursor;
  - `FocusAt` (`F`) frames the box at the **perspective view** of yaw 45° and pitch −30°, so two faces of the selection are visible rather than one;
  - `ResetView` (`F` with no selection) moves to the default pose;
  - the box is the centre of the selection's combined world AABB, with a 1 m box around entities without bounds, and the distance is `max(radius, 0.5) / sin(FOV/2) × 1.2` clamped to the focal-distance limits.
- The camera pose is saved per scene in `.basalt/EditorState.json` (§10.7.2) when the scene is closed and at shutdown. A scene opened for the first time uses the defaults above.

## 10.4 Commands, undo and redo

**Every mutation of the edit scene, of JSON assets (materials, prefabs) or of project settings goes through an `EditorCommand` executed by `UndoStack`.** This is true for the UI and the RPC alike, and it is what makes agent actions undoable by a human and vice versa.

The following are **not** commands and are **not undoable**:
- file operations: create, import, move or delete an asset; `script.write`; `test.write`; new or open scene and project; save;
- selection and camera changes;
- edits to the runtime scene during play.

### 10.4.1 Base class and undo stack

**`EditorCommand`** — abstract base class of every undoable edit (`Editor/Source/Editor/Commands/`). Each concrete command (§10.4.2) stores exactly the data its row lists.

| Member | Kind | Contract |
|---|---|---|
| `Execute(EditorContext&)` | pure virtual, returns `Result<void>` | first execution **and** redo; on failure the scene is unchanged |
| `Undo(EditorContext&)` | pure virtual, returns `Result<void>` | restores the state from before `Execute` |
| `GetDescription()` | pure virtual, returns `std::string` | human-readable, e.g. `Set Transform on 'Player'`; shown in the Edit menu, Agent Activity and `editor.history` |
| `MergeWith(const EditorCommand& next)` | virtual, returns bool, default false | true = this command absorbed `next` (continuous edits, §10.4.2) |

**`UndoEntry`** (one applied or redoable command):

| Field | Type | Meaning |
|---|---|---|
| `Index` | uint64 | the `UndoIndex`, assigned on push, never reused |
| `Command` | owned `EditorCommand` | |
| `Source` | `CommandSource` | default `UI` |
| `Time` | system clock time point | time of the push or of the last merge |

**`UndoStack`** — one per editor (`EditorContext::Undo`), main thread only. `MaxEntries` = 500.

| State | Type | Initial | Meaning |
|---|---|---|---|
| `m_Entries` | deque of `UndoEntry` | empty | oldest first |
| `m_Cursor` | size | 0 | number of applied entries; entries at `m_Cursor` and above are redoable |
| `m_NextIndex` | uint64 | 1 | next `UndoIndex` |
| `m_BaseIndex` | uint64 | 0 | the index "before" the oldest retained entry |
| `m_SavedIndex` | uint64 | 0 | the save point |
| `m_SavedIndexReachable` | bool | true | false once the save point was trimmed away |

| Operation | Inputs | Output | Errors |
|---|---|---|---|
| `Execute` | owned command, `CommandSource`, `EditorContext&` | the `UndoIndex` of the new (or merged) entry | the command's own error; nothing is pushed |
| `Undo` | `EditorContext&` | the new current index | `InvalidState` "nothing to undo"; the command's error |
| `Redo` | `EditorContext&` | the new current index | `InvalidState` "nothing to redo"; the command's error |
| `UndoTo` | index, `EditorContext&` | — | `NotFound` (step 4 below); the first command error |
| `Clear` | — | — | — |
| `GetCurrentIndex` | — | `Index` of the last applied entry, or `m_BaseIndex` if none is applied | — |
| `GetBaseIndex`, `GetCursor`, `GetEntries` | — | the state above | — |
| `CanUndo` / `CanRedo` | — | `m_Cursor > 0` / `m_Cursor < size` | — |
| `MarkSaved` | — | `m_SavedIndex = GetCurrentIndex()`, `m_SavedIndexReachable = true` | — |
| `IsDirty` | — | bool (step 5 below) | — |

**Exact semantics:**
1. **`Execute`:**
   1. If `m_Cursor < size` (redo entries exist), erase the entries after the cursor.
   2. If the top entry is applied, was executed less than 1,000 ms ago, and `top.Command->MergeWith(*command)` returns true: run `command->Execute`. On success, discard `command` (the top entry already absorbed its new values), refresh the top entry's `Time`, and return the top entry's `Index` unchanged. On failure, return the error (the top entry is unchanged).
   3. Otherwise run `command->Execute`. On failure, return the error and push nothing.
   4. On success, push `{ m_NextIndex++, command, source, now }` and increment the cursor.
   5. If `size > MaxEntries`, pop the front entry and set `m_BaseIndex = popped.Index`. If the save point was that entry or older, set `m_SavedIndexReachable = false`.
   6. Return the new entry's `Index`.
2. **`Undo`:** if there is nothing to undo → `InvalidState` ("nothing to undo"). Otherwise call `Undo` on the entry at `m_Cursor - 1`. On success decrement the cursor. On failure, log `Error` under tag `Editor` and return the error with the cursor unchanged.
3. **`Redo`:** the mirror image, calling `Execute`.
4. **`UndoTo(index)`:** requires `m_BaseIndex ≤ index ≤ GetCurrentIndex()`, else `NotFound` ("undo index N is no longer in history" or "is not applied"). Undo repeatedly until `GetCurrentIndex() == index`, stopping at the first failure.
5. **`IsDirty()`** = `!m_SavedIndexReachable || GetCurrentIndex() != m_SavedIndex`. Asset and project-settings commands also count, so the flag can over-report after a material edit (those commands write their file immediately). This is accepted for simplicity.
6. **`Clear()`** is called when a scene or project is opened, created or closed. `m_BaseIndex = m_NextIndex - 1`, so indexes keep increasing and an agent's old indexes can never refer to new entries.
7. Commands must be **deterministic on redo**: any UUID, handle or derived value generated during the first `Execute` is stored in the command and reused on redo. This way later commands that refer to those UUIDs stay valid.

### 10.4.2 Concrete commands

Every command stores only the data listed. "Scene" is always the **edit scene**. All of them validate their inputs in `Execute` and return `NotFound` or `ValidationFailed` without changing anything if the input is invalid.

| Class | Stored data | `Execute` | `Undo` |
|---|---|---|---|
| `CreateEntityCommand` | `json m_EntityData` (one entity in scene format, [§5.5](05-ECS-Scene.md), with its `ID` already assigned); `UUID m_Parent` (0 = root); `int32_t m_SiblingIndex` (−1 = last) | Deserialize the entity with that `ID` and components; parent it | Destroy that entity immediately |
| `DestroyEntityCommand` | `UUID m_EntityID`; `json m_Subtree` (pre-order serialized subtree, captured at first execute); `UUID m_Parent`; `int32_t m_SiblingIndex` | Capture (first time), then destroy immediately (edit scene) | Re-deserialize the subtree with the same UUIDs at the same parent and sibling index |
| `DuplicateEntityCommand` | `UUID m_SourceID`; `uint32_t m_Count`; `glm::vec3 m_Offset`; `std::vector<std::vector<UUID>> m_CreatedIDs` (per copy, pre-order; generated at first execute) | Copy `i` (1..Count) = deep copy of the source subtree using `m_CreatedIDs[i-1]`, with internal `EntityRef`s remapped. Its root's local `Translation += i × Offset`. It is named by the rule of [§5.4.2](05-ECS-Scene.md) (`"<base> (<k>)"`, smallest free `k ≥ 2` among siblings) and becomes the next sibling after the source. | Destroy all created roots |
| `SetParentCommand` | `UUID m_EntityID`; `UUID m_OldParent, m_NewParent`; `int32_t m_OldSiblingIndex, m_NewSiblingIndex`; `bool m_KeepWorld`; `TransformData m_OldLocal, m_NewLocal` (computed at first execute) | Reparent, set sibling index, set `m_NewLocal`. Rejects cycles (`ValidationFailed`). | Restore parent, index and `m_OldLocal` |
| `RenameEntityCommand` | `UUID m_EntityID`; `std::string m_OldName, m_NewName` | Set the name, normalised by the `Name` rules of [§5.2](05-ECS-Scene.md): trimmed; `/` replaced with `_`; empty → `"Entity"`; max 256 bytes | Restore |
| `SetActiveCommand` | `UUID m_EntityID`; `bool m_Old, m_New` | Add or remove `InactiveTag` | Restore |
| `SetTagCommand` | `UUID m_EntityID`; `std::string m_Old, m_New` | Set tag (0–64 chars); adds `TagComponent` if missing | Restore (removes `TagComponent` if it was absent) |
| `AddComponentCommand` | `UUID m_EntityID`; `std::string m_Component`; `json m_Fields` (initial values, may be empty) | `ComponentDescriptor::Add`, then `Set(m_Fields)` | `Remove` |
| `RemoveComponentCommand` | `UUID m_EntityID`; `std::string m_Component`; `json m_Serialized` (captured at first execute) | `Remove` | `Add` + `Set(m_Serialized)` |
| `SetComponentFieldsCommand` | `UUID m_EntityID`; `std::string m_Component`; `json m_OldFields` (values of exactly the keys being changed, captured at first execute); `json m_NewFields` (after validation and clamping); `std::vector<std::string> m_OldOverrides`; `bool m_Continuous` | `Set(m_NewFields)`. For prefab instances, add each changed path `"<Component>.<Field>"` to `PrefabComponent.Overrides`. | `Set(m_OldFields)`; restore `m_OldOverrides` |
| `InstantiatePrefabCommand` | `AssetHandle m_Prefab`; `UUID m_Parent`; `std::optional<TransformData> m_Transform`; `std::string m_NameOverride`; `std::vector<UUID> m_CreatedIDs` (pre-order; generated at first execute) | `Scene::InstantiatePrefab` with the forced UUID list | Destroy the created root |
| `CreatePrefabFromEntityCommand` | `UUID m_EntityID`; `std::filesystem::path m_Path`; `AssetHandle m_PrefabHandle` (generated at first execute); `json m_PreviousSubtree` | First execute: write `.prefab` + `.meta` (file op), then add `PrefabComponent`s to the subtree. Redo: add the `PrefabComponent`s only. | Restore `m_PreviousSubtree` (removes `PrefabComponent`s). The prefab file is **kept**. |
| `ApplyPrefabOverridesCommand` | `UUID m_InstanceEntity`; `std::vector<std::string> m_Paths` (empty = all overrides); `json m_OldPrefabData`; `json m_NewPrefabData` | Compute the new prefab JSON (first time), write the `.prefab`, clear the applied paths from `Overrides`, propagate to all instances ([§5.6](05-ECS-Scene.md)) | Write `m_OldPrefabData`, restore `Overrides`, propagate |
| `RevertPrefabOverridesCommand` | `UUID m_InstanceEntity`; `std::vector<std::string> m_Paths` (empty = all); `json m_OldSubtree` | Set each listed field back to the prefab's value and remove it from `Overrides` | Restore `m_OldSubtree` |
| `UnpackPrefabCommand` | `UUID m_InstanceRoot`; `json m_RemovedPrefabComponents` (UUID → component JSON) | Remove `PrefabComponent` from every entity of the instance | Re-add them |
| `SetAssetDataCommand` | `AssetHandle m_Asset`; `json m_OldData, m_NewData` | Validate and write the asset file atomically; hot reload it; prefabs propagate | Write `m_OldData`; hot reload; propagate |
| `SetProjectSettingsCommand` | `json m_OldSettings, m_NewSettings` (the whole project document except `Format`, `Version`, `Name` and `EngineVersion`) | Validate, write the `.bsproj`, apply live (input actions, physics layers, quality, volumes) | Write and apply `m_OldSettings` |
| `SetSceneSettingsCommand` | `json m_Old, m_New` | Set scene `Settings` | Restore |
| `CompositeCommand` | `std::vector<Scope<EditorCommand>> m_Commands`; `std::string m_Description` | Execute in order. If one fails, undo the ones already executed in reverse order and return that failure, with the failing index in the error data (`FailedIndex`). | Undo in reverse order |

**`CompositeCommand::MergeWith(next)`** returns true only if `next` is a `CompositeCommand` of the same length and every command at index *i* `CanMergeWith` the one at index *i*. Merging then delegates to each pair in turn. This is what makes §10.3.1's multi-selection drag one undo step: the viewport submits the whole selection as one composite every frame of the drag, and each frame folds into the composite the first frame made, which still holds the poses from before the drag began.

**`SetComponentFieldsCommand::MergeWith(next)`** returns true only if all of these hold:
- `next` is a `SetComponentFieldsCommand` for the same entity and component;
- both have `m_Continuous == true`;
- they change the same set of keys.

When it merges, it keeps its own `m_OldFields` and takes `next.m_NewFields`. A gizmo drag or slider drag therefore produces one undo entry. Continuous commands come only from the UI, while the mouse button is held; RPC commands are never continuous.

`CanMergeWith(next)` asks the same question without changing anything, and is what `MergeWith` is built from. A command that absorbs several others decides with it first, so a composite never merges halfway and ends up holding some entities from this frame and some from the last.

`TransformData` is `{ glm::vec3 Translation; glm::quat Rotation; glm::vec3 Scale; }`.

## 10.5 Play mode

### 10.5.1 State machine

```
              StartPlay                    PausePlay
     Edit ───────────────▶ Playing ───────────────▶ Paused
      ▲                      │  ▲                     │
      │         StopPlay     │  └──── ResumePlay ─────┘
      └──────────────────────┴───────────────────────┘ StopPlay (from Playing or Paused)

     StepPlay(n): from Playing → PausePlay first, then the same as from Paused.
                  From Paused → PendingStepFrames += n (each frame runs one update, §10.1.1).
```

| Call | Allowed from | Otherwise |
|---|---|---|
| `StartPlay` | `Edit` with a project open | `InvalidState` ("already playing" / "no project open") |
| `StopPlay` | `Playing`, `Paused` | `InvalidState` ("not playing") |
| `PausePlay` | `Playing` | `InvalidState`; from `Paused` it is a no-op that succeeds |
| `ResumePlay` | `Paused` | `InvalidState`; from `Playing` it is a no-op that succeeds |
| `StepPlay(n)` | `Playing`, `Paused`; n = 1–100000 | `InvalidState` from `Edit`; `ValidationFailed` for n out of range |

While not in `Edit`, these are refused with `InvalidState` ("stop play mode first"): opening, creating or closing a scene or project, `project.setSettings`, `project.clearCache`, `asset.move`, `asset.delete`, and every undoable edit command with `Context: "Edit"`.

### 10.5.2 Transition steps (exact order)

**`StartPlay(options)`:**
1. Check the preconditions (table above).
2. Collect the edit scene's asset dependency set. If any of those assets has a pending import job, wait for those jobs: block the main thread, polling `JobSystem::Update()` every 10 ms, for at most 30 s. The UI shows a modal "Waiting for imports". If the wait times out, continue, log `Warn` "Starting play with N assets still importing", and those assets use placeholders.
3. `PlayOptions = options`. If `EditorSettings.ClearConsoleOnPlay`, clear the Console view.
4. `RuntimeScene = Scene::Copy(EditScene)` (UUIDs preserved).
5. Configure time: deterministic flag. If deterministic, seed the PRNG from `Settings.Test.Seed`.
6. `RuntimeScene->PreloadDependencies()`.
7. `RuntimeScene->OnRuntimeStart()`. It creates physics, audio and the Lua VM, then calls `OnCreate`. Errors inside it (a failing body creation, a script error) are logged and the affected objects are skipped or faulted. **Play still starts.**
8. `State = Playing`, or `Paused` if `options.StartPaused`. Emit the `PlayStateChanged` event (§11.4.17).
9. The selection is kept (its UUIDs are valid in the copy).

**`StopPlay()`:**
1. Check the preconditions.
2. `RuntimeScene->OnRuntimeStop()`: `OnDestroy` for all instances, then tear down physics, audio voices and the VM.
3. `RuntimeScene.reset()`. A Debug assert checks `use_count() == 1` just before the reset.
4. `State = Edit`; `PendingStepFrames = 0`; `Selection.Validate(*EditScene)`.
5. Pending frame-spanning RPC requests that depend on play (`play.runFrames`, `play.waitUntil`, `play.step`, `viewport.captureSequence`, `input.sequence`) complete with `InvalidState` ("play stopped").
6. Input cursor mode resets to `Normal`. Emit `PlayStateChanged`.

**`PausePlay()`:** `State = Paused`; `AudioEngine::PauseAll(true)`; emit the event.

**`ResumePlay()`:** `State = Playing`; `PendingStepFrames = 0`; `AudioEngine::PauseAll(false)`; emit the event.

**`StepPlay(n)`:** if `Playing`, `PausePlay()` first. Then `PendingStepFrames += n`. Each following editor frame runs exactly one `OnUpdateRuntime(FixedDeltaTime)` while the counter is above 0. Stepping always uses `FixedDeltaTime`, deterministic or not, and audio stays paused.

**Implementation notes (M9.7):**
- The play scene is `Scene::Copy` of the edit scene, so what the game does cannot reach the scene the user is editing; §10.1.2's `EditScene` is non-null whenever a project is open, so a project whose startup scene cannot be read opens an empty one and the copy always has something to copy.
- The frame's scene update is `EditorLayer::UpdateScene` (§10.1.1 step 5): `Edit` updates the edit scene with `OnUpdateEditor`, `Playing` updates the runtime scene with `OnUpdateRuntime`, and `Paused` runs one `OnUpdateRuntime(FixedDeltaTime)` per queued step. The step is the **running scene's own** `TimeState::FixedDeltaTime` -- 1/`Settings.Physics.FixedRate` under [§7.9](07-Physics.md), overridden by a scene's own `Settings.FixedDeltaTime` -- so a project at 30 Hz steps at 30 Hz and a deterministic frame hands the scene the delta it simulates at.
- `CloseProject` is refused while playing (§10.5.1's list), because the runtime scene was built from the project's assets.
- The transport buttons of §10.3.1 are drawn by the viewport panel, which reaches `EditorLayer` through `EditorPanel::Layer`: §10.1.2 puts the operations there and every other panel reads editor state from the context.

**Lua `Application.Quit()`** in the editor sets a flag. `StopPlay()` then runs at the end of that frame, after rendering.

**Script errors** never stop play. They appear in the Console, increment `play.state.ScriptErrors`, and show a red badge with the count on the Play button.

## 10.6 Robustness

### 10.6.1 Autosave

`AutosaveService` (owned by `EditorLayer`):
- **When:** every `EditorSettings.AutosaveIntervalSeconds` seconds of wall time (default 120, range 30–3600, 0 = disabled), checked once per frame (§10.1.1 step 8). It runs only when `State == Edit`, `Undo.IsDirty()` is true, and no autosave write is already in flight.
- **What:**
  1. Serialize `EditScene` to a JSON string on the main thread with `SceneSerializer`.
  2. Hand the string to one `ThreadPool` task, which writes it atomically (tmp + rename) to `.basalt/autosave/<key>.scene`. `<key>` is the scene handle hex, or `untitled` for a never-saved scene.
  3. The same task writes `.basalt/autosave/<key>.autosave.json` = `{ "Format": "Autosave", "Version": 1, "Scene": "<handle or null>", "ScenePath": "<assets-relative or null>", "Time": "<ISO-8601 UTC>", "SessionPid": <pid>, "UndoIndex": <n> }`.
- **Failure:** log `Warn` "Autosave failed: <reason>" under tag `Editor`. Retry at the next interval.
- **Cleanup:**
  - a successful explicit save of a scene deletes that scene's two autosave files;
  - a clean shutdown deletes the autosave files whose `SessionPid` is this process.

> **Implementation note.** The interval starts when `OpenProject` builds the service, so a fresh editor does not
> autosave its startup scene immediately. Nothing but `CloseProject` (bounded at two seconds) and the tests ever
> *wait* for an autosave write; the frame that raises one carries on.

### 10.6.2 Session lock and crash recovery

**Session lock:**
- `OpenProject` creates `.basalt/session.lock` = `{ "Pid": <pid>, "StartTime": "<ISO-8601 UTC>", "Executable": "BasaltEditor" }`.
- **If a lock already exists:**
  - if its `Pid` is alive **and** that process's executable name starts with `BasaltEditor` → open fails with `ValidationFailed` ("Project is already open in another editor (pid N)"). In the CLI this is exit code 3;
  - otherwise the previous session ended without a clean shutdown (a crash). Overwrite the lock and run the recovery check.
- Clean shutdown deletes the lock.
- Process liveness: `OpenProcess` + `GetExitCodeProcess` on Windows; `kill(pid, 0)` plus the executable name from `/proc/<pid>/exe` (Linux) or `proc_pidpath` (macOS).

**Recovery check:**
- An autosave is **recoverable** if its `SessionPid` is not this process and its `Time` is newer than the scene file's modification time (always true for `untitled`).
- Windowed: a modal lists recoverable scenes with Recover and Discard buttons per scene.
- Headless: no modal. Each recoverable scene is logged as `Warn` "Recoverable autosave for <path> from <time>; use scene.recoverAutosave", and is listed in `project.info.RecoverableAutosaves`.
- Recoverable autosaves are never deleted automatically. Only Recover, Discard, or `scene.recoverAutosave` (§11.4.4) remove them.
- **Recover:**
  1. open the scene (or a new untitled scene);
  2. replace its content with the autosave's;
  3. clear the undo stack;
  4. mark the scene dirty (the save point becomes unreachable);
  5. delete the two autosave files.
- **Discard:** delete the two files.

> **Implementation note.** The lock is `Editor/Source/Editor/SessionLock.h`: `EditorLayer::OpenProject` takes it once
> the project file has opened and before anything is built on it, `EditorLayer::CloseProject` deletes it, and its destructor
> deletes it too, so a clean shutdown leaves nothing behind whatever path it took. A lock whose pid is gone, whose executable
> is not an editor, or whose file cannot be read is taken over -- with one `Warn` in the last case -- rather than refusing to
> start forever. The decision is `LockIsHeldByAnotherEditor`, a pure function of the lock, the name the platform reports for
> its pid and this process's own pid, so the rule is tested without starting an editor. From the command line a refusal is the
> fatal startup error of §10.1.1 step 3: exit code 3, with the reason on stderr.
>
> The recovery check itself (`AutosaveService::FindRecoverable`), the `RecoverableAutosaves` listing and
> `EditorLayer::RecoverAutosave` / `DiscardAutosave` are implemented and tested, and run on every open. The windowed modal is
> not: a headless editor logs the line above, and the RPC verbs that drive it
> (`project.info.RecoverableAutosaves`, `scene.recoverAutosave`) arrive with §15.3.

### 10.6.3 Unsaved changes

**Windowed, UI-initiated** (close window, new or open scene, new, open or close project): when `Undo.IsDirty()`, a modal asks "Save changes to `<scene>`?":
- **Save:** save, then continue. If the save fails, show the error and cancel the action.
- **Don't Save:** continue, discarding the changes.
- **Cancel:** abort the action.

**RPC-initiated or headless:** no prompt. The command fails with `InvalidState` ("unsaved changes in `<path>`; call scene.save or pass Force: true") unless its `Force` param is true, in which case the changes are discarded.

**Implementation notes (M9.8):**
- `EditorLayer::RequestQuit(force)` returns `Result<void>` and holds the refusal: `!force && Undo.IsDirty()` is `InvalidState`, and only an accepted quit calls `Application::Close()`. The windowed modal arrives with §10.3's panel work and will call the same function with `Force` once the user answers it, so nothing else needs to know the rule.
- `OpenScene` refuses a dirty scene the same way (§10.6.3 lists it among the actions that discard the open scene), and `OpenProject` passes `Force` for its startup scene because a project that was just opened has nothing to lose.
- The windowed prompt is raised by `EditorChrome::AskBeforeDiscarding`, which asks only a windowed editor with a dirty undo stack and
  returns false everywhere else, so an agent, the command line and the headless tests reach the layer's refusal instead. The `UnsavedAction`
  the prompt carries is what it runs afterwards: `UnsavedChangesPrompt` names the action and the chrome keeps its payload -- the scene to open,
  or the new scene's path and template -- until the user answers. Quit was the first of the four; Open Scene (both from the File menu and from
  section 10.3.12's dialog), New Scene and Close Project join it.
- The windowed prompt is `Editor/Source/Editor/UnsavedChangesPrompt.h` — the rule as a state machine (`Request`, `IsShowing`, `AnswerWith`, `Dismiss`) that `EditorChrome::DrawUnsavedChanges` draws and `EditorLayer::AskBeforeClosing` raises. It is a centred window rather than one of the menu's popups because the event that raises it has no window to open a popup from. `Application::OnEvent` now forwards an event to the layers *before* its own `WindowClose` handling, which is what lets the editor mark the close `Handled`; `Input::OnEvent` still sees every event first, and no layer handles the resize or minimise events.

### 10.6.4 Long operations

Imports, exports and test runs run as **jobs** (§11.6). In windowed mode, a non-blocking progress popup at the bottom-right lists running jobs (kind, progress %, Cancel button). Only `StartPlay`'s import wait (§10.5.2) is modal.

## 10.7 Editor settings and state files

### 10.7.1 `.basalt/EditorSettings.json` (per project, per machine)

Location: `<Project>/.basalt/EditorSettings.json` ([§3.11](03-CoreSystems.md) format `"EditorSettings"`). It is gitignored with the rest of `.basalt/`, so preferences are per machine.

```json
{
  "Format": "EditorSettings",
  "Version": 1,
  "FontSize": 15,
  "AutosaveIntervalSeconds": 120,
  "ClearConsoleOnPlay": true,
  "ExternalScriptEditor": "",
  "ShowGrid": true,
  "ShowIcons": true,
  "ShowColliders": false,
  "ShowEditorOverlaysInPlay": false,
  "Gizmo": { "Mode": "Translate", "LocalSpace": false, "SnapEnabled": false, "TranslateSnap": 0.5, "RotateSnap": 15.0, "ScaleSnap": 0.1 },
  "Camera": { "FlySpeed": 5.0, "BoostMultiplier": 3.0, "LookSensitivity": 0.15, "OrbitSensitivity": 0.3, "FieldOfView": 60.0 },
  "Viewport": { "ExposureMode": "Auto", "ExposureEvOffset": 0.0 }
}
```

| Field | Type | Default | Range / rules |
|---|---|---|---|
| `FontSize` | int | 15 | 10–24 |
| `AutosaveIntervalSeconds` | int | 120 | 0 or 30–3600 |
| `ClearConsoleOnPlay` | bool | true | |
| `ExternalScriptEditor` | string | `""` | Command line with `{file}` and `{line}` placeholders, e.g. `code -g {file}:{line}`. Empty = OS default application (no line). |
| `ShowGrid`, `ShowIcons`, `ShowColliders` | bool | true, true, false | |
| `ShowEditorOverlaysInPlay` | bool | false | draws the editor's own visualisation inside a running session (§10.3.1) |
| `Gizmo` | `GizmoState` | as §10.3.1 | ranges as §10.3.1 |
| `Camera` | subset of `EditorCameraSettings` | as §10.3.13 | ranges as §10.3.13 |
| `Viewport` | `ViewportSubset` | `Auto`, 0.0 | `ExposureMode` is `Auto` or `Locked` (§10.3.1); `ExposureEvOffset` is −5 to +5 EV |

**Implementation notes (M9.8):**
- `EditorSettings.h` holds the struct, `GizmoState` and `GizmoMode` (which §10.1.2 puts in the context, so §10.7.1 can persist them and the View menu can reach them), `LoadEditorSettings` and `SaveEditorSettings`. `EditorContext::GetSettings()` is the copy the panels read, and `EditorLayer::OpenProject` fills it from the project and `CloseProject` writes it back.
- The read is field by field: a key the file does not hold keeps its default, so a file an older editor wrote opens, and `Clamp` puts a value outside a range back inside it rather than refusing to start. A file whose `Format` is not `EditorSettings`, or that cannot be parsed, is moved to `EditorSettings.json.bad`, logged as `Warn`, and answered with the defaults.
- `FontSize` reaches the theme through `ImGuiLayer::SetFontSize`, which clamps to 10–24 and restyles only when the size changed; `EditorLayer::OpenProject` pushes the loaded value in, and the preferences panel pushes every edit.
- `ShowGrid` and `ShowIcons` are applied by `ViewportPanel` to the grid and icon passes every frame, which is also where `G` toggles the grid (§10.3.12). `ShowColliders` is read by the same `ViewportPanel` and passes through `EditorDebugDrawOptions::ShowAllColliders`, so it turns §6.12.4's wireframes on for every collider instead of only the selection. The View menu and the preferences panel draw the one setting; the View menu writes it straight into `EditorContext::GetSettings()` and the panel calls `Apply`, which is what saves the file.
- `Viewport.Exposure` and `Viewport.ExposureEvOffset` are §20.8.3's control and are applied by the same `ViewportPanel` every frame through `ApplyExposureView` (§10.3.1). The held exposure is not a setting: it is metered, lives in the panel, and is metered again when the mode is chosen, a scene opens or **Re-meter** is pressed.
- `ShowEditorOverlaysInPlay` is applied by the same `ViewportPanel`, through one predicate that `BuildView`, `DrawStatsOverlay`, `DrawGizmo` and the orientation gizmo all consult (§10.3.1). The preferences panel and the Play menu draw the setting; the viewport's toolbar offers it as a button while a session runs.

An invalid file is renamed to `EditorSettings.json.bad` and defaults are used, with `Warn` "EditorSettings.json was invalid and has been reset (<reason>)". With no project open, defaults are used and nothing is written.

### 10.7.2 `.basalt/EditorState.json` (per project, per machine)

```json
{
  "Format": "EditorState",
  "Version": 1,
  "LastScene": "77aa00bb11cc22dd",
  "Cameras": { "77aa00bb11cc22dd": { "Position": [0, 3, 10], "Pitch": -15.0, "Yaw": 0.0, "FocalDistance": 10.0 } },
  "OpenPanels": { "Game View": false, "Project Settings": false, "Render Stats": false, "Agent Activity": true, "Editor Preferences": false },
  "AgentActivityClosedByUser": false,
  "ContentBrowserFolder": "Scripts"
}
```

- `OpenProject` opens `LastScene` if it still exists, else the project's `StartupScene`. If that is also missing, it creates a new untitled scene from the `Default3D` template.
- An invalid file is ignored, with `Warn`.

**Implementation notes (M9.8):** `Editor/Source/Editor/Project/EditorState.h` is the whole store: `EditorState` and
`EditorCameraSnapshot`, their `ToJson`/`FromJson`, and `LoadEditorState`/`SaveEditorState` beside `.basalt/EditorSettings.json`. Like
section 10.7.1's file it is read key by key, so a state an older editor wrote opens, and unlike it an invalid file is only ignored — the
session state is a convenience and is never worth refusing a project over. `CloseProject` captures it (the open scene, the camera of that
scene, and every panel's `IsOpen`) before the context drops the edit scene; `OpenProject` reads it before opening a scene, so
`OpenStartupScene` prefers `LastScene` and puts the camera's saved pose back. `ContentBrowserFolder` is stored and not yet read: the content browser has no folder navigation.
`AgentActivityClosedByUser` is read (M10.10): section 10.3 opens the Agent Activity panel on the first RPC request of a session unless
this is set, and the panel sets it when its window is closed -- `ImGui::Begin` returning false in the frame the close button was pressed
is the only signal that distinguishes "closed" from "collapsed", and the panel reads it before the layer stops drawing it.

### 10.7.3 `RecentProjects.json` (per user)

Location: `<UserConfigDir>/BasaltEditor/RecentProjects.json`.

```json
{ "Format": "RecentProjects", "Version": 1, "Projects": [ "/home/me/Games/Tetris/Tetris.bsproj" ] }
```

- `Projects` holds at most 10 absolute `.bsproj` paths, newest first. Opening a project moves it to the front.
- The launcher (§10.3.11) reads it.
- An invalid file is replaced by an empty list, with `Warn`.

**Implementation notes (M9.8):** `Editor/Source/Editor/Project/RecentProjects.h` is the whole
store -- `LoadRecentProjects`, `SaveRecentProjects`, `RememberProject` (what `OpenProject` calls) and `ForgetProject` (what the launcher's
Remove uses). Entries are normalised with `weakly_canonical`, so opening the same project through another path moves one entry. The
launcher of section 10.3.11 reads the same functions. `PlatformUtils::GetUserConfigDirectory` (03-CoreSystems.md section 3.14) is the
directory it lives in, and `BasaltEditorTests` points `$XDG_CONFIG_HOME` at its results directory so a test run never touches the
machine's list.
