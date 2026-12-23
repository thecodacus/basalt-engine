# 15 — AGENTS.md and Development Skills

Two audiences need guidance:
- **Engine developers:** humans and coding agents changing the engine source. They are served by `AGENTS.md` and the dev skills in `.claude/skills/`.
- **Game-building agents:** agents that drive the editor through `basaltctl` or MCP. They are served by `Docs/AgentGuide.md` and the `make-game` and `drive-editor` skills.

This chapter gives the **full text** to commit, in milestone M0 (task M0.7), with these files:
- `AGENTS.md`;
- `CLAUDE.md`;
- every `SKILL.md`.

Placeholders in angle brackets (`Basalt`) are replaced during the M0 rename ([01-Architecture.md §1.8](01-Architecture.md)). Skills that describe subsystems not built yet are committed in M0 with their full text and marked `status: planned` in their frontmatter. The milestone that builds the subsystem changes the marker to `status: active` once the steps work.

**Maintenance rule:** a PR that changes a workflow described in `AGENTS.md` or a skill updates that text in the same PR. The `code-review` skill checks this.

## 15.1 `CLAUDE.md`

```markdown
@AGENTS.md
```

## 15.2 `AGENTS.md` (full text)

````markdown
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
````

## 15.3 Skills (`.claude/skills/<name>/SKILL.md`)

Every skill has YAML frontmatter with:
- `name`;
- `description`, which says *when* to use it, because agents match on this;
- `status`: `planned` or `active`.

Long references go in sibling files inside the skill folder and are linked from the skill.

### 15.3.1 `build`

````markdown
---
name: build
description: Use when configuring, building, or fixing a broken build of the engine (CMake, dependencies, shaders, platform toolchains).
status: active
---

# Build the engine

1. Check prerequisites:
   - `cmake --version` must be at least 3.30;
   - `echo $VULKAN_SDK` (or `$env:VULKAN_SDK` in PowerShell) must be non-empty;
   - `dxc --version` must work.

   If any check fails, see "Fixes" below.
2. Configure with `cmake --preset <debug|release|dist|asan>`. The first run downloads the
   dependencies into `build/_deps` (pinned commits from `cmake/Dependencies.cmake`).
3. Build with `cmake --build --preset <preset>`. Shaders build first (target `BasaltShaders`).
4. Binaries are in `build/<preset>/bin/`.

## Fixes
- "Could NOT find Vulkan": install the LunarG SDK at the version in `Tools/ci/versions.env`;
  on macOS/Linux, `source <sdk>/setup-env.sh`.
- ShaderMake error `dxc: command not found`: add `$VULKAN_SDK/bin` to `PATH`.
- HLSL compile error: the message gives `file(line,col)`. Fix the shader. Never add `-Wno-*` to
  `Shaders.cfg`.
- Warning-as-error in first-party code: fix the code. Never lower the warning level.
- A dependency failed to download: retry once. If it fails again, check `cmake/Dependencies.cmake`
  for a typo in `GIT_TAG`. Never switch a pin to a branch name.
- Changing a dependency version: follow Docs/design/02-RepoAndBuild.md §2.3 (licence check,
  `Docs/ThirdParty.md` entry, full CI run). The `GIT_TAG` is always a full 40-character SHA with
  the release tag in a comment.
- Linux link errors mentioning X11/Wayland: install the packages from Docs/design/02-RepoAndBuild.md §2.4.

## Done when
`cmake --build --preset debug` and `--preset release` both finish with zero warnings.
````

### 15.3.2 `run-tests`

````markdown
---
name: run-tests
description: Use after any code change, when adding tests, or when a test or golden image fails.
status: active
---

# Run and write tests

## Run
1. Full run (required before committing): `Tools/run_all_tests.sh --preset debug`
   (`Tools/run_all_tests.ps1` on Windows). Every step must show PASS; SKIPPED is not acceptable
   for a commit.
2. Iterate quickly:
   - `ctest --preset debug -L Unit`;
   - a single test: `build/debug/bin/BasaltTests -tc="<exact test name>"`;
   - editor tests: `build/debug/bin/BasaltEditorTests -tc="<name>"`;
   - Lua feature tests: `build/debug/bin/BasaltEditor --headless --project Tests/Projects/FeatureTest/FeatureTest.bsproj --run-tests <filter>`.
3. On a machine without a GPU, install lavapipe (`sudo apt install mesa-vulkan-drivers`).

