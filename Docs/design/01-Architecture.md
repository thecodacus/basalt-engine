# 01 — Goals and Overall Architecture

## 1.1 Goals

- Production-grade, simple and straightforward 3D engine for **Windows 10/11 (x64)**, **macOS 13+ (Apple Silicon)** and **Ubuntu 24.04+ (x64)**.
- One rendering backend: **Vulkan 1.3 through NVRHI** on every platform (MoltenVK on macOS).
- Games are authored in an **editor** and their behaviour is written in **Lua**. No game-specific C++ is needed to ship a game.
- An AI agent can create, run, test and export a complete game (for example Tetris) **without a human**, using a documented, versioned control interface ([11-AgentControl.md](11-AgentControl.md)).
- Every feature is covered by automated tests, including a feature-test scene that exercises every component and the entire scripting API, enforced mechanically ([13-Testing.md](13-Testing.md)).

## 1.2 Non-goals for 1.0

Each is a deliberate cut, listed so nobody builds it by accident. See [17-OpenQuestions.md](17-OpenQuestions.md) for the ones that need the user's call.

- Skeletal animation and glTF animation playback.
- Networking/multiplayer.
- User-authored shaders (materials use the fixed PBR model).
- Nested prefabs (a prefab may not contain another prefab instance; see [05-ECS-Scene.md](05-ECS-Scene.md)).
- Consoles, mobile, Intel Macs, Windows on ARM.
- Cross-platform export (export targets the host platform only).
- Ray tracing, TAA, GI beyond IBL, terrain, particles, navmesh.

## 1.3 Editor model: standalone editor executable (decision)

**Decision:** The editor is a **separate executable** (`BasaltEditor`). Shipped games run on a separate executable (`BasaltRuntime`) that never links editor code. Both link the same static core library (`Basalt`).

**Why:**
1. **Stripping is structural, not conditional.** Editor code is absent from the shipped game because the runtime target never links it, not because of `#ifdef`s that can be forgotten. A CI check verifies it (see 1.5).
2. **Smaller attack/support surface in shipped games.** The runtime has no ImGui, no importers, no RPC server and no file watcher.
3. **One configuration per product.** The editor builds in Debug/Release; the runtime builds in Debug/Release/Dist. An embedded model would need editor-on and editor-off variants of every object file.
4. **Play-in-editor still exercises the real runtime.** The editor runs the game through the same `Scene::OnUpdateRuntime` code path the runtime uses, so "works in editor" means "works exported", except for asset loading, which is covered by the export smoke test ([12-Export.md](12-Export.md)).

The embedded alternative (one binary, editor stripped by a define) was rejected for reasons 1–3.

## 1.4 Targets and dependency graph

```
                 ┌───────────────────────────┐
                 │  ThirdParty (static libs) │  glfw, nvrhi, nvrhi_vk, glm, EnTT, Jolt,
                 │                           │  lua, sol2, miniaudio, spdlog, json, cgltf,
                 │                           │  stb, zstd, meshoptimizer, mikktspace, ...
                 └─────────────┬─────────────┘
                               │
                    ┌──────────▼──────────┐
                    │ Basalt (static lib) │  Core, Platform, Renderer, Scene, Asset (runtime),
                    │                     │  Physics, Audio, Scripting, UI overlay, Serialization
                    └──┬───────────────┬──┘
                       │               │
        ┌──────────────▼───┐      ┌────▼──────────────┐
        │ BasaltEditorLib  │      │ BasaltRuntime     │  (executable; the exported game)
        │ (static lib)     │      └───────────────────┘
        │ Editor UI, ImGui │
        │ backend, asset   │
        │ importers/cooker,│
        │ undo, RPC server,│
        │ exporter         │
        └──┬───────────┬───┘
           │           │
  ┌────────▼───┐  ┌────▼─────────────────┐
  │BasaltEditor│  │ BasaltEditorTests    │
  │(executable)│  │ (doctest, headless)  │
  └────────────┘  └──────────────────────┘

  basaltctl (executable): RPC client + MCP stdio server. Stand-alone: links only
  nlohmann_json and cpp-httplib, never Basalt.

  BasaltTests (executable): doctest unit tests for Basalt.
```

