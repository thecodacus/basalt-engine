# 16 — Phased Implementation Plan

## 16.1 Principles

- **Green CI at every milestone.** Each milestone ends with green CI on all three OSes and every acceptance criterion demonstrated. A milestone is done only when all of its tasks are done.
- **Risky platform work first.** NVRHI on MoltenVK is proven in M2.
- **The agent interface lands early** (M10), so every later feature ships with its RPC commands and agent-driven tests the day it lands.
- **Coverage gates from M11 on.** Every milestone from M11 extends the FeatureTest project and keeps the coverage gates green.
- **Small tasks.** Each task is sized at 0.5–3 days for one engineer. A task is done when:
  1. its deliverable is merged;
  2. its acceptance criteria are demonstrated (in the PR description, with screenshots or logs where relevant);
  3. the listed tests exist with exactly the names in [13-Testing.md §13.3](13-Testing.md) and pass in CI.
- **Manual checks are written down.** Where a task lists a manual check, the PR records who ran it, on which OS, and the result.
- **Done also means documented.** Tasks that change workflows also update `AGENTS.md` and the skills ([15-AgentsAndSkills.md](15-AgentsAndSkills.md)), and every task keeps `Docs/design/` accurate.

## 16.2 Milestone dependencies

The main line is M0 → M1 → … → M17 in order. The table gives the exact dependencies and what may overlap.

| Milestone | Depends on | May start in parallel with |
|---|---|---|
| M0 Foundations | — | — |
| M1 Core | M0 | — |
| M2 Vulkan/NVRHI bring-up | M1 | — |
| M3 ECS and scene | M1 | M2 |
| M4 Asset system | M3 | M2 (M4.1–M4.4 only) |
| M5 Forward+ PBR | M2, M4 | — |
| M6 IBL | M5 | M7 |
| M7 Shadows | M5 | M6 |
| M8 Post-processing | M5 | M6, M7 |
| M9 Editor | M4, M5 (M6–M8 merge into it as they land) | M6–M8 |
| M10 Agent control | M9 | — |
| M11 Scripting | M10 | — |
| M12 Physics | M11 | M13 |
| M13 Audio | M11 | M12 |
| M14 Prefabs and UI | M11 | M12, M13 |
| M15 Export | M12, M13, M14 | — |
| M16 Hardening | M15 | — |
| M17 Agent acceptance | M16 | — |

Relative sizes (one engineer): S ≈ up to 1 week, M ≈ 1–2 weeks, L ≈ 3–4 weeks.

## 16.3 Milestones and tasks

### M0 — Repository foundations (S)

**Goal:** an empty but complete project skeleton that builds and runs CI on all three OSes.

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M0.1 | **Engine name applied.** The name is **Basalt** (Open Question Q1). Replace every placeholder token from [01-Architecture.md §1.8](01-Architecture.md) in `Docs/design/` and `DESIGN.md`. | A case-sensitive grep over the spec for every pre-rename placeholder token of §1.8's old table finds none; only the new name's tokens remain. **Done 2026-12-12.** | — (documentation) |
| M0.2 | **Style re-check.** Read Hazel's official naming guide page; record every difference from [14-CodeStyle.md](14-CodeStyle.md) and adopt it there. | The PR lists each checked rule as "same" or "changed". [14-CodeStyle.md](14-CodeStyle.md) and the source note are updated. | — |
| M0.3 | **Repository skeleton.** Directories per [02-RepoAndBuild.md §2.1](02-RepoAndBuild.md); `.gitignore`, `.gitattributes`, `.editorconfig`, `.clang-format` and `.clang-tidy` with the exact contents of [14-CodeStyle.md §14.6](14-CodeStyle.md); `LICENSE` (MIT, per Q15); `README.md` (build quick start). | Every directory listed in §2.1 exists (empty folders hold a `.gitkeep`); `clang-format --dump-config` loads the file without errors. | — |
| M0.4 | **CMake skeleton.** Top-level `CMakeLists.txt`, `CMakePresets.json` (every preset of [02-RepoAndBuild.md §2.2.4](02-RepoAndBuild.md); CI uses only those, see [13-Testing.md §13.8.2](13-Testing.md)), `cmake/CompilerOptions.cmake`, `cmake/Platform.cmake`. Empty targets `Basalt`, `BasaltEditorLib`, `BasaltEditor`, `BasaltRuntime`, `basaltctl`, `BasaltTests`, `BasaltEditorTests`, each with one placeholder source file. | `cmake --preset debug && cmake --build --preset debug` succeeds on Windows, macOS and Ubuntu with zero warnings. | — |
| M0.5 | **Dependencies.** `cmake/Dependencies.cmake` fetches every library in [02-RepoAndBuild.md §2.3](02-RepoAndBuild.md), pinned by full commit SHA; single-file libraries vendored in `ThirdParty/` with `VERSION` and `LICENSE`; `Docs/ThirdParty.md` lists every dependency with its licence. | `Basalt` links every dependency on all three OSes; the offline rebuild (`-DFETCHCONTENT_FULLY_DISCONNECTED=ON`) works. | `Build: every dependency links` |
| M0.6 | **Test harness.** `cmake/Testing.cmake`; doctest vendored; `Tests/Basalt/TestMain.cpp` and `Tests/Editor/TestMain.cpp` with the flags of [13-Testing.md §13.1.2](13-Testing.md); `doctest_discover_tests` with labels. | `ctest --preset debug -L Unit` runs and passes. | `Build: every dependency links` |
| M0.7 | **Agent docs.** `AGENTS.md`, `CLAUDE.md` and all skills from [15-AgentsAndSkills.md](15-AgentsAndSkills.md), with their full text and status markers. | The files exist with the specified content; the skills' frontmatter parses. | — |
| M0.8 | **CI.** `Tools/ci/Dockerfile`, `IMAGE_VERSION`, `versions.env`, `vulkan-sdk.sha256`, `install_vulkan_sdk.{sh,ps1}`, `Tools/check_dist_symbols.py` (passes on an empty map); workflows `ci-image.yml` and `ci.yml` as in [13-Testing.md §13.8](13-Testing.md). Steps whose binaries don't exist yet are guarded with `if: hashFiles('Tests/Projects/FeatureTest/FeatureTest.bsproj') != ''`. | Every `ci.yml` job is green on a PR. Branch protection is configured per §13.8.4. | `Build: every dependency links` |
| M0.9 | **Scripts.** `Tools/run_all_tests.{sh,ps1}` and `Tools/check_includes.py` per [13-Testing.md §13.7.1](13-Testing.md). | `Tools/run_all_tests.sh` prints the summary table and exits 0. A deliberate `#include "Editor/..."` in `Basalt/` makes `check_includes.py` fail. | — |

### M1 — Core (M)