## Add a test
1. Find the system's table in Docs/design/13-Testing.md §13.3. If the behaviour you are adding is
   listed there, implement that exact test name. If it isn't, add a row to the table in the same PR.
2. Put it in `Tests/Basalt/<System>/<Class>Tests.cpp` (or `Tests/Editor/...`), in the suite the
   spec row names (`Unit`, `Gpu`, `Editor` or `Slow`).
3. Base it on the fixture from Docs/design/13-Testing.md §13.2 that matches the suite:
   `TestEnvironment` for `Unit`, `GpuTestContext` for `Gpu`, `HeadlessEditorFixture` for `Editor`.
4. If the test deliberately triggers an error log, declare it as expected first (§13.2.1).
5. Never sleep. Use `FakeClock` or frame stepping.

## A test fails
- Read the full output. `TestEnvironment` reports unexpected error logs by tag and message.
- Golden failure: open `build/<preset>/test-results/Goldens/<Name>.diff.png` and `.actual.png`.
  If the change is intended, regenerate with `Tools/update_goldens.sh` and show before/after in
  the PR. If not, fix the renderer.
- Coverage gate failure: the message lists the missing API entries, components or commands. Add
  calls to the FeatureTest Lua tests (`Tests/Projects/FeatureTest/Tests/*.test.lua`), fields to
  `AllFeatures.scene`, or RPC tests.
- Flaky test: tests must be deterministic. Find the source of nondeterminism (time, thread order,
  uninitialised data). Never add retries.
````

### 15.3.3 `add-component`

````markdown
---
name: add-component
description: Use when adding a new ECS component or adding/changing fields of an existing component.
status: active
---

# Add or change a component

Every step is required. The coverage gates fail the build if one is missing.

1. **Spec first.** Add or modify the row in Docs/design/05-ECS-Scene.md §5.2: every field with
   its type, unit, default, range and description.
2. **Struct.** Add it to `Basalt/Source/Basalt/Scene/Components.h`: PascalCase public fields with
   default member initialisers, and a unit comment on each field that has a unit.
3. **Reflection.** Describe the component and every field to the reflection system
   (Docs/design/03-CoreSystems.md §3.10), with the flags and the range and tooltip metadata from
   the spec table. Register it in the engine's component registration function, in
   `Basalt/Source/Basalt/Scene/ComponentRegistration.cpp`.
4. **Test values.** Give every serialized field a non-default test value in the registry's test values (Docs/design/03-CoreSystems.md §3.10).
5. **Runtime hooks.** If the component owns runtime state (physics body, sound, script instance),
   give its descriptor the added, removed and changed hooks, create the state at runtime start, and
   release it in the destroy flush (Docs/design/05-ECS-Scene.md §5.7).
6. **Render extraction.** If the component is visible, extend render-scene extraction
   (Docs/design/06-Renderer.md §6.4.4).
7. **Inspector.** The generic reflection inspector shows it automatically. Add a custom widget in
   `Editor/Source/Editor/Panels/ComponentEditors/` only if a field needs a special control.
8. **Lua.** Fields are bound automatically from reflection. If the component has behaviour
   (methods), follow the `add-script-api` skill.
9. **FeatureTest.** Add the component, with non-default values for every field, to an entity in
   `Tests/Projects/FeatureTest/Scenes/AllFeatures.scene`. Call every new method from
   `Components.test.lua` or a module test file.
10. **Tests.** The serialization round-trip test runs automatically. Add behaviour tests to the
    system's test file and list them in Docs/design/13-Testing.md §13.3.
11. **Docs.** Rebuild. `Docs/ScriptingAPI.md`, the LuaLS stubs and `Docs/AgentCommands.md` (the
    component schemas) regenerate. Commit them.
12. **Migration.** If you renamed or removed a serialized field, bump the scene format version
    and register a migration in `Basalt/Source/Basalt/Serialization/Migrations.cpp` with a test.

## Done when
`Tools/run_all_tests.sh` passes, including both coverage gates.
````

### 15.3.4 `add-script-api`

````markdown
---
name: add-script-api
description: Use when adding or changing Lua scripting API functions, methods, modules or callbacks.
status: active
---

# Add Lua API

1. **Spec first.** Add or modify the entry in Docs/design/09-Scripting.md §9.6: signature,
   parameter types and units (degrees, metres, seconds), defaults, valid ranges, return value,
   error behaviour and a usage example.
2. **Binding file.** One file per module: `Basalt/Source/Basalt/Scripting/Bindings/<Module>Bindings.cpp`.
   Its registration function is called from the script engine's binding registration
   (Docs/design/09-Scripting.md §9.5).