| Target | Kind | Links | Built in |
|---|---|---|---|
| `Basalt` | static lib | third-party libs | all configs |
| `BasaltEditorLib` | static lib | `Basalt`, imgui, ImGuizmo, nfd, cpp-httplib, importer libs | Debug, Release |
| `BasaltEditor` | exe | `BasaltEditorLib` | Debug, Release |
| `BasaltRuntime` | exe | `Basalt` | Debug, Release, Dist |
| `basaltctl` | exe | nlohmann_json, cpp-httplib only (stand-alone; prints to stdout/stderr) | Debug, Release |
| `BasaltTests` | exe | `Basalt`, doctest | Debug, Release |
| `BasaltEditorTests` | exe | `BasaltEditorLib`, doctest | Debug, Release |

**Rule (enforced in code review and by an include-graph check):** code under `Basalt/` never includes anything under `Editor/`. The editor extends the engine only through public extension points: render pass hooks, `AssetManagerBase`, the component registry, the command registry and the layer stack.

## 1.5 Build configurations

| Config | Optimisation | Asserts (`BS_CORE_ASSERT`) | `BS_CORE_VERIFY` | Logging | Vulkan validation | Profiling (Tracy) | Console window (Win) |
|---|---|---|---|---|---|---|---|
| Debug | none (`/Od`, `-O0`), full debug info | on | on | Trace+ to console and file | on by default | only with `BS_ENABLE_PROFILING=ON` | yes |
| Release | `-O2` / `/O2`, with debug info (`-g`, `/Zi`) | on | on | Info+ to console and file | off; `--vk-validation` turns it on | only with `BS_ENABLE_PROFILING=ON` | yes |
| Dist | `-O2` + LTO; the shipped binary is stripped (macOS/Linux `strip -S`, Windows PDB not shipped) | **off** (condition not evaluated) | on (logs Critical and aborts) | Warn+ to file only; Trace compiled out | off; only `--vk-validation` together with `--smoke-test` turns it on | never | no (`WIN32` subsystem) |

**Compile definitions** set by `bs_set_compiler_options` ([02-RepoAndBuild.md §2.2.5](02-RepoAndBuild.md)):
- exactly one of `BS_DEBUG`, `BS_RELEASE`, `BS_DIST`;
- `BS_ENABLE_ASSERTS` in Debug and Release;
- exactly one of `BS_PLATFORM_WINDOWS`, `BS_PLATFORM_MACOS`, `BS_PLATFORM_LINUX`;
- `BS_ENABLE_PROFILING` when Tracy is on.

Code tests these with `#ifdef`, never by value.

Dist exists only for `BasaltRuntime` (the `dist` preset turns off the editor and tests).

**CI stripping check:** the Dist runtime is linked with a linker map, written to `<build>/bin/BasaltRuntime.map` on all three OSes by the `dist` preset ([02-RepoAndBuild.md §2.2.6](02-RepoAndBuild.md)): `/MAP` on MSVC, `-Wl,-Map=<file>` with GNU ld/lld, `-Wl,-map,<file>` with ld64. `Tools/check_dist_symbols.py <mapfile>` fails if any line matches the case-sensitive regex `ImGui|Editor[A-Z]|Importer|RpcServer|httplib|ImGuizmo|nfd_`, with one exception: a string constant is not a match, because the rule is about editor *code* and a string is not a link on the editor. Every linker puts a string's text in the symbol column in its own way — MSVC's string-constant COMDAT (`??_C@…`), ld64's `literal string:` entry — and both are skipped. `Scripting.EditorTimeBudgetMs` is such a case: a manifest key ([12-Export.md §12.4](12-Export.md)) the runtime parses, whose text those linkers would otherwise put in the map's symbol column and turn both the Windows and the macOS job red. The check reads the map, not the stripped binary, because the stripped binary no longer contains the names.