**Goal:** every core system of [03-CoreSystems.md](03-CoreSystems.md), with tests.

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M1.1 | **Base and asserts.** `Core/Base.h` (`Scope`, `Ref`, `WeakRef`, `BIT`, `BS_DEFINE_ENUM_FLAG_OPERATORS`, platform and config macros); `Core/Assert.h` (`BS_CORE_ASSERT`, `BS_CORE_VERIFY`, `BS_CORE_ASSERT_NOT_REACHED`, `BS_DEBUGBREAK`). | Asserts compile out in Dist; `VERIFY` stays in Dist. | `Log: verify aborts in subprocess` |
| M1.2 | **Logging.** `Core/Log.h/.cpp`: Core and Script loggers, tagged macros, all four sinks, `LogRecord`. | Records reach console, file, ring buffer and error counter. | `Log: ring buffer sequence and cursor`, `Log: error counter counts per tag`, `Log: tagged macros set tag` |
| M1.3 | **Test fixtures.** `TestEnvironment` (with its failed-assertion listener), `FakeClock` and the test utilities ([13-Testing.md §13.2](13-Testing.md)). | An unexpected error log fails a test; `ExpectLogError` counts are enforced. | `Testing: expected log errors are enforced` |
| M1.4 | **UUID and Result.** `Core/UUID.h`, `Core/Result.h`, `ErrorCode` enum. | — | `Core: UUID generates unique values`, `Core: UUID hex round-trip`, `Core: Result carries value or error` |
| M1.5 | **Application model.** Events (all types in §3.5), `EventDispatcher`, `Layer`, `LayerStack`, `Application` loop with the main-thread queue. | — | `Core: event dispatch stops at handled`, `Core: layer stack attach and detach order`, `Core: main thread queue preserves submission order` |
| M1.6 | **Windows.** `Window` interface, `GlfwWindow`, `HeadlessWindow`. `BasaltRuntime --size 800x600` opens an empty window. | Manual check on each OS: the window opens, resizes and closes cleanly; content scale is reported on a high-DPI display. | — |
| M1.7 | **Input.** `InputState`, `InputCollector`, `Input::Inject`, input actions. | — | `Core: input pressed and released edges`, `Core: injected input equals real input`, `Core: input actions map keys buttons and axes` |
| M1.8 | **Time.** `Timestep`, `Timer`, `IClock`, `SteadyClock`, `TimeState`, deterministic mode. | — | `Core: timestep clamps and scales` |
| M1.9 | **Threads and allocator.** `ThreadPool`, `LinearAllocator`. | — | `Core: thread pool runs all tasks`, `Core: thread pool captures task exceptions`, `Core: linear allocator reset and growth` |
| M1.10 | **File system.** `FileSystem` (atomic writes) and `VirtualFileSystem` (mounts and path validation). | — | `FileSystem: atomic write replaces file`, `FileSystem: interrupted write keeps old file`, `FileSystem: vfs resolves mount points`, `FileSystem: vfs rejects escaping paths` |
| M1.11 | **Pak archive.** `PakArchive` reader and `PakWriter` (the writer lives in `Basalt` so tests can use it; the exporter uses it later). | — | `FileSystem: pak round-trip`, `FileSystem: pak detects corruption`, `FileSystem: pak output is deterministic` |
| M1.12 | **File watcher.** `FileWatcher` (polling, debounce, ignores). | — | `FileSystem: watcher debounces changes` |
| M1.13 | **Crash handler.** Writes `Logs/crash-<timestamp>.txt` with a stack trace. | Manual check: a forced null dereference in a Debug build (`BasaltRuntime --crash-test`) writes the file on each OS. | — |
| M1.14 | **Reflection and serialization core.** `FieldType`, `FieldFlags`, `ComponentDescriptor`, `ComponentRegistry` (no components yet; tests register a test component), JSON helpers, `BinaryStream`, migration framework. | — | `Reflection: every field type round-trips through JSON`, `Reflection: field set validates types`, `Reflection: field set clamps to range`, `Reflection: enum fields accept names only`, `Serialization: binary stream round-trip` |

### M2 — Vulkan/NVRHI bring-up (M)

**Goal:** a validated device, swapchain and shader pipeline on all three OSes, plus the GPU test harness. **This milestone ends with the NVRHI-on-MoltenVK go/no-go decision** ([17-OpenQuestions.md](17-OpenQuestions.md) R1).

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M2.1 | **Device.** `GraphicsDevice`: instance, physical device choice, logical device, NVRHI device and validation layer, debug messenger → `Vulkan` log tag. | Device creation fails with a readable list of missing features when a required one is absent. | `Renderer: headless device creation` |
| M2.2 | **Swapchain.** Swapchain, VSync modes, 2 frames in flight, resize and out-of-date handling. | Automated: repeated resize with frames presented across each change produces no validation errors or crashes (Gpu suite, under Xvfb). Manual on Windows and Linux: resizing for 30 s under a real window manager produces no validation errors or crashes. | `Renderer: windowed swapchain survives repeated resize` |
| M2.3 | **macOS.** Portability enumeration and the portability-subset path; MoltenVK runs. | Manual check on Apple Silicon: clear colour + triangle in a window, validation clean. **Go/no-go recorded in the PR.** | `Renderer: headless device creation` (on the macOS job when a device is present) |
| M2.4 | **Shaders.** ShaderMake integration (`cmake/Shaders.cmake`, `Shaders.cfg`), the single binding-offset CMake variable shared by ShaderMake flags and `VulkanBindingOffsets`, `ShaderLibrary`. | Changing a shader rebuilds only that shader. | `ShaderLibrary: every Shaders.cfg entry resolves`, `ShaderInterop: layouts` |
| M2.5 | **Projections and winding.** `Math::PerspectiveReversedZ` and `Math::OrthographicReversedZ`; a triangle and a textured quad drawn in a GPU test. | — | `Math: reversed-Z projections`, `Renderer: clip-space orientation and winding` |
| M2.6 | **Golden harness.** Headless capture, PNG writer (stb_image_write), `ImageCompare`, `GpuTestContext`, `--update-goldens`, `manifest.json`. | Deliberately changing the clear colour fails the golden with a diff image in `test-results`. | `Testing: image compare thresholds` |
| M2.7 | **CI GPU job.** Gpu tests run on lavapipe in the `linux-gcc` job. | CI green, Gpu label executed. | all of the above |

### M3 — ECS and scene (M)

**Goal:** the complete data model of [05-ECS-Scene.md](05-ECS-Scene.md), serialized and tested. Runtime behaviour of physics, audio and scripts arrives later; their components exist here as data.

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M3.1 | **Scene and entities.** `Scene`, `Entity`, the UUID map, `FindEntityByUUID/Name`, `FindEntitiesByTag`. | — | `Scene: create entity has required components`, `Scene: find by uuid name and tag` |
| M3.2 | **Components.** All component structs of §5.2 with reflection, `RegisterEngineComponents()`, `GetTestValues()`. | — | `Reflection: every component is registered`, `Reflection: test values change every field` |
| M3.3 | **Hierarchy.** `SetParent`, cycle rejection, `TransformSystem`. | — | `Scene: reparent keeps world transform`, `Scene: reparent rejects cycles`, `Scene: transform propagation` |
| M3.4 | **Destroy semantics.** Immediate in edit mode; deferred queue and flush in runtime. | — | `Scene: deferred destroy invalidates entity immediately`, `Scene: destroy removes descendants`, `Scene: destroy twice is a no-op` |
| M3.5 | **Copy and duplicate.** `Scene::Copy`, `DuplicateEntity` with `EntityRef` remapping. | — | `Scene: copy is deep and equal`, `Scene: duplicate remaps internal entity refs` |
| M3.6 | **Scene serializer.** Defaults omitted, unknown fields preserved, migrations, error handling. | — | `Serialization: every component round-trips`, `Serialization: default fields are omitted`, `Serialization: unknown fields are preserved`, `Serialization: migrations run in order`, `Serialization: malformed json returns error` |
| M3.7 | **Fuzz corpus.** `Tools/generate_fuzz_corpus.py` and the committed corpus. | Runs clean under ASan in CI. | `Serialization: fuzz corpus never crashes` |
| M3.8 | **Runtime update skeleton.** `OnRuntimeStart/Stop` and `OnUpdateRuntime` with the ordered stages of §5.8, with empty stage bodies for scripts, physics and audio (filled in by M11–M13). | Stage order is asserted by an internal C++ hook test that records stage names. | `Scene: inactive entities receive no updates` (C++ stage-hook variant; the script variant is added in M11) |

