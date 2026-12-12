# AGENTS.md — Basalt development guide

Basalt is a C++20 3D game engine for Windows, macOS and Ubuntu 24+.
It renders with NVRHI on Vulkan, simulates physics with Jolt, plays audio with miniaudio and runs
Lua 5.4 game scripts. Games are authored in a standalone editor (BasaltEditor) that AI agents can
drive completely through JSON-RPC (`basaltctl` CLI or `basaltctl mcp`). Exported games run on
BasaltRuntime, which contains no editor code.

The design specification is the source of truth: `DESIGN.md` (index) and `Docs/design/*.md`.
Read the chapter for the subsystem you are changing before you change it.

## 1. Golden rules

1. **The spec is the contract.** If your change contradicts `Docs/design/`, update the spec in the
   same PR and say so in the PR description. Never silently diverge.
2. **Never break the core/editor boundary.** Code under `Basalt/` must not include anything from
   `Editor/`. The editor extends the engine only through its public extension points.
   `python3 Tools/check_includes.py` enforces this.
3. **Every behaviour change has tests.** New components, Lua API functions and RPC commands must
   satisfy the coverage gates (Docs/design/13-Testing.md §13.6). A change without tests is not done.
4. **Follow the code style** (Docs/design/14-CodeStyle.md). Run clang-format. Do not hand-format.
5. **Don't silence problems.** Never disable a warning, a validation-layer message, a test or a
   coverage gate to get green. Fix the cause. Vulkan validation errors are always bugs.
6. **No new third-party dependency** without the checklist in Docs/design/02-RepoAndBuild.md §2.3.
7. **Don't look outside this repository for reference code.** Public documentation (library docs,
   papers) is fine.
8. **Mutations in the editor go through `EditorCommand`.** UI and RPC alike, so everything is undoable.
9. **Ask only when blocked.** If the spec and this file don't answer a question, choose the
   option most consistent with the spec, record it in the PR description, and continue.

## 2. Build

Prerequisites:
- CMake ≥ 3.30 (Ubuntu: `pip install cmake==3.31.6`) and Ninja.
- The LunarG Vulkan SDK, at the version in `Tools/ci/versions.env`. It provides DXC, the
  validation layers and, on macOS, MoltenVK.
- Windows: Visual Studio 2022 17.10+. macOS: Xcode 15+. Ubuntu 24.04: GCC 13 or Clang 18, plus
  the packages listed in Docs/design/02-RepoAndBuild.md §2.4.

Commands:

    cmake --preset debug          # or: release, dist, asan
    cmake --build --preset debug

Binaries land in `build/<preset>/bin/`. The first configure downloads all dependencies into
`build/_deps`; after that, add `-DFETCHCONTENT_FULLY_DISCONNECTED=ON` to work offline.

Common failures:
- "Could NOT find Vulkan": install the SDK and make sure `VULKAN_SDK` is set in your shell.
- "dxc not found" while building `BasaltShaders`: the SDK's `bin` directory is not on `PATH`.
- CMake version error: you have the distro CMake (3.28). Install 3.31.6 with pip.

## 3. Test

    Tools/run_all_tests.sh            # macOS/Linux, full run (what you must run before committing)
    Tools/run_all_tests.ps1           # Windows
    ctest --preset debug -L Unit      # fast CPU-only tests
    build/debug/bin/BasaltTests -tc="Scene: reparent keeps world transform"   # a single test

- GPU tests need a Vulkan device. On a machine without a GPU, install Mesa lavapipe
  (`mesa-vulkan-drivers` on Ubuntu).
- Golden images are generated only with `Tools/update_goldens.sh` (it uses the CI container).
  Every changed golden must be shown in the PR description with before and after images.
- Test names are normative: see Docs/design/13-Testing.md §13.3. Don't rename listed tests.

## 4. Before every commit (mandatory)

1. `clang-format` all touched C++ files (CI fails otherwise).
2. Build `debug` and `release` with warnings as errors (the presets do this).
3. `Tools/run_all_tests.sh` (or `.ps1`) passes with no skipped steps, on a machine with a Vulkan
   device.
4. Run the `code-review` skill's checklist against your diff and fix every finding.
5. Commit message: imperative subject of at most 72 characters, no trailing period; a blank line;
   a body explaining why. Never mention tools or assistants in commit messages.
6. Never commit `build/`, `Cache/`, `.basalt/`, generated docs edited by hand, or files over 5 MB.

## 5. Repository map