## 1.6 Process model and the main loop

`Application` (in `Basalt`, [03-CoreSystems.md §3.5](03-CoreSystems.md)) owns:
- `Window`, `GraphicsDevice`, `Renderer` globals;
- `VirtualFileSystem`, `ThreadPool`, `AudioEngine`, `LayerStack`;
- the frame allocators and the main-thread queue;
- a `Ref<AssetManagerBase>`.

`BasaltEditor` pushes `ImGuiLayer` (overlay, windowed mode only) and `EditorLayer`. `BasaltRuntime` pushes `RuntimeLayer`.

### 1.6.1 Initialisation order

Construction runs exactly these steps, in this order. A failing step aborts startup as described in its row. Steps marked **[E]** are editor-only, **[R]** runtime-only. Steps 1–3 run in `CreateApplication` before the `Application` object exists. Steps 4–17 run in `Application::Application`, then in the layers' `OnAttach`.

| # | Step | Function | On failure |
|---|---|---|---|
| 1 | Parse the command line | `CommandLineParser::Parse` (§1.9) | print `error: ...` + usage to stderr, exit **2** |
| 2 | **[R]** Locate and parse `game.json` next to the executable (`Contents/Resources/` on macOS; `--game-dir` overrides) | `GameManifest::Load` ([12-Export.md](12-Export.md)) | message box (non-headless) + stderr, exit **3** |
| 3 | Resolve the log file path, `Log::Init` | [03-CoreSystems.md §3.2](03-CoreSystems.md) | cannot fail (falls back to stderr if the file can't be opened, and logs a Warn) |
| 4 | `CrashHandler::Install(<log dir>)`; capture the main thread id | §3.3.2 | — |
| 5 | Log the banner: `Basalt <version> (<config>, <platform>, commit <sha>)`, the command line, the CPU thread count | — | — |
| 6 | `ComponentRegistry::Initialize()`, then `RegisterJsonMigrations()` | §3.10, §3.11.2 | asserts only (programmer errors) |
| 7 | `ScriptEngine::InitializeGlobal()`: builds the `ScriptApiRegistry` (binding descriptors only; no Lua VM yet) | [09-Scripting.md](09-Scripting.md) | asserts only |
| 8 | Create `ThreadPool(max(2, hardware_concurrency - 1))` | §3.9.1 | — |
| 9 | Mount `engine://` and `user://` in the VFS (**[R]** also `assets://` → `<Game>.pak`) | §3.8.3 | message box + log Critical, exit **3** (`Basalt.pak` or `<Game>.pak` missing or corrupt) |
| 10 | `Window::Create(spec, headless)` | §3.6.1 | log Critical + message box, exit **3** |
| 11 | `GraphicsDevice::Create(window, deviceSpec)`; skipped with `--null-gpu` | [06-Renderer.md §6.2](06-Renderer.md) | log Critical `No suitable Vulkan 1.3 device: <reason>` + message box, exit **3** |
| 12 | `Renderer::Initialize(device)`: shader library, pipeline cache, built-in GPU textures, BRDF LUT generation; skipped with `--null-gpu` | [06-Renderer.md](06-Renderer.md) | exit **3** (missing shader blob = broken install) |
| 13 | `AudioEngine::Initialize({ .Headless = headless })` | [08-Audio.md](08-Audio.md) | **not fatal:** log Error, continue with audio disabled (all calls become no-ops) |
| 14 | `PhysicsSystem::InitializeGlobal()` (Jolt allocator, `Factory`, `RegisterTypes`) | [07-Physics.md](07-Physics.md) | asserts only |
| 15 | `BuiltinAssets::Initialize()` (primitive meshes, default materials, textures, font, `DefaultSky`) | [04-AssetSystem.md §4.2](04-AssetSystem.md) | exit **3** |
| 16 | **[R]** `SetAssetManager(RuntimeAssetManager)`, push `RuntimeLayer` → `OnAttach` loads the startup scene and calls `Scene::OnRuntimeStart` | [12-Export.md §12.4](12-Export.md) | message box, exit **3** |
| 16 | **[E]** push `ImGuiLayer` (windowed only) and `EditorLayer` → `OnAttach`: load editor settings, open/create the project (`--project`/`--new-project`; this sets the asset manager and mounts `assets://`, `project://`, `cache://`), start the `FileWatcher`, start the `RpcServer` (unless `--no-rpc`), then run any batch job (`--run-tests`, `--run-batch`, `--export`) | [10-Editor.md](10-Editor.md), [11-AgentControl.md](11-AgentControl.md) | project open failure: log Critical, exit **3** in headless or batch mode; in windowed mode show the error and fall back to the project launcher |
| 17 | `Window::Show()` after the first frame has been presented (avoids a white flash) | — | — |

### 1.6.2 Shutdown order

`Application::~Application` runs these steps in order. It is the exact reverse of initialisation, plus explicit stops for threads.

1. **Detach layers, top to bottom.** Each `OnDetach` releases what its `OnAttach` acquired.
   - **[E]** `EditorLayer::OnDetach`:
     1. stop `RpcServer`. New requests get HTTP 503 with JSON-RPC error `-32009 Busy` `"Editor is shutting down"`; in-flight requests are answered with the same error;
     2. stop play mode if running (`Scene::OnRuntimeStop`);
     3. stop `FileWatcher`;
     4. save editor settings and layout;
     5. close the project (unmount `assets://`, `project://`, `cache://`; release the asset manager reference).
   - **[R]** `RuntimeLayer::OnDetach`: `Scene::OnRuntimeStop`, then release the scene, then `Storage::Save()`.
2. `ThreadPool::Shutdown()`: drops queued tasks and joins running ones.
3. `GraphicsDevice::WaitIdle()` (if present).
4. `SetAssetManager(nullptr)`. The last `Ref`s to assets drop here and their GPU resources are released.
5. `BuiltinAssets::Shutdown()`.
6. `PhysicsSystem::ShutdownGlobal()` (`delete Factory::sInstance`, unregister types).
7. `AudioEngine::Shutdown()`.
8. `Renderer::Shutdown()`.
9. `GraphicsDevice` destroyed: `runGarbageCollection()`, swapchain, NVRHI device, then `VkDevice`, debug messenger, `VkInstance`.
10. `Window` destroyed (`glfwTerminate` when it is the last).
11. Unmount every VFS scheme.
12. `ScriptEngine::ShutdownGlobal()`, `ComponentRegistry::Shutdown()`.
13. Log `Shutdown complete (exit code N)`, then `CrashHandler::Uninstall()`, then `Log::Shutdown()` (flushes).

`main` then returns `Application::GetExitCode()`.

### 1.6.3 Frame sequence

`Application::Run()` loops until `Close()` has been called. One iteration:

| # | Step | Function(s) |
|---|---|---|
| 1 | Measure `realDelta` = time since the previous iteration's step 1 (steady clock). The first frame uses 1/60 s. | `Timer` |
| 2 | Profiler frame marker | `BS_PROFILE_FRAME()` |
| 3 | Poll OS events. GLFW callbacks build events → `Application::OnEvent` → layers top to bottom. | `Window::PollEvents()` |
| 4 | Input snapshot (collector → current state; gamepads polled) | `Input::BeginFrame()` |
| 5 | Drain cross-thread work in submission order: worker results, **[E]** queued RPC requests (time-sliced, [11-AgentControl.md §11.9](11-AgentControl.md)), **[E]** `FileWatcher::ConsumeChanges()` → asset hot reload | `Application::ExecuteMainThreadQueue()` |
| 6 | If rendering is enabled: wait for the fence of the frame that last used this frame-in-flight slot, reset that slot's frame allocator, `runGarbageCollection()`, recreate the swapchain if VSync or size changed, acquire the next swapchain image (headless: offscreen backbuffer), then **drain the pending-upload queue**: create the NVRHI resources for submitted `UploadContext`s, record and execute their copies, and hand the handles to their assets (editor budget 64 MB per frame, [06-Renderer.md §6.2.11](06-Renderer.md)) | `GraphicsDevice::BeginFrame()` |
| 7 | Every layer, bottom to top. Layers update their scene (`Scene::OnUpdateRuntime` or `OnUpdateEditor`, [05-ECS-Scene.md §5.8](05-ECS-Scene.md)) and, if `IsRenderingEnabled()`, record rendering (`SceneRenderer::Render`, [06-Renderer.md §6.6](06-Renderer.md)). | `Layer::OnUpdate(realDelta)` |
| 8 | **[E, windowed]** ImGui frame: `ImGuiLayer::Begin()`, every layer's `OnImGuiRender()`, `ImGuiLayer::End()` (records ImGui draw lists into the frame's command list) | — |
| 9 | If rendering is enabled: close and execute the frame's command lists, present (headless: no present; the backbuffer stays readable for screenshots) | `GraphicsDevice::EndFrame()`, `GraphicsDevice::Present()` |
| 10 | **[E, windowed]** On the first frame: `Window::Show()` | — |
| 11 | Apply deferred layer-stack changes (push/pop requested during this frame), in request order | `LayerStack` |
| 12 | `++m_FrameIndex`. Frame pacing: if `FrameRateLimit > 0`, sleep until `1/FrameRateLimit` s has passed since step 1 (`PlatformUtils::SleepMilliseconds` for all but the last 1 ms, then spin). | — |