### M4 — Asset system (M)

**Goal:** handles, `.meta` files, both managers, cache, importers and hot reload ([04-AssetSystem.md](04-AssetSystem.md)).

From M4.3 on, the `[Editor]` asset tests need `HeadlessEditorFixture`. M4.3 introduces a minimal headless `EditorApplication`: no UI and no RPC, just project open and the asset manager. M9 extends it into the full editor, and M10 adds RPC. Until M10, these tests call `EditorAssetManager` methods directly (e.g. `Refresh()`, the function behind `asset.refresh`).

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M4.1 | **Asset core.** `AssetHandle`, `AssetType`, `AssetMetadata`, `AssetManagerBase`, error assets, `BuiltinAssets.h` with the CPU-side generation of primitive meshes. | — | `Asset: missing handle resolves to error asset`, `Asset: type mismatch returns null`, `Asset: builtin handles are fixed` |
| M4.2 | **Runtime manager.** `RuntimeAssetManager` over paks. | — | `Asset: runtime manager loads from pak` |
| M4.3 | **Editor manager.** Minimal headless `EditorApplication` + `HeadlessEditorFixture` (without RPC); `EditorAssetManager` scan, `.meta` create and read, rename tracking, orphan detection, `Refresh()`. | — | `Asset: meta file created for new source`, `Asset: handle survives rename`, `Asset: orphaned meta is reported` |
| M4.4 | **Derived-data cache.** Cache keys, atomic writes, corruption handling. | — | `Asset: derived data cache hit miss and corruption` |
| M4.5 | **Texture importer.** RGBA8/RGBA16F, linear-space mips, GPU upload. | — | `Asset: texture mips are correct` |
| M4.6 | **glTF importer.** Meshes, materials, textures, prefab hierarchy; mikktspace; meshoptimizer. Includes `Tests/Data/glTF/expected.json`. | All 7 sample models import without errors. | `Asset: gltf import of sample models`, `Asset: gltf generates missing tangents` |
| M4.7 | **Material asset.** `.mat` load and save, defaults, validation. | — | `Asset: hot reload swaps contents in place` (with a `.mat` file) |
| M4.8 | **Script importer.** Syntax check in a scratch Lua state; `Properties` schema extraction. | — | `Asset: script import extracts properties` |
| M4.9 | **Font importer.** SDF atlas generation. | — | `Asset: font import builds sdf atlas` |
| M4.10 | **Audio importer.** Decode validation and metadata (duration, channels, sample rate). | — | `Asset: audio import records metadata` |
| M4.11 | **Hot reload.** In-place reload through `FileWatcher` and the dependency graph. | — | `Asset: hot reload swaps contents in place` |

### M5 — Forward+ PBR (L)

**Goal:** lit, shaded meshes through the pass list of [06-Renderer.md §6.6](06-Renderer.md), passes 2–7, with a temporary tonemap.

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M5.1 | **GPU resources.** Mesh and material GPU resources, upload context, `PipelineCache`, `RenderTargetPool`. | — | `ShaderLibrary: every Shaders.cfg entry resolves`, `ShaderInterop: layouts` |
| M5.2 | **Render scene.** `RenderScene` and `Scene::BuildRenderScene`; CPU frustum culling; sorting; automatic instancing; `RendererStats`. | — | `Renderer: instancing batches identical draws`, `Renderer: frustum culling` |
| M5.3 | **Prepass.** Depth/normal prepass (reversed-Z, octahedral normals). | — | `Renderer: every pass runs validation clean` (passes implemented so far) |
| M5.4 | **Light culling.** Clustered light culling compute pass. | A debug test with 1,024 point lights shows the correct per-cluster light counts against a CPU reference. | `Renderer: every pass runs validation clean`, `Clusters: overflow` |
| M5.5 | **Opaque lighting.** Forward opaque pass: BRDF with multiscatter, directional, point and spot lights, Lit/Unlit, alpha mask. | — | `Renderer: golden materials`, `Renderer: mirrored mesh` |
| M5.6 | **Transparency.** Transparent pass with back-to-front sorting. | — | `Renderer: golden transparency` |
| M5.7 | **Temporary output.** Linear-clamp tonemap and sRGB encode (replaced in M8); runtime blit to the swapchain. | Manual check: `BasaltRuntime --demo-scene` (Debug only, removed in M15) shows lit glTF models on all three OSes. | all M5 tests |

### M6 — IBL (M)

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M6.1 | **HDRI loading.** HDRI importer for `.hdr` (stb) and `.exr` (tinyexr), with luminance clamp. | Both test HDRIs import. | — |
| M6.2 | **Equirect to cube.** Equirectangular → 1024² cube with a mip chain (compute). | — | `IBL: equirect mapping`, `Math: cube face basis` |
| M6.3 | **Diffuse SH.** SH9 projection with Hanning windowing. | — | `IBL: constant environment` (SH half) |
| M6.4 | **Specular prefilter.** GGX prefilter with filtered importance sampling (6 mips). | — | `IBL: constant environment` |
| M6.5 | **BRDF LUT.** DFG LUT generated at startup. | — | `IBL: BRDF LUT` |
| M6.6 | **Shading and skybox.** IBL in the forward pass; skybox pass with blur and rotation; `EnvironmentMap` derived data. | — | `Renderer: golden ibl` |

### M7 — Shadows (M)

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M7.1 | **Cascades.** CSM splits, bounding-sphere fit, texel snapping, caster extension of 100 m towards the light ([06-Renderer.md §6.8](06-Renderer.md)). | — | `Shadows: stabilisation` |
| M7.2 | **PCSS.** Blocker search, penumbra estimate and PCF; the LOW 3×3 PCF variant. | — | `Renderer: golden shadows`, `Shadows: contact hardening` |
| M7.3 | **Cascade transitions.** Blend band with dithering; distance fade. | No visible seam in the `Renderer_Shadows` golden (reviewed image). | `Renderer: golden shadows` |
| M7.4 | **Spot shadows.** Spot shadow atlas with tile allocation. | — | `Renderer: every pass runs validation clean` |
| M7.5 | **Point shadows.** Point cube shadows, 6 passes each, up to 4 lights. | — | `Renderer: every pass runs validation clean`, `Shadows: point light 6 faces` |
| M7.6 | **Shadow quality presets.** The shadow parts of the presets. | — | `Renderer: golden quality presets` (shadow differences visible) |