3. **Register through the registry.** Every function, method, field and callback is registered in
   the script API registry with its module, name, kind, signature and doc string. Never bind
   directly through sol2: unregistered functions escape the docs and the coverage gate.
4. **Error conventions:**
   - wrong argument types or a destroyed entity raise a Lua error with a message naming the
     function and the argument;
   - "not found" results return `nil`;
   - never return error codes as numbers.
5. **Angles** are degrees at the API boundary; convert to radians inside. Vectors are returned by
   value (copies).
6. **Main thread only.** Bindings never block and never start threads.
7. **Tests:**
   - call the function with valid and invalid arguments in the module's FeatureTest file
     `Tests/Projects/FeatureTest/Tests/<Module>.test.lua`;
   - add C++ tests for tricky semantics in `Tests/Basalt/Scripting/`.
8. Rebuild and commit the regenerated `Docs/ScriptingAPI.md` and the LuaLS stubs.

## Done when
The FeatureTest runner passes with `--coverage`.
````

### 15.3.5 `add-rpc-command`

````markdown
---
name: add-rpc-command
description: Use when adding or changing an editor JSON-RPC command (and therefore an basaltctl subcommand and MCP tool).
status: active
---

# Add an RPC command

1. **Spec first.** Add the command to Docs/design/11-AgentControl.md §11.4: method name
   (`namespace.verb`), params with types, defaults and ranges, the result, error codes, whether it
   mutates, and an example request/response.
2. **Handler.** One file per namespace: `Editor/Source/Editor/Rpc/Handlers/<Namespace>Handlers.cpp`.
   Register the command in the command registry with its method name, description, params schema,
   result schema, flags and handler (Docs/design/11-AgentControl.md §11.2.4).
3. **Schemas** are JSON Schema 2020-12 and reject unknown params (`additionalProperties` false).
4. **Mutations** go through an `EditorCommand` executed by the editor context, and the result
   includes `UndoIndex`. Never mutate the scene directly from a handler.
5. **Errors** use the codes in §11.3. Validation errors put field paths in `data.Errors`.
6. **Long work** (more than one frame) returns `{ JobID }` and runs as a job.
7. **Tests.** Add `Rpc: <method> succeeds` and `Rpc: <method> rejects invalid params` to
   `Tests/Editor/Rpc/<Namespace>CommandsTests.cpp`.
8. The `basaltctl` subcommand, MCP tool and `Docs/AgentCommands.md` are generated. Rebuild and
   commit `Docs/AgentCommands.md`.
9. If agents will commonly use the command, add it to `Docs/AgentGuide.md` and the `drive-editor` skill.

## Done when
`BasaltEditorTests` passes, including the RPC coverage gate.
````

### 15.3.6 `renderer-change`

````markdown
---
name: renderer-change
description: Use when changing render passes, shaders, materials, lighting, shadows, post-processing or GPU resource code.
status: active
---

# Change the renderer

1. Read Docs/design/06-Renderer.md, at least §6.1–6.6 and the section you are touching.
2. **Constraints (all platforms):**
   - no geometry or tessellation shaders, no bindless or descriptor indexing, no 64-bit atomics;
   - compute workgroups at most 1024 threads with at most 32 KB of groupshared memory;
   - Vulkan 1.3 core features only, unless the spec lists an optional feature with a fallback.
3. **Shaders:**
   - HLSL in `Basalt/Shaders/`, registered in `Shaders.cfg`;
   - follow the naming in Docs/design/14-CodeStyle.md §14.1.2;
   - keep permutations within the axes listed in §6.3, and justify any new axis in the spec.
4. **Binding model:**
   - set 0 per view, set 1 per material, push constants per draw;
   - register shifts come from the single CMake variable; never hard-code offsets.
5. **New pass:**
   - add it to the spec's pass table (§6.6.1) first, with its inputs, outputs and position;
   - screen-size targets belong to the frame resources (§6.14.2);
   - give it a GPU timer (§6.15).
6. **Hot reload while iterating:** `basaltctl call shaders.reload`.
7. **Tests:**
   - "every pass runs validation clean" must still pass;
   - add a golden for any visible change;
   - update existing goldens with `Tools/update_goldens.sh` and review every diff image.
8. **Performance:** check `basaltctl call stats.get` before and after on FeatureTest (Medium
   preset); a GPU-time increase of more than 5% needs a note in the PR.
````

### 15.3.7 `code-review`