**Rendering disabled** (minimized window, framebuffer 0×0, or `--null-gpu`):
- steps 6, 8 and 9 are skipped and `IsRenderingEnabled()` is false;
- the simulation still updates in step 7;
- step 12 sleeps to a 30 Hz cap (minimized only), so a minimized game doesn't spin a core.

**Frame-rate limit defaults:**
- windowed: 0 (VSync paces);
- headless: 60 Hz;
- `play.runFrames` with `Realtime=false` sets the limit to 0 for its duration ([11-AgentControl.md §11.4](11-AgentControl.md)) and restores it afterwards.

### 1.6.4 Threads

| Thread | Created by | Owns / runs | May call | Must never |
|---|---|---|---|---|
| **Main** | OS | ECS and scenes, Lua VMs, ImGui, GLFW (window, events, gamepads), `Input`, NVRHI command-list recording and submission, asset loading (`AssetManagerBase::GetAsset`), VFS mount/unmount, layer stack, RPC request execution, `PhysicsSystem::Step` (blocks while Jolt workers run), audio API calls (`AudioEngine`, `AudioSourceInstance`) | everything | block on a worker task that itself waits on the main thread |
| **Worker 1..N** | `ThreadPool` (step 8) | asset import/cook CPU work, file hashing, PNG encode/decode, thumbnail CPU work, pak compression | `Log`, `FileSystem`, VFS reads, filling an `UploadContext` with CPU data (`TextureData`, `MeshData`, `EnvironmentData`) and calling its `Submit()`, `Application::SubmitToMainThread` | **call NVRHI at all** (no resource creation, no command lists: every NVRHI resource is created on the main thread when `BeginFrame` drains the upload queue, [06-Renderer.md §6.2.11](06-Renderer.md)), touch ECS, Lua, ImGui, `Input` or the layer stack, or wait on another pool task |
| **Jolt job threads** | `PhysicsSystem` (per running scene) | Jolt simulation inside `Step` only; contact callbacks | push into the `PhysicsSystem` contact queue (mutex) | call Lua, touch the ECS |
| **miniaudio device thread** | miniaudio | mixing, decoding | the `ma_vfs` callbacks (VFS reads, thread-safe) | anything else of ours |
| **RPC HTTP threads** **[E]** | `RpcServer` (cpp-httplib pool, 2 threads) | HTTP parsing, auth, JSON schema validation | `Application::SubmitToMainThread` + wait on a future, `Log` | touch any engine state directly |
| **FileWatcher** **[E]** | `FileWatcher::Start` | directory polling | `FileSystem` stat, its own mutex-protected change list | anything else |
| **spdlog flusher** | `spdlog::flush_every` | periodic log flush | — | — |