### M8 — Post-processing (M)

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M8.1 | **GTAO.** Depth MIP prefilter, main pass, spatial denoise, bilateral upsample, multi-bounce, specular occlusion. | — | `Renderer: golden gtao`, `GTAO: flat plane`, `GTAO: corner` |
| M8.2 | **Bloom.** Dual-filter bloom with Karis average. | — | `FeatureTest: goldens` (`Cam_Bloom`, added in M11) — until then, `Renderer: golden materials` (emissive spheres) |
| M8.3 | **Exposure.** Histogram auto exposure and manual exposure. | Exposure converges as specified in [06-Renderer.md §6.18](06-Renderer.md). | `Exposure: adaptation`, `Renderer: every pass runs validation clean` |
| M8.4 | **Tonemapping.** ACES, AgX, Khronos Neutral and Linear; sRGB OETF; vignette. | — | `Renderer: golden tonemappers`, `Tonemap: reference values` |
| M8.5 | **FXAA.** FXAA 3.11. | — | `Renderer: golden quality presets` |
| M8.6 | **Debug views, presets and timings.** All debug views, final quality presets, per-pass GPU timers in `RendererStats`. | — | `Renderer: golden debug views`, `Renderer: golden quality presets`, `Renderer: golden coverage`, `Renderer: every pass runs validation clean` |

### M9 — Editor (L)

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M9.1 | **ImGui backend.** ImGui + GLFW backend + in-house `ImGuiRendererNvrhi`; dockspace with the default layout; theme. | Manual check: the editor opens on all three OSes with a docked layout and correct high-DPI scaling. | — |
| M9.2 | **Commands and undo.** `EditorContext`, `EditorCommand` types, `UndoStack`, `CompositeCommand`, merging. | — | `Editor: every command undoes and redoes exactly`, `Editor: random command sequences undo to start`, `Editor: continuous gizmo drag merges into one undo step` |
| M9.3 | **Hierarchy and inspector.** Hierarchy panel and inspector (reflection-driven, with the custom widgets of §10.3). | Manual check: every component can be added, edited and removed through the UI, and Ctrl+Z works. | — |
| M9.4 | **Content browser.** Create, rename, move and delete (to trash); thumbnails; import by drag-drop. | Manual check on each OS. | `Asset: handle survives rename` |
| M9.5 | **Viewport.** Editor camera (fly, orbit, pan, focus), viewport panel, ImGuizmo with snapping. | Manual check. | — |
| M9.6 | **Editor rendering.** Entity ID pass and picking, selection outline, grid, icons, collider/light debug draw. | — | `Picking` |
| M9.7 | **Play mode.** Play, pause, step and stop with scene isolation. | — | `Editor: play stop leaves edit scene unchanged` (without physics and scripts until M11/M12) |
| M9.8 | **Projects.** Project launcher, new, open and save; the project skeleton of §10.2; project settings panel; console; stats panel. | `BasaltEditor --new-project /tmp/P --name P` creates the exact skeleton. | `Editor: unsaved quit is refused without force` |
| M9.9 | **Autosave.** Autosave and crash recovery. | — | `Editor: autosave and recovery` |
| M9.10 | **Human acceptance.** A static scene built from the imported DamagedHelmet + an HDRI + lights, saved and reloaded. | Manual check: a human builds the scene in under 10 minutes using only the UI; screenshot attached. | all Editor tests |

### M10 — Agent control (L)

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M10.1 | **Server.** `RpcServer` (cpp-httplib, 127.0.0.1 only, bearer token, Host check, `rpc.json`), main-thread queue with 8 ms frame slicing. | — | `Rpc: transport rejects missing token`, `Rpc: transport handles concurrent clients`, `Rpc: long requests are frame sliced` |
| M10.2 | **Registry and test client.** `CommandRegistry`, `SchemaBuilder`, error codes, in-process `RpcDispatcher`; `RpcTestClient` and the fixture's `GetRpc()`. | — | `Rpc: schemas match registry` |
| M10.3 | **Core namespaces.** Handlers for `engine.*`, `editor.*`, `project.*`, `selection.*`. | — | `Rpc: <method> succeeds` and `Rpc: <method> rejects invalid params` for each of these methods |
| M10.4 | **Scene editing namespaces.** Handlers for `scene.*`, `entity.*`, `component.*`. | — | both `Rpc:` tests for each method; `Rpc: mutations are undoable`, `Rpc: play context writes are not undoable` |
| M10.5 | **Assets.** Handlers for `asset.*`; jobs (`job.*`). | — | both `Rpc:` tests for each method |
| M10.6 | **Play, input and observation.** Handlers for `play.*`, `input.*`, `viewport.*`, `log.*`, `events.*`, `stats.*`. | — | both `Rpc:` tests for each method |
| M10.7 | **Batch.** `batch` with atomic rollback and `$ref`. | — | `Rpc: batch atomic rollback`, `Rpc: batch ref substitution` |
| M10.8 | **CLI.** `basaltctl` CLI: discovery, raw call, generated subcommands, convenience commands (`start`, `stop`, `new`, `logs`, `screenshot`), exit codes. | — | `Enginectl: argument parsing maps to requests`, `Enginectl: exit codes` |
| M10.9 | **MCP.** `basaltctl mcp`: tools/list, tools/call, image content, resources, auto-launch. | Manual check: an MCP client (e.g. Claude Code with an `.mcp.json` entry) lists the tools and creates an entity. | `Enginectl: mcp tools list matches registry`, `Enginectl: mcp call round trip` |
| M10.10 | **Batch files, activity panel, docs.** `--run-batch`; Agent Activity panel; `--generate-docs` producing `Docs/AgentCommands.md`. | — | — |
| M10.11 | **Coverage gate and demo.** RPC coverage gate switched on. **Demo:** an agent builds the M9.10 scene using only `basaltctl` in a headless editor and shows screenshots. | Demo transcript attached to the PR. | the RPC coverage gate (`BasaltEditorTests` exit code) |