````markdown
---
name: code-review
description: Use before every commit to review your own diff against the project's quality bar; also when asked to review someone else's change.
status: active
---

# Code review checklist

Run `git diff --staged` (or the PR diff) and check every item. Fix findings before committing.

## Correctness
- [ ] The change does what the spec says (Docs/design). Any divergence is reflected in the spec.
- [ ] Every new code path is covered by a test that would fail without the change.
- [ ] Error handling: external failures return `Result` errors with useful messages; asserts are
      used only for programmer errors; nothing asserts on user or agent input.
- [ ] Missing assets and invalid handles fall back gracefully (error asset plus one warning).
- [ ] No use of component references across frames or after adding components.

## Lifetime and threading
- [ ] Ownership is clear (`Scope` by default, `Ref` only for shared, raw pointers non-owning and
      commented).
- [ ] No ECS, Lua, ImGui or NVRHI command-list access off the main thread.
- [ ] Mutex-guarded members are commented; no detached threads.

## Engine rules
- [ ] `Basalt/` includes nothing from `Editor/` (`Tools/check_includes.py`).
- [ ] Editor mutations go through `EditorCommand`.
- [ ] New components, Lua API and RPC commands are registered through the registries and
      appear in FeatureTest and the RPC tests (coverage gates).
- [ ] Generated docs (`Docs/ScriptingAPI.md`, `Docs/AgentCommands.md`) are regenerated, not hand-edited.

## Style (Docs/design/14-CodeStyle.md)
- [ ] clang-format clean; clang-tidy clean on changed files.
- [ ] Naming, includes, casts, `[[nodiscard]]`, `explicit` and `override` are correct.
- [ ] Unit comments on public fields with units; every TODO has an issue number.

## Performance
- [ ] No heap allocation per entity per frame in hot paths (use the frame allocator).
- [ ] `BS_PROFILE_FUNCTION()` on per-frame functions.

## Hygiene
- [ ] No debug leftovers (commented-out code, temporary logs, `#if 0`).
- [ ] No files over 5 MB, and no `build/`, `Cache/` or `.basalt/` content.
- [ ] `AGENTS.md` and the skills are updated if a workflow changed.
- [ ] The commit message follows the format in `AGENTS.md` §4.

## Verify
- [ ] `Tools/run_all_tests.sh` passed after the last edit.
````

### 15.3.8 `drive-editor`

````markdown
---
name: drive-editor
description: Use for any task that needs a running editor: inspecting or editing scenes, assets and scripts, playing, taking screenshots, reading logs, running project tests, or exporting via basaltctl or MCP.
status: active
---

# Drive the editor

## Start and stop
- `basaltctl start --project <path/Game.bsproj> --headless` waits until the editor is ready.
  Omit `--headless` if a human wants to watch.
- New project: `basaltctl new <dir> --name <Name>`.
- Stop: `basaltctl stop` (add `--force` to discard unsaved changes; prefer `project.save` first).
- Endpoint discovery is automatic from the project folder (`.basalt/rpc.json`).

## Calling commands
- List commands: `basaltctl commands [namespace]` (includes JSON Schemas).
- Raw call: `basaltctl call <method> '<json params>'`, or `@file.json`.
- Generated form: `basaltctl entity create --Name Player --Components '{"Mesh":{"Mesh":"engine://Meshes/Cube"}}'`.
- Many related edits: use `batch` with `"Atomic": true` and `$ref` (e.g. `{"$ref": "0.ID"}`) to
  wire results together. It is one undo step.
- Long jobs (`asset.import`, `test.run`, `export.build`): `basaltctl` waits by default.

## References
- Entities: a UUID hex string, `{"Path": "Parent/Child"}`, or `{"Name": "Unique"}`.
- Assets: an assets-relative path (`"Prefabs/Block.prefab"`), a handle, or `engine://...` for built-ins.
- Field names are PascalCase; angles are degrees; distances metres; colours linear RGBA.

## Observation loop (use it after every meaningful change)
1. `basaltctl logs --level warn` and fix every warning and error you caused.
2. `basaltctl screenshot --camera Game --out shot.png`, then look at the image.
3. `basaltctl call scene.tree '{"Components": true}'` to confirm structure.
4. In play mode: `basaltctl call play.runFrames '{"Frames": 120}'`, then screenshot and logs again.
5. Read game state: `basaltctl call lua.eval '{"Code": "return Scene.FindByName(\"Board\"):GetScript().Score"}'`.