| Path | What lives there |
|---|---|
| `Basalt/Source/Basalt/` | The static core library: Core, Platform, FileSystem, Reflection, Serialization, Asset, Scene, Renderer, Physics, Audio, Scripting, Project |
| `Basalt/Shaders/` | HLSL sources and `Shaders.cfg` (ShaderMake) |
| `Basalt/Resources/` | Built-in engine assets (fonts, primitive meshes, default HDRI, icons) |
| `Editor/Source/Editor/` | Editor library: panels, ImGui backend, commands/undo, RPC server, asset pipeline (importers, cooker), gizmos, export |
| `Runtime/Source/` | The game runtime executable |
| `Tools/basaltctl/` | Agent CLI and MCP server |
| `Tools/` | Scripts: run_all_tests, update_goldens, check_includes, ci/ |
| `Tests/Basalt/`, `Tests/Editor/` | doctest suites |
| `Tests/Projects/FeatureTest/` | The every-feature project and its Lua tests |
| `Tests/Projects/Samples/` | Sample games used as integration tests |
| `Tests/Goldens/` | Reference images |
| `Docs/` | Generated references (ScriptingAPI.md, AgentCommands.md) and AgentGuide.md |
| `Docs/design/` | The design specification |
| `.claude/skills/` | Task skills (see below) |

## 6. Subsystem cheat-sheets

**Core** — `Application` owns everything; layers update in stack order. Only the main thread
touches the ECS, Lua, ImGui and NVRHI command lists. Cross-thread work goes through
`Application::SubmitToMainThread`. Use `Result<T>` for failures from outside; use asserts only
for programmer errors.

**Assets** — Everything persistent references assets by `AssetHandle` (UUID). Every source file
has a `.meta` sidecar; move the two together. Engine code reads files only through the VFS
(`assets://`, `engine://`, `user://`), which is why the same code works from a `.pak`. A missing
asset resolves to an error asset plus one warning, and never crashes.

**Scene/ECS** — Use `Entity`/`Scene`, never `entt::` outside `Scene/`. Component references are
invalid once any component is added anywhere: re-fetch them, never store them. Destroy is
deferred to the end of the frame. Reference entities by UUID across frames. All components are
reflected; reflection drives serialization, the inspector, Lua, RPC and the coverage tests.

**Renderer** — The renderer never reads the ECS; it consumes a `RenderScene` built by
`Scene::BuildRenderScene`. The pass list is fixed (Docs/design/06-Renderer.md §6.6). Respect the
MoltenVK constraints: no geometry/tessellation shaders, no bindless, no 64-bit atomics. Any
validation error fails tests.

**Physics** — Jolt runs only inside the fixed-step loop. Writing a dynamic body's transform
teleports it. Contacts are queued on worker threads and dispatched on the main thread after the
step.

**Audio** — miniaudio. Tests use the null backend and pull PCM to assert loudness.

**Scripting** — One script class per entity; instances are tables whose `__index` is the class.
Lua vector fields are copies: `t = e.Transform.Translation; t.x = 1; e.Transform.Translation = t`.
Every bound function goes through `ScriptApiRegistry` (docs + coverage). Errors fault the
instance and never crash the game.

**Editor** — Every mutation is an `EditorCommand` on the `UndoStack`. Play mode runs on a copy
of the scene, and stopping restores the edit scene exactly.

**RPC** — Commands are registered with JSON Schemas in `CommandRegistry`. The `basaltctl`
subcommands, MCP tools and `Docs/AgentCommands.md` are generated from them. The handler runs on
the main thread between frames.

**Export** — Validate → collect → cook → pak → platform layout → smoke test. The Dist runtime must
contain no editor symbols (CI checks this).

## 7. How-to skills

| Task | Skill |
|---|---|
| Build or fix the build | `build` |
| Run or add tests | `run-tests` |
| Add or change a component | `add-component` |
| Add Lua API | `add-script-api` |
| Add an RPC command | `add-rpc-command` |
| Change rendering or shaders | `renderer-change` |
| Review before commit | `code-review` |
| Use a running editor | `drive-editor` |
| Build a game with the engine | `make-game` |
| Export a game | `export-game` |
| Debug GPU problems | `debug-gpu` |

## 8. Debugging

- **Logs:** console, plus `Logs/<exe>.log` next to the working directory (editor) or under `user://Logs/`
  (runtime). In a running editor: `basaltctl logs --level warn`.
- **Vulkan validation:** always on in Debug. Pass `--vk-validation` to enable it in Release.
- **RenderDoc:** start the editor or runtime with `--renderdoc` (loads the RenderDoc API if
  installed). Captures are triggered with F12 or `basaltctl call viewport.captureRenderDoc`.
- **Profiling:** configure with `-DBS_ENABLE_PROFILING=ON` and connect the Tracy profiler.
- **Memory errors:** use the `asan` preset on Linux/macOS.
- **Crashes:** `Logs/crash-<timestamp>.txt` contains the stack trace.

## 9. Driving the editor yourself

To check an engine change in a real editor:

    basaltctl start --project Tests/Projects/FeatureTest/FeatureTest.bsproj --headless
    basaltctl screenshot --camera Game --out /tmp/shot.png     # then look at the image
    basaltctl logs --level warn
    basaltctl test Physics                                     # runs Physics.test.lua
    basaltctl stop --force

See the `drive-editor` skill for the full command reference and conventions.