### M11 — Scripting (L)

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M11.1 | **VM.** `ScriptEngine` with the sandbox, watchdog hook, allocator with limits, `print` redirect. | — | `Scripting: sandbox`, `Scripting: watchdog`, `Scripting: memory limit` |
| M11.2 | **API registry.** `ScriptApiRegistry`, registration of every binding, coverage counting and the report. | — | `Scripting: api registry entries are documented` |
| M11.3 | **Script instances.** `ScriptComponent` instances: class model, typed properties, inspector property editing. | — | `Scripting: property schema`, `Scripting: property values are typed` |
| M11.4 | **Lifecycle.** All callbacks, error faulting, `OnEnable`/`OnDisable`. | — | `Scripting: lifecycle order`, `Scripting: error faults instance and game continues`, `Scene: runtime update order`, `Scene: entities created during update start next frame`, `Scene: inactive entities receive no updates` |
| M11.5 | **Value types and entities.** Bindings for math (`Vec*`, `Quat`, `Math`, `Random`), `Entity` and component proxies with reflected fields and the `Transform`/`Camera`/`Mesh`/`MaterialInstance` methods. | Done for `Vec*`, `Color` and `Quat`, the `Entity` proxy, the reflected fields of `Transform` and `BoxCollider`, and the [09-Scripting.md §9.6.7](09-Scripting.md) **Transform** methods. `Math` and `Random` are constants-and-free-functions with no state, so they arrive with the `Basalt` modules of M11.6 that own the global namespace; the other three components' method tables arrive with their subsystem, and [§9.6.7](09-Scripting.md) records the mechanism each one reuses. | `Scripting: value types`, `Scripting: proxies`, `Scripting: vector semantics`, `Scripting: transform methods` |
| M11.6 | **Basalt modules.** Bindings for `Scene` (except `Instantiate`, added in M14), `Assets`, `Input`, `Time`, `Debug`, `Log`, `Application`, `Storage`, `Renderer`, coroutines, and `require` through the VFS. | Done for `Math`, `Random`, `Log`, `Time`, `Input` ([09-Scripting.md §9.6.3](09-Scripting.md)–[§9.6.5](09-Scripting.md), [§9.6.12](09-Scripting.md) and [§9.6.13](09-Scripting.md)), the **coroutines** of [§9.6.14](09-Scripting.md), **`require` through the VFS** ([§9.3.2](09-Scripting.md) step 3) and **`Storage`** ([§9.6.15](09-Scripting.md), whose store is loaded and saved by the session) **`Assets`** ([§9.6.9](09-Scripting.md), which reads the registry of the scene's asset manager), **`Scene`** ([§9.6.8](09-Scripting.md) except `Instantiate`, which is M14) and **`FindPrimaryCamera`** on the scene, each of which needs nothing beyond the core's own input, the scene's clock, its asset manager, the script lifecycle and the VFS. `Debug`/`Renderer` need a debug draw that does not exist yet, so they arrive with the milestone part that owns them; so does `Application`, which needs a piece of the engine that is still ahead of it. | `Scripting: math and random`, `Scripting: log`, `Scripting: input`, `Scripting: time`, `Scripting: coroutines`, `Scripting: require resolves through vfs`, `Scripting: storage`, `Scripting: assets`, `Scripting: scene` |
| M11.7 | **Hot reload.** In-place class patching with state retention. | Done: [09-Scripting.md §9.4](09-Scripting.md) steps 3 and 4, as `ScriptEngine::ReloadClass` and `ScriptEngine::ReloadModule` -- the class table is patched in place so instances keep the fields they wrote, a new property gets its override or default, a faulted instance is un-faulted and `OnReload` runs, a source that will not run leaves the old class alone, and a required module is re-required and patched so the table a class captured as a local keeps working. Steps 1 and 2 (re-import, swap the asset's contents) belong to the importer, and what triggers a reload is the editor's [FileWatcher](10-Editor.md), which arrives with the milestone that wires it. | `Scripting: hot reload` |
| M11.8 | **Test runner.** `Test` module, `*.test.lua` runner, `--run-tests`, JUnit, `--coverage-report`, `--coverage`; `test.*` RPC. | In progress: [09-Scripting.md §9.6.20](09-Scripting.md) is implemented as the `Test` module -- all sixteen calls, the run the session owns and reads through `ScriptEngine::GetTestRun`, and the six waits as yields the runner acts on through `ClassifyTestYield`. [09-Scripting.md §9.3.1](09-Scripting.md)'s **`RuntimeSession`** is implemented next, as `Basalt/Scene/RuntimeSession`: it owns the running scene and the one `ScriptEngine` of a session, begins the VM before the scene and ends it after, performs [05-ECS-Scene.md §5.8.1](05-ECS-Scene.md)'s scene load after the frame, and is what `EditorContext` holds during play (it replaces `EditorLayer`'s own `SetRuntimeScene`, which had no script engine at all). [09-Scripting.md §9.8](09-Scripting.md) is implemented as `Basalt/Scripting/ScriptTestRunner`: `ReadScriptTestFiles` reads a project's `Tests` directory through a scratch state, so a declaration lists without a session, and `ScriptTestRunner` drives one test's coroutine in a session that is already begun -- it owns no frame, so a driver steps `RuntimeSession::Update` and then `Step`, which is what §9.8.2 step 3's order asks for. It lives in the engine rather than the editor for the same reason `RuntimeSession`'s header does: it drives a coroutine inside the session VM. The editor's half of §9.8 is `Editor/Source/Editor/Testing/ScriptTestBatch`: it drives the editor's own play session for one test at a time -- started Paused, so the layer's frame does not step a session the run is already stepping, and stopped after each so the edit scene comes back exactly -- and it writes the JUnit report and [13-Testing.md §13.6.1](13-Testing.md)'s coverage report. `--run-tests`, `--test-filter`, `--test-report`, `--coverage` and `--coverage-report` are [01-Architecture.md §1.9.1](01-Architecture.md)'s batch modes and exit 0 only when every selected test passed; a project with no tests and a filter that matched nothing both fail, so a typo'd filter can never look like a clean run. For the gate to be able to count before the first VM, the API registry of [09-Scripting.md §9.5.1](09-Scripting.md) is now built and described on first use by the function that owns it, which is also what makes it reachable from the editor -- a caller there may not include `ScriptEngine.h`, which holds sol2 types. The `test.*` RPC of [11-AgentControl.md §11.4.19](11-AgentControl.md) is now all five commands, in `Editor/Source/Editor/Rpc/Handlers/TestCommands`: a test file is a Lua file rather than an asset, so the four authoring commands read and write `Tests/<Name>.test.lua` through the file system and the batch validates what it wrote, and `test.run` is a job whose step advances one test frame per editor frame. §11.2.4's Busy rules are now installed for a run in progress -- `Mutating`, `play.*` and `input.*` are refused while it runs, and the read-only commands are not. `basaltctl test [<filter>]` prints §13.4.4's lines from the job's result and exits 0 only when every test passed and the gate passed. A test's scene is loaded with `EditorLayer::LoadScene` and handed to `StartPlayOnScene` rather than opened as the edit scene, so the run leaves the project's own edit scene, selection and undo stack exactly as it found them. | both `Rpc:` tests for `test.list` and `test.run` |
| M11.9 | **Script commands and docs.** `script.*` RPC and `lua.eval`; LuaLS stubs and `Docs/ScriptingAPI.md` generation; script templates. | Done for the commands and the docs. [11-AgentControl.md §11.4.9](11-AgentControl.md)'s seven `script.*` commands are `Editor/Source/Editor/Rpc/Handlers/ScriptCommands`: `script.create`/`write` go through `EditorAssetManager::WriteScriptSource`, which writes the file and its `.meta` and re-imports; `read` answers the source and its metadata; `validate` runs [09-Scripting.md §9.2.4](09-Scripting.md)'s schema parser without importing; `apiReference` renders the registry's markdown for one group of §9.6 or for all of them; `lint` is syntax-only and `reload` patches the live class and re-imports (see the two notes below). [§9.6](09-Scripting.md)'s reference and [11-AgentControl.md §11.4.9](11-AgentControl.md)'s LuaLS stubs are generated by `ScriptingApiDoc`: `Docs/ScriptingAPI.md` is committed and a `GenerateScriptDocs` target regenerates it, which the linux-gcc job diffs, and `engine.d.lua` is written into a project's `.basalt/types` when its project opens. [§11.4.15](11-AgentControl.md)'s `lua.eval` runs a chunk in the session VM through `RuntimeSession::Evaluate` -- the session being the editor's door into the engine, as it is for `ReloadClass`, because `ScriptEngine.h` holds sol2 -- and brackets the run with the log sequence to answer `Logs`. **Script templates are not implemented**: `script.create` writes §9.2.1's class-table skeleton, which is the template there, and there is no separate template library. Two deviations are recorded: **`script.lint` is syntax-only**, because the LuaLS `--check` pass needs a tool no build of this engine has and CI cannot install one, so the diagnostics are the schema parser's and the `Linter` says `"Syntax"`; and **§9.7.3's last paragraph -- the temporary read-only VM of the Edit context -- is not implemented**, so `lua.eval` with `Context: "Edit"` answers `InvalidState` naming the gap rather than pretending the chunk ran. Both would be silent otherwise. | both `Rpc:` tests for each `script.*` method and `lua.eval` |
| M11.10 | **FeatureTest project.** Created with every zone that has working systems (all except Physics, Audio and prefab/UI parts); Lua test files for every module bound so far; script-API coverage gate on in CI. | Done: `Tests/Projects/FeatureTest/` is a project the editor opens and the runner passes -- 39 Lua tests, and [13-Testing.md §13.6.1](13-Testing.md)'s gate passes at **432 of 432** registry entries with an empty missing list. Three named tests are C++ cases in `Tests/Editor/FeatureTest/FeatureTestProjectTests`: every component present with a non-default field (which is also what closes §13.6.2's per-descriptor coverage -- 81 carriers for 81 descriptors, `Inactive` read through `Entity::IsActive` because an empty tag component has no hooks, [05-ECS-Scene.md §5.4](05-ECS-Scene.md)), the scene round-trip (serialize, write, parse, deserialize, re-serialize, and byte-compare against the committed file), and [13-Testing.md §13.3](13-Testing.md)'s *play stop leaves edit scene unchanged* with a scripted scene. Five gaps in the engine had to be closed first, all recorded in their own chapters: [03-CoreSystems.md §3.6.3](03-CoreSystems.md)'s project input actions were never read, so `Editor/Source/Editor/Project/Project` now decodes `Settings.Input.Actions` through `ReadInputActions` -- which applies §3.6.4's validation at project load and names the JSON path of the first declaration it refuses -- and `EditorLayer::OpenProject` hands the table to `Input::SetActions`; [09-Scripting.md §9.6.20](09-Scripting.md)'s `Test` module gained `Test.ExpectLogError`, because §9.8.2 fails a case on any `Error` record it did not expect and a case that means to produce one (a corrupt save file, a script error) had no way to say so; `Math`'s constants were unreachable, because `lua_setfield` on a plain table adds a field nobody consults and a metamethod belongs in a **metatable**; `ScriptTestBatch` called `Input::BeginFrame` a second time per frame, which wiped the edges the injection calls had just set; and [04-AssetSystem.md §4.4.5](04-AssetSystem.md)'s **scene importer** did not exist, so a `.scene` file had no `SceneAsset` at all -- `Editor/Source/Editor/AssetPipeline/SceneImporter` now parses, checks `Format`, migrates and refuses a newer version, which `EditorAssetPipelineTests` asserts. **Two parts of §13.4 are not implemented and are recorded rather than faked**: the project settings for Physics, Rendering, Audio and Tests have nowhere to live, because `struct ProjectFile` carries only `Name`/`EngineVersion`/`Company`/`GameVersion`/`BundleIdentifier`/`Icon`/`StartupScene`/`BuildScenes`/`AlwaysInclude`/`Settings` and reads only `Settings.Input`; and **`FeatureTest: goldens` has no goldens**, since a golden may only be produced with `Tools/update_goldens.sh` in the CI container and a locally rendered `FeatureTest_Cam_*` would not match CI's device. The physics, audio, prefab and UI zones are present as data only, which is all §13.4.2 asks of a subsystem with no system yet. | `FeatureTest: every component present with non-default fields` (physics, audio and UI components present as data), `FeatureTest: scene round-trips`, `FeatureTest: goldens`, `Editor: play stop leaves edit scene unchanged` (now with scripts) |

### M12 — Physics (M)

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M12.1 | **Physics system.** `PhysicsSystem` init/shutdown, layers from project settings, layer filters. | Done: `Basalt/Source/Basalt/Physics/` is the only folder that includes a Jolt header, and `PhysicsSystem.h` **forward-declares** the seven `JPH::` classes it holds so no engine header outside physics pulls one in. [07-Physics.md §7.2.1](07-Physics.md)'s process globals are `InitializeGlobal`/`ShutdownGlobal`, called from `Application`'s startup step 14 and shutdown step 6 (after every layer has detached, which is what the instance counter asserts); Jolt's trace and assert hooks log through the engine and Critical respectively, and its factory is owned here because `RegisterTypes` writes through a global pointer. §7.2.3's seven steps build the allocator, job system, the three layer objects of §7.2.4, the simulation, gravity and a contact listener; §7.2.3 step 1 clamps every setting with one `Warn` each, and §7.2.5's shutdown is idempotent. §7.9's `Settings.Physics` is decoded by `ReadPhysicsSettings`, which takes the sub-document and symmetrises the collision matrix as §7.2.4 requires -- the engine owns the struct and the caller owns the `.bsproj`, the same way `InputAction` works. **Two deviations are recorded**: `PhysicsSettings` is built by the caller rather than read from the project file, because `RuntimeContext::Settings` is a forward-declared `ProjectSettings` that has no definition yet (the same gap §13.4.1's physics project settings run into); and `Application::IsMainThread` now answers *yes* before the first `Application` exists, because a test harness driving the engine library directly has no application to ask and one thread. | `Physics: layer mapping` |
| M12.2 | **Bodies and shapes.** Shape factory for every collider, compound shapes, implicit static bodies, body settings. | Done: `Physics/PhysicsShapes.h` builds the four rows of [07-Physics.md §7.3.3](07-Physics.md) -- box half-extents scaled component-wise with `convexRadius = min(0.05, 0.1 * thinnest axis)`, the sphere radius from the largest axis, the capsule cylinder on Y with the radius from X and Z, and the mesh as a `MeshShape` -- and wraps a collider that has an `Offset` in a `RotatedTranslatedShape`. `Physics/PhysicsBody.h` holds the §7.2 record as plain engine types so `PhysicsSystem.h` stays Jolt-free, and `PhysicsSystem::CreateBody`/`CreateBodiesForScene`/`DestroyBody`/`MarkBodyChanged`/`HasBody`/`GetBodyCount` implement §7.3.1's eligibility sweep and §7.3.4's `BodyCreationSettings` table: friction and restitution from the first collider, `mIsSensor = IsTrigger`, `mCollideKinematicVsNonDynamic = IsTrigger`, `LinearCast` when `ContinuousDetection` is set, `CalculateInertia` plus the mass override for Dynamic bodies only, initial velocities converted from degrees, `mUserData` carrying the entity's integral key and `mAllowSleeping` always on. The sweep batches its adds in the two groups §7.3.1 asks for (asleep first, then awake) so a scene load costs two `AddBodiesFinalize` passes. **Four deviations are recorded**: `SetAssetManager` exists because §7.2.2's constructor takes no asset manager and §7.3.3's mesh row resolves a `Mesh` through one; `FindBodyRecord(Entity)` is public although §7.2.2's operation table lists no reader, because §7.3.7's sync, §7.4.2's contacts and the collider debug draw all need the same read path and a test has no other way to ask what a body's motion type is; the two body maps are keyed by `uint32_t` rather than `Entity` because EnTT ships no `std::hash<entt::entity>`, so the value is `Entity::GetHandle()`; and a collapsed world transform logs a `Warn` and keeps the measured axis lengths, since §3.15's decomposition has nothing to say about a singular axis and §7.3.2 gives no message. `Core/Math.h` now exists with `DecomposeTransform` and `NearlyEqual`, which §7.3.2 and §7.3.3 require; §3.15's Euler helpers stay with the milestone that owns them. One correction for §13.3's `Physics: hull fallback` row: Jolt *does* build a hull from coplanar points, so a planar mesh gets a hull and it is a mesh with no volume that reaches step 6's bounding box -- the row's expectation is written that way when that milestone lands. | `Physics: shape dimensions`, `Physics: collider without rigidbody is static`, `Physics: non convex mesh on dynamic body is rejected` |
| M12.3 | **ECS sync.** Push, step and pull; kinematic moves; teleports; body recreation on change. | Done: [07-Physics.md §7.4.2](07-Physics.md)'s seven steps are `PhysicsSystem::FixedStep` -- body changes, teleports, kinematic targets, the step, the pull, with characters (step 4) and contacts (step 7) arriving with their own milestones -- and `PhysicsSystem::NotifyTransformChanged`/`OnEntityActiveChanged` are the two doors into §7.4.1's and §7.3.7's queues. §7.7's fourteen operations are the `PhysicsSystem` methods behind them, all of which answer `PhysicsNoBody` for a body-less entity and `PhysicsWrongMotionType` for the rows the table restricts; both codes are new in `Core/Result.h` and map to `InvalidState` in `Editor/Source/Editor/Rpc/RpcError`, so the RPC layer needs no new code. The pull writes `TransformComponent`'s local translation and rotation without notifying (§7.4.1), composing the parent's world transform through `Scene/TransformSystem.h`'s `LocalMatrix` rather than a second copy of the composition, and never writes the local scale. **Five deviations are recorded**: the two queues hold `Entity` rather than §7.2.2's `uint32_t` handles, because `Entity(entt::entity, Scene*)` is private to `Scene` and a queue that could not rebuild an entity is a queue that cannot notify the scene -- which also makes the pull walk `Scene::GetEntitiesInCreationOrder` (the order §7.4.2 step 6 asks for) and filter it against the set of Jolt's active bodies, instead of Jolt's order sorted afterwards; `RecreateBody(Entity)` is factored out and shared by step 1's `Recreate`, step 2's world-scale change and §7.3.7's reactivation, since all three destroy and rebuild and only the first is described as doing so; §7.7's getters take a Static body and answer `(0, 0, 0)` as the section says while its setters answer `PhysicsWrongMotionType`, and `AddTorque` refuses a mode other than `Force` or `Impulse` with `InvalidArgument` because the section lists neither; `SetMass` answers `OutOfRange` outside [0.001, 1000000] kg and for a non-finite value, which §7.7's range implies but does not state and which a script passing `0` would otherwise turn into a body with no mass; and a non-finite transform is reported once per entity by a set of entity keys rather than by a flag on the record, because step 2 asks for once per entity and the record is destroyed and rebuilt by a recreate. `PhysicsSettings::CollisionMask` now defaults to §7.2.2's all-colliding matrix instead of all-clear, which is what that table's *every bit set* row asks for and what makes a `PhysicsSettings` built by hand -- as the five tests do -- collide at all. Wiring `Scene`'s transform writes and the three `NOTE (M12)` markers in `Scene.cpp` to the system is deliberately left to the Lua milestone (M12.7), which is the first caller outside a test; no test of this row needs it. | `Physics: falling box`, `Physics: force modes`, `Physics: kinematic push`, `Physics: teleport`, `Physics: runtime change` |
| M12.4 | **Contacts.** `ContactListener` queue, pair refcounts, main-thread dispatch to scripts. | Done: §7.4.4 is `PhysicsSystem::DispatchContacts` at the end of `FixedStep` -- drain `JoltContactListener`'s queue, fold it in a fixed order into `m_PairRefCounts`, append the events, and sort them -- and `ConsumeContactEvents` moves the list out for the scene to hand to `ScriptEngine::DispatchContactEvents`, which 05-ECS-Scene.md 5.8.1 step 3.3 calls. Four things the section leaves open are decided here, and three of them are recorded as deviations: **the pair key is the body pair, not the sub-shape pair**, so a compound resting on the ground through two children reports one Enter and one Exit, which is what 13-Testing.md's `Physics: contact pairing` asks for; **the impulse estimate** `|dot(RelativeVelocity, Normal)| * CombinedMass * (1 + max(restitution))` needs both bodies' restitution and the relative velocity at the contact point, which the listener computes on the worker thread because the record is not reachable there -- hence `PhysicsBodyRecord`'s two extra fields, `Uuid` and `Restitution`, which §7.2's record table does not list; **one point per pair**, `GetWorldSpaceContactPointOn1(0)`, carried by both events of the pair, because §7.4.4's `RawContact` table stores a single point; and **the sort keys travel beside the events** in a parallel vector appended by the same helper, because step 5 orders by the two entities' creation indices, an event carries only UUIDs, and by dispatch time the record of a destroyed entity is gone. §7.3.5 step 2's and §7.3.7's synthetic exits are addressed to the *surviving* entity and carry no contact. On the scripting side `ScriptEngine::DispatchContactEvents` skips an event whose receiver does not exist -- `Entity::IsValid()` is false from the moment the destroy queue's flush tags it -- and passes the other entity through even when it too is on its way out, which is 09-Scripting.md 9.3.4's `other:IsValid()` rule; the enter's `contact` table is built as §9.3.4 shapes it. The four callbacks share `Call`'s guards, the protected call and 9.3.7's error handling through a new `CanCall`/`CallPrepared` pair, and they are gated on the instance being enabled like the three per-frame callbacks. | `Physics: contact pairing`, `Physics: triggers report enter and exit`, `Physics: destroyed entity contacts are skipped` |
| M12.5 | **Character controller.** `CharacterVirtual` integration. | Done: §7.5.1 is `PhysicsSystem::CreateCharacter`, reached from `CreateBody` -- so §7.4.2 step 1's `Recreate` and §7.3.7's reactivation both route through it without a second path -- and from `CreateBodiesForScene`, which makes the characters after the bodies in creation order as the section asks. §7.5.2 is `PhysicsSystem::UpdateCharacter`, called by `UpdateCharacters` at §7.4.2 step 4 in creation order, and §7.5.1 step 4's yaw-only rotation and the inner body's object layer are computed once per update from the entity. `PhysicsSystem::DestroyCharacter` releases the `JPH::Ref` and erases the inner body from `m_BodyToEntity` *before* it does, because `~CharacterVirtual` destroys that body itself; `Shutdown` destroys the characters first, in reverse creation order, which is §7.2.5 step 1. **Six things the section leaves open are decided here, and four are recorded as deviations**: the character's contact is **one event per change addressed to the character**, `EntityA` the character and `EntityB` the body it touched -- §7.5.2 step 9 says the event goes to "the character entity and the other entity", but dispatch addresses one receiver, and the character is the one that knows it walked into something; **`Impulse` is 0**, because §7.4.4 step 3's estimate is built from a mass and a `CharacterVirtual` has `mMass` only for how hard it pushes other bodies, not for anything that can push it; **`CharacterRecord` gains three fields** the table in §7.5.1 does not list -- `Uuid`, which §7.5.2 step 9's event needs, `ObjectLayer`, which the per-step filters need and Jolt does not hand back, and `InSimulation`, which §7.3.7 needs -- exactly as M12.4 added `Uuid` and `Restitution` to `PhysicsBodyRecord`; and **a non-finite jump speed or knockback velocity answers `InvalidArgument`**, the code §7.7's `AddTorque` row already uses for an argument the table does not describe. Two further decisions are recorded in the code rather than here: every one of the six operations answers `PhysicsNoBody` for an entity with no character, which is the code that fits a character since a character is not a body (§7.3.1), and the invalid-entity case is answered by `FindCharacterRecord` before `GetName` is called, because `GetName` asserts on an entity that does not exist -- the reason `ResolveBody` answers first. §7.5.2 step 9's events reuse §7.4.4 step 5's `ContactEventOrder`, so a character's Enter still precedes the Exit of the same pair. §7.4.2 step 6's and §7.5.2 step 8's shared half -- "world pose to the entity's local transform, without notifying" -- is one `WriteWorldPoseToEntity`, and `CharacterRecord` lives in `PhysicsSystem.cpp` with a forward declaration in the header, since it holds a `JPH::Ref` and `Physics/` sees Jolt only through `<Jolt/Jolt.h>` inside the folder. `Physics: character` asserts all four of §7.11's clauses: the walker's feet rise over the 0.25 m step, it never gets past the 0.4 m step's face and never rises to its top, the character dropped on a 60° face slides to the bottom of it because `MaxSlopeAngle` 45 makes that face non-supporting, and `Jump` answers true and lifts it only while it is grounded; the readers and the error paths are asserted in the same case. | `Physics: character` |
| M12.6 | **Queries.** Raycast, sphere cast and overlaps. | — | `Physics: queries` |
| M12.7 | **Lua bindings.** `Physics`, `RigidBody` and `CharacterController`. | — | FeatureTest `Physics.test.lua`, `RigidBody.test.lua`, `CharacterController.test.lua`, `Collisions.test.lua` pass |
| M12.8 | **Editor and FeatureTest.** Collider debug draw, `component.fitCollider`, physics settings UI; FeatureTest Physics zone complete. | — | `FeatureTest: goldens`, coverage gates |

### M13 — Audio (S)

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M13.1 | **Audio engine.** `AudioEngine` with VFS callbacks, groups and the null backend. | — | `Audio: headless init`, `Audio: volume and groups` |
| M13.2 | **Sources and listener.** `AudioSourceInstance`, the listener and spatial updates. | — | `Audio: play produces signal`, `Audio: pause/resume`, `Audio: spatial attenuation`, `Audio: formats`, `Audio: missing clip` |
| M13.3 | **One-shots.** The one-shot pool. | — | `Audio: one-shot stealing` |
| M13.4 | **Lua and editor.** `Audio` and `AudioSource` bindings; editor clip preview; FeatureTest Audio zone. | Manual check: the clip preview plays on each OS. | FeatureTest `Audio.test.lua`; coverage gates |

### M14 — Prefabs and UI (M)

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M14.1 | **Prefab instantiation.** Prefab assets, instantiate, reference remap. | — | `Prefab: instantiate assigns fresh uuids`, `Prefab: instantiate remaps internal refs`, `Prefab: runtime instantiate calls OnCreate after subtree exists` |
| M14.2 | **Overrides.** Override tracking and propagation. | — | `Prefab: overrides are tracked`, `Prefab: propagation updates non-overridden fields`, `Prefab: propagation adds and removes components and entities` |
| M14.3 | **Prefab operations.** Apply, revert and unpack; nested-prefab unpack on create; `prefab.*` RPC; `Scene.Instantiate` Lua. | — | `Prefab: apply revert and unpack`, `Prefab: nested instances are unpacked on create`, both `Rpc:` tests for each `prefab.*` method, FeatureTest `Prefab.test.lua` |
| M14.4 | **Text rendering.** `OverlayRenderer`, `TextComponent` screen and world rendering. | — | `Text: layout` |
| M14.5 | **UI module.** `UI.*` Lua module; FeatureTest UI zone. | — | FeatureTest `UI.test.lua`; `FeatureTest: goldens` (`Cam_Text`); coverage gates |

### M15 — Export (M)

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M15.1 | **Validation.** `export.validate`. | — | `Export: validate reports missing assets`, both `Rpc:` tests for `export.validate` |
| M15.2 | **Cooking.** Dependency collection, cookers per asset type, deterministic pak, `Basalt.pak` build step. | — | `Export: pak is byte identical across runs` |
| M15.3 | **Runtime startup.** `game.json`, pak mounting, native error dialogs D10–D13, the runtime CLI, exit codes of [01-Architecture.md §1.9.3](01-Architecture.md). Remove `--demo-scene`. | Manual check: a missing pak shows dialog D11 and exits with code 3 on each OS. | — |
| M15.4 | **Platform layouts.** Windows folder with the VC++ runtime DLLs; macOS `.app` with MoltenVK and ad-hoc signing; Linux folder with RPATH and `run.sh`. | — | `Export: macos bundle layout` |
| M15.5 | **Smoke test and job.** Smoke-test mode in the runtime; the `export.build` job. | — | `Export: feature test smoke test passes`, both `Rpc:` tests for `export.build` |
| M15.6 | **Strip check.** `check_dist_symbols.py` made real and run in CI on all OSes. | — | `Export: dist runtime has no editor symbols` |
| M15.7 | **First sample.** `Tests/Projects/Samples/Breakout` (a small hand-written sample game with 3 tests). | — | `Export: sample games smoke test passes` |

### M16 — Hardening (M)

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M16.1 | **Coverage audit.** Every test listed in [13-Testing.md §13.3](13-Testing.md) exists and passes. | A script (`Tools/ci/check_test_list.py`) compares the test names in the spec with the names doctest reports (`--list-test-cases`) and fails on any difference; it runs in CI. | all |
| M16.2 | **Fuzzing.** Fuzzers `SceneFuzzer` and `JsonRpcFuzzer`; the nightly fuzz job. | 10 minutes of fuzzing without crashes. | — |
| M16.3 | **TSan.** The TSan preset and nightly job. | Clean on `Unit` and `Editor`. | — |
| M16.4 | **Performance.** `--benchmark`, `perf.json`, `compare_perf.py`; meet the targets of [13-Testing.md §13.9](13-Testing.md). | p95 ≤ 16.6 ms on both reference GPUs. | — |
| M16.5 | **Documentation.** `Docs/AgentGuide.md` hand-written parts complete; every skill marked `status: active`. | A fresh agent session can follow `drive-editor` without errors. | — |
| M16.6 | **Bug burn-down.** Zero open P0/P1 issues. | Issue tracker query attached. | all |

### M17 — Agent acceptance: Tetris (S)

| ID | Task (deliverable) | Acceptance criteria | Tests that must pass |
|---|---|---|---|
| M17.1 | **Tetris by an agent.** A fresh agent session is given only "build me a Tetris game" plus `AGENTS.md` and the skills. Using only `basaltctl`/MCP, it builds a playable Tetris: movement, rotation with SRS wall kicks, line clears, scoring, levels, game over, high score and sound. | No human intervention. The transcript is archived in `Docs/Acceptance/Tetris/`. At least 3 passing game tests. | the project's own `*.test.lua` |
| M17.2 | **Export Tetris.** Export it on the host OS and pass the smoke test; repeat the export on the other two OSes from the same project. | Executables run on Windows, macOS and Ubuntu (manual check: a human plays one round on each). | `Export: sample games smoke test passes` (Tetris added to `Samples/`) |
| M17.3 | **Generality check.** Repeat M17.1 for a physics game ("marble-maze tilt game"). | Same criteria as M17.1. | its own tests |
| M17.4 | **Release candidate.** Tag `v1.0.0-rc1`. | All CI and nightly jobs green for 3 consecutive nights. | all |

## 16.4 Cross-cutting rules (every milestone)

- `AGENTS.md` and the skills are updated in the same PR as the code they describe.
- Code review (the `code-review` skill checklist) runs before every commit.
- The spec documents stay current: a deviation means a spec change in the same PR.
- Tests named in this plan must exist with exactly those names. New tests are added to [13-Testing.md §13.3](13-Testing.md) in the same PR.