## Scripts
- Write with `basaltctl call script.write '{"Path": "Scripts/X.lua", "Source": "..."}'`. The result
  lists syntax errors with line numbers; fix them before playing.
- API reference: `basaltctl call script.apiReference '{"Module": "Physics"}'`.
- Remember: vector fields are copies; destroy is deferred; one script per entity.

## Undo
Every mutating result has `UndoIndex`. Use `editor.undoTo` to roll back.

## Done when
`log.poll` shows no errors you introduced, screenshots look right, and project tests pass.
````

### 15.3.9 `make-game`

````markdown
---
name: make-game
description: Use when asked to build a game (e.g. "make me a Tetris/platformer/shooter") with the engine, end to end, without human help.
status: active
---

# Build a game end to end

Read `Docs/AgentGuide.md` once (it has full payload examples) and keep the `drive-editor` skill at hand.

1. **Plan (write it down in your reply first).** Core loop, entities, prefabs, input actions,
   scenes, the UI text needed, sounds, and 3–5 testable behaviours.
2. **Project.** `basaltctl new <dir> --name <Name>` → headless editor with a default scene
   (camera, sun, sky).
3. **Settings.** `project.setSettings`: window title and size, input actions (use actions, not
   raw keys, so tests can inject them), physics layers if needed.
4. **Assets.** Use built-in meshes (`engine://Meshes/Cube|Sphere|Plane|Capsule|Cylinder|Cone|Quad`)
   where possible. Create materials with `asset.create {Type: "Material"}`. To import external
   files (HDRIs from polyhaven.com, sounds you generated as WAV), download them yourself, then call
   `asset.import`.
5. **Prefabs.** Build one entity per reusable object with `entity.create` (with components), then
   `prefab.create`, then delete the original if it isn't needed in the scene.
6. **Scene.** Use `entity.createMany` or `batch` to lay out the static scene. Set the camera
   (orthographic for 2D-style games), lights and `PostProcess`.
7. **Scripts.**
   - Load the API reference (`script.apiReference`) for the modules you need.
   - Write one script per controller entity (e.g. `Board.lua`, `Player.lua`) with `script.write`.
   - Fix all reported errors.
   - Patterns: a state machine in `self.state`; coroutines (`self:StartCoroutine` + `Wait`) for
     timers; `Scene.Instantiate` for spawning; `e:Destroy()` for removal; a `Text` component for
     score, updated from scripts; `Storage` for high scores.
8. **Play loop.** `play.start {Deterministic: true}` → `play.runFrames` → screenshot → logs → fix
   → `play.stop`. Repeat until it plays correctly. Use `input.action` to simulate the player.
9. **Tests.**
   - Write `Tests/<Behaviour>.test.lua` files using `Test.PressAction`, `Test.WaitUntil` and
     assertions on script state.
   - Expose test hooks on your scripts (e.g. `Board:DebugFillRow`).
   - Run `basaltctl test`; all must pass.
10. **Save and export.**
    - `project.save`;
    - `export.validate`, and fix everything it reports;
    - `basaltctl export`; the smoke test must pass.
11. **Report** to the user: what was built, how to play (controls), the test results, and the
    exported executable path.

## Rules
- Never leave errors in `log.poll`.
- Never claim a feature works without a screenshot or a passing test showing it.
- Keep the game's scripts readable: PascalCase classes, camelCase locals, comments on non-obvious rules.
````

### 15.3.10 `export-game`

````markdown
---
name: export-game
description: Use when packaging a game project into a distributable build or when an export or smoke test fails.
status: active
---

# Export a game

1. `basaltctl call project.save`.
2. `basaltctl call export.validate`. Fix every error; review the warnings:
   - missing assets → re-import, or fix the reference;
   - script syntax errors → `script.write` the fix;
   - a startup scene missing from `BuildScenes` → `project.setSettings`.
3. `basaltctl export [--out <dir>]` runs the job, including the 300-frame smoke test. Output:
   - Windows: `Build/Windows/<Game>/<Game>.exe`;
   - macOS: `Build/macOS/<Game>.app`;
   - Linux: `Build/Linux/<Game>/<Game>.sh`.
4. If the smoke test fails, read the log tail in the job result:
   - `Error` logs from scripts → fix the script; the game must run 300 frames without errors;
   - "asset not in pak" → the asset is only referenced dynamically by a non-literal path. Add it to
     `ProjectSettings.AlwaysInclude`, or use a literal path in `Assets.Get`;
   - Vulkan validation errors → an engine bug: report it with the log.