## 1.7 Headless and null-GPU operation

`--headless` runs without a window; `--null-gpu` (which requires `--headless`) also runs without a GPU device.

| Subsystem | Windowed | `--headless` | `--headless --null-gpu` |
|---|---|---|---|
| Window | `GlfwWindow` | `HeadlessWindow` (size from `--size`, default 1280×720) | same |
| Graphics device | swapchain on the window | Vulkan device without surface; offscreen RGBA8 "backbuffer" of the window size | **none** (`HasGraphicsDevice() == false`) |
| Renderer / `SceneRenderer` | renders | renders to offscreen targets | not created; layers skip rendering because `IsRenderingEnabled()` is false |
| Screenshots (`viewport.screenshot`, `Test.Screenshot`) | work | work (render an extra offscreen frame) | fail with `InvalidState` `Screenshots need a GPU (started with --null-gpu)` |
| ImGui **[E]** | `ImGuiLayer` + panels | **not created**: no ImGui context, no panels; all editor functionality is reachable through commands/RPC | same |
| Input | GLFW events + injection | injection only | injection only |
| Gamepads | GLFW | none (GLFW not initialised); injected virtual gamepads only | same |
| Audio | real device | `noDevice` engine. `AudioEngine::Update` pulls `round(dt × 48000)` frames per engine frame into a scratch buffer, so playback advances in simulated time; tests can read the mix ([08-Audio.md](08-Audio.md)) | same |
| Physics, scripting, scenes | normal | normal | normal |
| Assets | CPU data + GPU upload | same | CPU data only; GPU upload skipped (`Texture2D` and `Mesh` keep no GPU handles) |
| FileWatcher, RPC **[E]** | on | on | on |
| Frame-rate limit | 0 (VSync) | 60 Hz | 60 Hz |
| Message boxes | shown | never shown (stderr + log only) | never shown |