5. Export targets the host platform only. Mention that to the user if they asked for another OS.
````

### 15.3.11 `debug-gpu`

````markdown
---
name: debug-gpu
description: Use when rendering is wrong (artifacts, black screen, wrong colours), a GPU test or golden fails, or a Vulkan validation error appears.
status: active
---

# Debug GPU problems

1. **Validation first.** Run the failing case in Debug (validation is always on). Read the first
   `[Vulkan]` error in the log; it usually names the exact object and rule. Fix it before
   anything else.
2. **Isolate with debug views.** `basaltctl call viewport.setDebugView '{"View": "<Lit|Normals|AmbientOcclusion|ShadowCascades|Overdraw|Wireframe>"}'`
   and take screenshots.
3. **Compare with goldens.** Run the closest golden test; open the `.diff.png` to see where pixels differ.
4. **Capture a frame.** Start with `--renderdoc` and press F12 (or `basaltctl call viewport.captureRenderDoc`).
   Open the capture in RenderDoc and inspect pass inputs and outputs in pass-list order (§6.6).
5. **Common causes:**
   - wrong colour space (sRGB vs linear texture import setting);
   - reversed-Z mistakes (depth compare must be GREATER, clear depth 0);
   - NVRHI tracks barriers itself; look instead at resource states around manual copies
     (Docs/design/06-Renderer.md §6.2);
   - binding-offset mismatch: register shifts must come from the shared CMake variable;
   - MoltenVK-only issues: check the portability subset features in the device creation log.
6. **Fix and protect.** Fix the cause, add a test or golden that would have caught it, and run
   `Tools/run_all_tests.sh`.
````

## 15.4 `Docs/AgentGuide.md` (for game-building agents)

**Generated parts** (by `BasaltEditor --generate-docs <dir>` and `--generate-script-docs <dir>`; the `GenerateScriptDocs` build target runs the latter and CI compares the result with the committed file, and the editor test suite compares both):
- `Docs/AgentCommands.md`: every RPC command with its description, params schema, result schema and an example;
- `Docs/ScriptingAPI.md`: every `ScriptApiRegistry` entry grouped by module, with signature, doc and example.

**Hand-written parts**, in this order (they are written for game-building agents, so they contain JSON payloads and Lua game code, not engine code):
1. Quick start: start the editor, create a project, take the first screenshot.
2. Conventions: references, units, coordinate system (right-handed, +Y up, −Z forward, metres, degrees).
3. The observation loop.
4. The Tetris walkthrough with full JSON payloads for every step of [11-AgentControl.md §11.8](11-AgentControl.md).
5. Recipes, each with complete payloads and script code:
   - top-down shooter controls (actions + `CharacterController`);
   - a physics puzzle (rigid bodies + triggers);
   - a score and menu UI (`Text` + `UI.DrawRect` + mouse hit test);
   - scene switching (`Scene.Load` + `Game` table);
   - high scores (`Storage`).
6. Pitfalls:
   - vector copy semantics;
   - deferred destroy;
   - one script per entity;
   - deterministic mode in tests;
   - assets referenced only by non-literal paths need `AlwaysInclude`;
   - import downloaded files with `asset.import`, never by copying into `Assets/` without `asset.refresh`.

`basaltctl mcp` exposes `Docs/AgentGuide.md`, `Docs/AgentCommands.md` and `Docs/ScriptingAPI.md` as MCP resources (`engine://docs/agent-guide`, `engine://docs/commands`, `engine://docs/scripting-api`).

**NOTE (implementation, M16.5).** `Docs/AgentGuide.md` exists: quick start, conventions, the observation loop, the five recipes, testing and shipping, and the pitfalls, each with the payloads and Lua the sections above ask for. The Tetris walkthrough is the one part not copied into it -- there is no `Tests/Projects/Samples/Tetris` until M17.1, and a walkthrough of a game that does not exist would be the one page an agent could not check -- so §9 of the guide sends the reader to [§11.8](11-AgentControl.md) instead, and the walkthrough moves into the guide when the sample lands.

The guide is staged beside the editor's resources (`bin/Resources/Editor/Docs/`, 02-RepoAndBuild.md §2.2.6) and served by `engine.docs` (§11.4.1), so all three MCP resources are answered by the editor that is running rather than by files beside the project: `basaltctl mcp` calls `engine.docs` and wraps the markdown in the MCP content part. It reads the two generated documents the same way, which is why a stale `Docs/` checkout cannot make an agent read a stale reference.