## 1.8 Engine name

**Decision (milestone M0, task M0.1):** the engine is named **Basalt** (Open Question Q1,
[17-OpenQuestions.md](17-OpenQuestions.md)). The mechanical rename of every placeholder token was
done once, in M0, before any code exists, and the spec now uses only the final tokens:

| Token | Meaning |
|---|---|
| `Basalt` | C++ namespace, core target, core folder (`Basalt/`), CMake project |
| `BS_` | macro and CMake-variable prefix |
| `bs_` | CMake function prefix (`bs_set_compiler_options`) |
| `bspch.h` | precompiled header |
| `BasaltEditor`, `BasaltEditorLib`, `BasaltRuntime`, `BasaltTests`, `BasaltEditorTests`, `BasaltShaders` | targets |
| `basaltctl` | agent CLI |
| `.bsproj` | project file extension |
| `.basalt/` | per-project editor state folder |
| `BPAK` | pak magic |
| `engine://` | VFS scheme for engine resources (generic, not renamed) |

## 1.9 Command-line interface

Parsing rules (forms, errors, exit codes) are in [03-CoreSystems.md §3.13](03-CoreSystems.md). These tables are the complete option sets: anything not listed is rejected.

### 1.9.1 `BasaltEditor`

| Option | Kind | Default | Meaning |
|---|---|---|---|
| `--project <file>` | ExistingFile, must end in `.bsproj` | none (shows the project launcher) | open this project |
| `--new-project <dir>` | NewPath (the directory must not exist, or must be empty) | — | create a project skeleton here and open it |
| `--name <Name>` | String, `^[A-Za-z][A-Za-z0-9 _-]{0,63}$` | — | project name for `--new-project` (required with it) |
| `--headless` | Flag | off | no window (§1.7) |
| `--null-gpu` | Flag | off | no GPU device; requires `--headless` |
| `--size <WxH>` | Size, each dimension 64–7680 | `1600x900` windowed, `1280x720` headless | window or offscreen size |
| `--rpc-port <n>` | Integer [1024, 65535], or the literal `auto` | `auto` (ephemeral port) | agent RPC port |
| `--no-rpc` | Flag | off | don't start the RPC server |
| `--run-tests` | Flag | off | run project tests ([09-Scripting.md §9.8](09-Scripting.md)), write a JUnit report, exit |
| `--test-filter <glob>` | String | `*` | test filter for `--run-tests`: a glob over test names (`*`, `?`) or `tag:<Tag>` ([09-Scripting.md §9.8.2](09-Scripting.md)) |
| `--test-report <file>` | NewPath | `<Project>/.basalt/test-results/junit.xml` | JUnit XML output path |
| `--coverage` | Flag | off | with `--run-tests`: fail the run if any `ScriptApiRegistry` entry was never called ([10-Editor.md §10.1.4](10-Editor.md)) |
| `--run-batch <file>` | ExistingFile (`.json`, `"Format": "Batch"`) | — | execute the batch's RPC requests in order, then exit ([10-Editor.md §10.1.4.2](10-Editor.md)) |
| `--batch-output <file>` | NewPath | stdout | where `--run-batch` writes its `BatchResult` JSON |
| `--export <dir>` | NewPath | — | export the project to this directory (including the smoke test), then exit |
| `--export-config <config>` | Choice `Dist Release` | `Dist` | runtime configuration packaged by `--export` |
| `--generate-script-docs <dir>` | NewPath | — | write `ScriptingAPI.md` and `engine.d.lua` from the `ScriptApiRegistry` into the directory, then exit; needs no project |
| `--generate-docs <dir>` | NewPath | — | write `AgentCommands.md` plus everything `--generate-script-docs` writes into the directory, then exit ([10-Editor.md §10.1.4](10-Editor.md)) |
| `--coverage-report <file>` | NewPath | none | with `--coverage`: write the coverage JSON of [13-Testing.md §13.6.1](13-Testing.md) to this path |
| `--benchmark <frames>` | Integer [1, 100000] | — | run the startup scene in deterministic play for this many frames after 120 warm-up frames, uncapped, write a `PerfReport`, then exit ([10-Editor.md §10.1.4](10-Editor.md)) |
| `--benchmark-report <file>` | NewPath | `<Project>/.basalt/perf.json` | where `--benchmark` writes its `PerfReport` |
| `--rpc-info-file <file>` | NewPath | none | also write the RPC connection info (`RpcInfo` JSON, [11-AgentControl.md §11.2.2](11-AgentControl.md)) to this path |
| `--log-level <level>` | Choice `trace info warn error` | `trace` (Debug), `info` (Release) | log level |
| `--log-file <file>` | NewPath | §3.2.4 | log file path |
| `--vk-validation` | Flag | on in Debug | force Vulkan validation layers on |
| `--renderdoc` | Flag | off | load the RenderDoc in-app API if installed (non-Dist) |
| `--gpu <index>` | Integer [0, 15] | automatic | physical device index (order of `vkEnumeratePhysicalDevices`) |
| `--help` | Flag | — | print usage, exit 0 |
| `--version` | Flag | — | print `BasaltEditor <version> (<config>, <platform>, commit <sha>)`, exit 0 |

**Cross-option rules** (each violation is a usage error, exit 2):
- `--project` and `--new-project` are mutually exclusive.
- `--name` requires `--new-project`, and `--new-project` requires `--name`.
- `--null-gpu` requires `--headless`.
- `--no-rpc` is mutually exclusive with `--rpc-port` and with `--rpc-info-file`.
- The **batch modes** `--run-tests`, `--run-batch`, `--export`, `--generate-script-docs`, `--generate-docs` and `--benchmark` are mutually exclusive.
- `--benchmark` requires `--project` and is incompatible with `--null-gpu`.
- `--coverage-report` requires `--coverage`; `--benchmark-report` requires `--benchmark`.
- `--generate-docs`, like `--generate-script-docs`, ignores the project options.
- `--run-tests` and `--export` require `--project` or `--new-project`.
- `--run-batch` may run without a project, because its requests can call `project.new` or `project.open`.
- `--generate-script-docs` ignores the project options and is normally run with `--headless --null-gpu`.
- `--test-filter`, `--test-report` and `--coverage` require `--run-tests`. `--batch-output` requires `--run-batch`. `--export-config` requires `--export`.

### 1.9.2 `BasaltRuntime` (the exported game)

| Option | Kind | Default | Available in Dist | Meaning |
|---|---|---|---|---|
| `--headless` | Flag | off | yes | no window |
| `--smoke-test <frames>` | Integer [1, 100000] | — | yes | run this many deterministic frames, then exit ([12-Export.md §12.2](12-Export.md)) |
| `--windowed` | Flag | from `game.json` | yes | force windowed |
| `--fullscreen` | Flag | from `game.json` | yes | force borderless fullscreen; exclusive with `--windowed` |
| `--size <WxH>` | Size | from `game.json` | yes | window size |
| `--gpu <index>` | Integer [0, 15] | automatic | yes | physical device index |
| `--log-file <file>` | NewPath | §3.2.4 | yes | log file path |
| `--log-level <level>` | Choice `trace info warn error` | `info` (Dist: `warn`) | yes | log level |
| `--game-dir <dir>` | ExistingDirectory | executable directory | yes | where `game.json` and the paks are |
| `--vk-validation` | Flag | on in Debug | Dist: only together with `--smoke-test` | Vulkan validation |
| `--null-gpu` | Flag | off | no | logic-only run; requires `--headless` |
| `--renderdoc` | Flag | off | no | RenderDoc in-app API |
| `--crash-test` | Flag | off | no (**Debug builds only**: the option is registered only when `BS_DEBUG` is defined, so Release and Dist reject it as an unknown option) | after initialization, deliberately dereferences a null pointer on the main thread, so the crash handler ([03-CoreSystems.md §3.3.2](03-CoreSystems.md)) writes its report and the process exits with the platform's crash status. Used by the M1.13 crash-handler check ([16-ImplementationPlan.md](16-ImplementationPlan.md)) |
| `--demo-scene` | Flag | off | no (**Debug builds only**, temporary: added in M5.7, removed in M15.3, [16-ImplementationPlan.md](16-ImplementationPlan.md)) | render a built-in demo scene instead of `game.json`; needs no paks. The scene is built from the built-in primitive meshes and the default lit material rather than glTF models: the glTF importer is editor-only (§2.3.2 of [02-RepoAndBuild.md](02-RepoAndBuild.md)), an exported runtime cannot link cgltf, and a model would first have to be cooked into a pak |
| `--help`, `--version` | Flag | — | yes | as for the editor |

The test executables `BasaltTests` and `BasaltEditorTests` have their own engine flags (`--gpu`, `--golden-mode`, `--update-goldens`, `--list-gpus`, `--death-test`, `--rpc-coverage-report`), specified in [13-Testing.md §13.1.2](13-Testing.md). They use the exit codes of §1.9.3.

**Windows Dist note:** the Dist runtime has no console. Before printing usage or errors it calls `AttachConsole(ATTACH_PARENT_PROCESS)`. If that fails (launched from Explorer), the text is shown in a message box.

### 1.9.3 Exit codes (both executables)

| Code | Meaning |
|---|---|
| 0 | success: normal quit; `--run-tests` all passed; `--run-batch` every request succeeded; `--export` succeeded; `--smoke-test` clean |
| 1 | the requested task failed: a test failed, a batch request returned an error, export failed, or the smoke test saw an Error/Critical log, a script error or a validation error |
| 2 | usage error (command line) |
| 3 | fatal startup error: no suitable Vulkan device, window creation failed, project or game data missing/corrupt, missing shader blobs |
| other | crash. The crash handler re-raises, so the code is the platform's (POSIX shells report 128 + signal, e.g. 134 for `SIGABRT`; Windows reports the exception code, e.g. `0xC0000005`) |
