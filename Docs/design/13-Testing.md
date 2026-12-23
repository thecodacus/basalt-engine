# 13 — Testing Strategy and CI

Testing is the top-priority requirement. The strategy has five layers, and **coverage gates** make "every feature is tested" mechanically true rather than a promise. This chapter specifies:
- the test framework and fixtures;
- the file layout and every required test case by name;
- the golden-image algorithm and the coverage gates;
- the FeatureTest project;
- the test scripts and the CI workflows.

Implement the tests exactly as listed here. Adding tests beyond this list is encouraged. Removing or renaming a listed test requires a spec change in the same PR.

## 13.1 Framework: doctest (decision)

**doctest**, at the version pinned in [02-RepoAndBuild.md §2.3.1](02-RepoAndBuild.md) (v2.5.3). It is a single header, vendored at `ThirdParty/doctest/doctest.h`. The CMake helpers `doctest.cmake` and `doctestAddTests.cmake`, which provide `doctest_discover_tests`, are vendored next to it ([02-RepoAndBuild.md §2.2.8](02-RepoAndBuild.md)).

**API verified against: doctest v2.5.3.** Every doctest name this chapter uses was checked against the pinned `doctest.h` and `scripts/cmake/doctest.cmake` at tag v2.5.3 (2026-12-12):
- macros `TEST_CASE`, `TEST_CASE_FIXTURE`, `TEST_SUITE`, `SUBCASE`, `CHECK`, `REQUIRE`, `REQUIRE_MESSAGE`, `FAIL_CHECK`, `FAIL`, `doctest::Approx(...).epsilon(...)`, `DOCTEST_CONFIG_IMPLEMENT`, `REGISTER_LISTENER`;
- the `IReporter` callbacks `test_case_end` and `test_run_end`;
- the command-line options `--order-by=rand`, `--rand-seed=<n>`, `--reporters=junit`, `--out=<file>`, `--list-test-cases`, and the filters `-tc`/`--test-case`, `-tce`, `-ts`/`--test-suite`, `-tse`, `-sf`/`--source-file`, `-sfe` (comma-separated, with `*` and `?` wildcards; listed test names therefore never contain commas);
- the CMake arguments `doctest_discover_tests(... ADD_LABELS 1 JUNIT_OUTPUT_DIR <dir>)`. `ADD_LABELS` queries `--list-test-suites` per test, and `JUNIT_OUTPUT_DIR` passes `--reporters=junit --out=<dir>/<test>.xml`.

**Why:** the requirement asks for something simple. doctest has the smallest compile-time footprint of the mainstream C++ frameworks, uses Catch-style syntax (`TEST_CASE`, `SUBCASE`, `CHECK`, `REQUIRE`), and produces JUnit XML for CI.

### 13.1.1 Conventions

- **Test names** are `"<System>: <behaviour in plain words>"`, for example `"Scene: deferred destroy invalidates entity immediately"`. Names never contain commas (doctest filters are comma-separated). Where another chapter lists a test by name (for example [06-Renderer.md §6.18](06-Renderer.md)), that exact name is used here and in [16-ImplementationPlan.md](16-ImplementationPlan.md).
  - `<System>` is one of the system names used in §13.3, spelled exactly.
  - The names in §13.3 are normative: the implementation plan ([16-ImplementationPlan.md](16-ImplementationPlan.md)) refers to them.
- **Test suites** (doctest test suites). Every test case is in exactly one of:
  - `Unit`: no GPU device and no window; under 1 s each; no network; no files outside the test's temp directory.
  - `Gpu`: needs a Vulkan device (lavapipe is enough). Always runs with Vulkan validation enabled.
  - `Editor`: lives in `BasaltEditorTests` and uses `HeadlessEditorFixture` (§13.2.3). Needs a Vulkan device unless the fixture is started with `NullGpu`.
  - `Slow`: any test taking more than 5 s (fuzz replay, export round trips). Runs in CI; developers may skip it locally.
- **CTest labels** equal suite names: test discovery is configured with `ADD_LABELS` ([02-RepoAndBuild.md §2.2.8](02-RepoAndBuild.md)), so `ctest -L Unit` runs exactly the `Unit` suite. A case in no suite therefore carries **no label**, and every selection in this repository is a label, so such a case runs in nothing; §13.3's rows are the check.
- **The one exception is the `Rpc` suite** (`Tests/Editor/Rpc/EditorRpcTests.cpp`). Its 150 cases are selected by the coverage gate of §13.6.3 (`--test-case=Rpc:*`), which is itself a CTest test in the `Editor` label, so labelling the cases `Editor` as well would run all 150 twice in every job that selects `Editor` — the gate is the longest test in CI and the duplicate would be its equal. The file says so at its top.
- **One test file per class or feature**, mirroring the source path. For example, `Basalt/Source/Basalt/Scene/SceneSerializer.cpp` is tested in `Tests/Basalt/Scene/SceneSerializerTests.cpp`.
- Each test name listed in §13.3 is one doctest test case. Variants inside it (doctest subcases) are free-form.
- **No wall-clock time.** Tests never sleep on real time. Anything time-dependent uses `FakeClock` (§13.2.5) or deterministic frame stepping. The one exception is the watchdog test, which measures a bounded wall time by design.
- **No order dependence.** Tests never depend on execution order. CI runs doctest with `--order-by=rand --rand-seed=<GitHub run number>` to catch hidden coupling.
- **Floating-point comparisons:**
  - scalars use a relative tolerance of 1e-5 (doctest `Approx`) unless a test row states another tolerance;
  - vectors and matrices use the check-near utility (§13.2.5);
  - quaternions are compared up to sign (`q` and `-q` are the same rotation).

### 13.1.2 Test binaries

**`BasaltTests`**
- Sources: `Tests/Basalt/**/*.cpp` and `Tests/Common/*.cpp`. Links `Basalt` and doctest.
- Its entry point is `Tests/Basalt/TestMain.cpp`, which uses doctest's custom-main mode. In order, it:
  1. removes the engine's own flags (table below) from the command line;
  2. initialises engine logging with the test log file `<build>/test-results/BasaltTests.log` ([03-CoreSystems.md §3.2](03-CoreSystems.md));
  3. runs doctest with the remaining arguments;
  4. shuts logging down and exits with the exit code below.

**`BasaltEditorTests`**
- Sources: `Tests/Editor/**/*.cpp` and `Tests/Common/*.cpp`. Links `BasaltEditorLib` and doctest.
- Its entry point, `Tests/Editor/TestMain.cpp`, does the same, and also accepts `--rpc-coverage-report` and applies the RPC coverage gate (§13.6.3) after the run.

**Engine flags** (accepted by both binaries unless stated):

| Flag | Value | Effect |
|---|---|---|
| `--gpu` | integer | Index of the Vulkan physical device for `Gpu` and `Editor` tests. Default: automatic selection ([06-Renderer.md §6.2.4](06-Renderer.md)). |
| `--golden-mode` | `strict` or `loose` | Golden thresholds (§13.5.3). Default `strict`. |
| `--update-goldens` | directory | Golden checks write the captured image to `<dir>/<GoldenName>.png` and pass, instead of comparing. |
| `--list-gpus` | — | Prints one line per Vulkan physical device, `<index>: <name> (<type>)`, and exits 0. Prints nothing when there is no device. |
| `--death-test` | name | Runs only the named built-in death scenario (`verify`: triggers a failing `BS_CORE_VERIFY`) and terminates the way that scenario terminates. Used by `Log: verify aborts in subprocess`. `BasaltTests` only. |
| `--rpc-coverage-report` | path | Writes the RPC coverage report (§13.6.3). `BasaltEditorTests` only. |

**Exit codes** (both binaries): `0` all executed tests passed; `1` any failure, including a coverage gate; `2` bad command line.

## 13.2 Test infrastructure (`Tests/Common/`)

All test helpers live in `namespace Basalt::Testing`. Shared helpers are in `Tests/Common/` (`TestEnvironment`, `GpuTestContext`, `ImageCompare`, `TestUtils`, `FakeClock`); `ImageCompare` also owns `CountChangedPixels`, the exact-pixel count the frame-comparison tests use to decide whether two captures agree. Editor-only helpers are in `Tests/Editor/Common/` (`HeadlessEditorFixture`, `RpcTestClient`).

The fixtures below are specified by responsibility and operations. Their exact C++ signatures are up to the implementer, as long as every operation exists with the stated behaviour.

### 13.2.1 `TestEnvironment`

**Responsibility:** the base fixture for every test that touches engine code beyond `Core/Base.h`. It gives each test a private temp directory and fails the test on any error log it did not declare.

| Operation | Contract |
|---|---|
| construction | Records the current latest log sequence number (`Log::GetLatestSequence`) and resets the error counter (`Log::ResetErrorCounter`), both from [03-CoreSystems.md §3.2](03-CoreSystems.md). Creates the temp directory. |
| expect log error (tag, message regex, count = 1) | Declares that exactly `count` `Error`/`Critical` records whose tag equals `tag` (or any tag, if `tag` is `*`) and whose message matches the regex (search semantics) will be logged during this test. It must be called before the records are logged. It also pushes the pattern `"<Tag>: <regex>"` (`".*: <regex>"` for `*`) with `Log::PushExpectedError`, so the global error counter ignores those records. |
| temp directory | A unique, empty directory `<build>/test-results/Temp/<sanitised test name>-<8 random hex digits>/`. |
| data directory | The repository's `Tests/Data` directory. Its absolute path is passed to the test binaries at compile time by CMake. |
| log records (minimum level) | Every log record written since construction at or above the level, oldest first. |
| end of test | Runs the three checks below inside the test, so failures are attributed to it, then pops every expectation it pushed. |

**End-of-test checks**, in order:
1. **Unexpected errors.** Every `Error`/`Critical` record written since construction is matched against the declared expectations in declaration order; the first match counts it. A record that matches none fails the test with the message `Unexpected error log [<Tag>] <message>`.
2. **Counts.** Every expectation whose match count differs from its declared count fails the test with `Expected <n> error log(s) matching [<Tag>] /<pattern>/, saw <m>`.
3. **Cleanup.** If the test has no failed assertion, the temp directory is deleted. Otherwise it is kept, and `Kept temp directory: <path>` is printed. A doctest reporter listener tracks failed assertions per test case for this purpose.

Vulkan validation messages are logged under tag `Vulkan` at `Error` level ([03-CoreSystems.md §3.2](03-CoreSystems.md)), so check 1 fails any test that triggers one. Tests never declare an expected `Vulkan` error: a validation error is always a bug.

### 13.2.2 `GpuTestContext`

**Responsibility:** a `TestEnvironment` that owns a headless graphics device and a scene renderer, renders hand-built render scenes, and compares results with goldens.

| Operation | Contract |
|---|---|
| construction | Creates a headless graphics device with validation enabled, 2 frames in flight, and the device chosen by `--gpu` (automatic if absent). If no Vulkan device exists, the test fails with `No Vulkan device available; Gpu tests need lavapipe or a GPU`. Gpu tests are never skipped silently. |
| destruction | Waits for the GPU to go idle, destroys the renderer, then the device. |
| device, renderer | Access to the device and to a `SceneRenderer`, created on first use. |
| render and capture (render scene, width = 640, height = 360, frame = 60) | Renders frames 1 to `frame` of the given `RenderScene` at the given size and returns the final presented image: RGBA8, rows top to bottom, sRGB-encoded. |
| check golden (image, golden name) | Compares the image with `Tests/Goldens/<GoldenName>.png` using the current golden mode (§13.5.3). On mismatch it writes `<build>/test-results/Goldens/<GoldenName>.actual.png` and `<GoldenName>.diff.png` and fails with the comparison statistics, plus the number of saturated tiles and the position of the densest one (§13.5.3 step 4) — a saturated tile is a defect in one place, which the whole-image fraction cannot say. With `--update-goldens <dir>` it writes `<dir>/<GoldenName>.png` and passes. |
| capture frames (frames, render frame, texture of frame, width, height) | Renders `frames` frames of a routine the caller supplies -- the code under test owns its renderer and its camera, which a `RenderScene` cannot describe, so an editor viewport of [§10.3.1](10-Editor.md) belongs here -- and reads back what `texture of frame` returns once the last frame is presented. The texture is asked for *after* the last frame, because code under test creates its target on its first frame. |
| capture settled frames (render frame, texture of frame, width, height, attempts = 6) | `Capture frames` until two captures of the same state agree exactly, and returns that image. A frame read back soon after a renderer is built can come back unread, so two frames captured apart differ over the whole frame and nothing the test measures can be read from them (§6.12.2 step 3's readback lags the frame that wrote it). A state that never settles fails the test with `two captures of one state never agreed: the frame does not settle` rather than being compared around. Every test that compares two frames of one renderer uses this. |
| read back texture (texture, mip = 0, array slice = 0) | Copies one subresource of a GPU texture to CPU memory, blocking until done. Test-only. |

### 13.2.3 `HeadlessEditorFixture`

**Responsibility:** a `TestEnvironment` that runs a complete editor in-process, headless, against a temporary copy of a project, with the test thread acting as the main thread.

**Start parameters:**

| Parameter | Values | Default | Meaning |
|---|---|---|---|
| Template | `Empty`, `FeatureTest`, `Sample` | `Empty` | `Empty`: the `project.new` skeleton (`Main.scene` with a camera, a sun and a sky). `FeatureTest`: a copy of `Tests/Projects/FeatureTest`. `Sample`: a copy of `Tests/Projects/Samples/<SampleName>`. |
| SampleName | string | empty | Used only with `Sample`. |
| NullGpu | bool | false | Run with no graphics device ([01-Architecture.md §1.7](01-Architecture.md)). |
| ViewportSize | 2 integers | 640 × 360 | Size of the headless viewport. |

| Operation | Contract |
|---|---|
| construction | Does not start the editor. |
| start (parameters) | 1. Copies the template project to `<temp dir>/Project`. 2. Creates the editor application headless (and with no GPU if `NullGpu`), without entering its run loop, and opens the project. 3. Ticks frames until the editor asset manager reports idle (all imports finished). If that hasn't happened after 600 frames, the test fails with `Project import did not finish in 600 frames`. |
| stop | Shuts the editor down by the same path as `editor.quit` with `Force: true`, then destroys the application. Destruction calls stop if the editor is running. |
| tick (frames = 1) | Runs that many complete editor frames on the calling thread. |
| editor context, project directory | Access to the `EditorContext` and to `<temp dir>/Project`. |
| in-process RPC client | An `RpcTestClient` (§13.2.4) that dispatches requests directly to the RPC dispatcher, then ticks frames until the response is ready. If that takes more than 10,000 frames, the test fails with `RPC request did not complete in 10000 frames`. |
| HTTP RPC client | Starts the real HTTP server and returns an `RpcTestClient` that sends real HTTP requests from a helper thread while the test thread keeps ticking. Only the `Rpc: transport ...` tests use it. |

### 13.2.4 `RpcTestClient`

**Responsibility:** sends JSON-RPC requests to a headless editor and turns the outcome into test assertions.

| Operation | Contract |
|---|---|
| call (method, params = `{}`) | Sends the request. The test fails if the response is an error. Returns the `result` object. |
| call expecting error (method, params, expected code) | Sends the request. The test fails unless the response is an error with exactly that code. Returns the error's code, message and data. |
| call raw (method, params) | Sends the request and returns either the result or the error, without asserting. |
| call job (method, params) | Sends a job-returning command, then waits with `job.wait` (`TimeoutMs` 600000). The test fails unless the job succeeds. Returns the job's result. |

**NOTE (implementation, M10.2):** the client is `RpcConnection` -- a port and a token, nothing else -- which `RpcTestClient` extends with a server of its own and `HeadlessEditorFixture::GetRpc()` points at the server an already-running editor started. A test that drives a fixture therefore sends from a helper thread and ticks the editor itself: the handler runs on the main thread, so a request sent from the test thread waits for a queue only the test thread runs.

**NOTE (implementation, M10.1):** `Tests/Editor/Common/RpcTestClient.h` exists and starts a real server on an ephemeral port with its own context, registry, queue and instance directory. It has `call raw` only; the other three operations need commands to call and jobs to wait for. Two details it has to work around, both of which the transport tests depend on: a request whose handler runs on the main thread cannot be sent from the test thread and ticked afterwards (the server waits for the handler, so the test would sit until the request timed out) — `RunConcurrent` sends from a helper thread and ticks on the test thread; and the `Host` header has to be settable per request, which means the client must not add one of its own.

### 13.2.5 `FakeClock` and test utilities

**`FakeClock`** implements the engine's clock interface (`IClock`: current time in seconds as a double) and can be advanced by a number of seconds. The file watcher, `Timer`, the editor autosave timer and the RPC frame-slice timer each take a clock; the default is the real steady clock, and tests pass a `FakeClock`.

**Scene stage trace.** While `Scene::SetRuntimeStageTracing(true)` is on, a scene records the runtime stages of [05-ECS-Scene.md §5.8.1](05-ECS-Scene.md): one entry per stage in the frame's order, followed by one entry per entity that stage visited. Recording is off by default and every frame starts a fresh trace, so a normal run stores nothing. It exists because the stages that call scripting, physics and audio stay empty until those subsystems exist, while the frame order and the rule that inactive entities get no updates have to be asserted long before then (16-ImplementationPlan.md, M3.8). `Tests/Basalt/Scene/RuntimeUpdateTests.cpp` uses it for `Scene: runtime stages run in order` and for the stage-hook form of `Scene: inactive entities receive no updates`.

**Test utilities** (`TestUtils`):

| Utility | Contract |
|---|---|
| check near (a, b, eps = 1e-5) | For `vec2`, `vec3`, `vec4`, `mat4`: every component differs by at most `eps`. For `quat`: `a` is within `eps` of `b` or of `−b` (the same rotation). |
| read / write text file | Whole-file UTF-8 read and write. |
| make test scene | A new empty scene. |
| make entity with all components (scene) | Adds every registered component, using the non-default values from `ComponentRegistry::GetTestValues()`. `CharacterController` and `RigidBody` are mutually exclusive ([05-ECS-Scene.md §5.2](05-ECS-Scene.md)), so it returns a root entity holding `RigidBody` with a child holding `CharacterController`. |
| run frames (scene, n) | Runs `n` runtime updates of `FixedDeltaTime` each, in deterministic mode. |

**Child process** (`Tests/Common/ChildProcess`). The death-test scenarios terminate the process that runs them, so they run the test binary again as a child with stdout and stderr redirected to a file (`Log: verify aborts in subprocess`, the two `Result` verifies and `Testing: expected log errors are enforced`). `RunChildProcess(executable, arguments, outputFile, exitStatus)` returns false when the child never ran — the output file could not be opened or the process could not be created — leaving `exitStatus` untouched and the file empty. Otherwise `exitStatus` is how the child terminated: its exit code, or 128 plus the signal that killed it where signals exist. A test asks that the status is **non-zero**, never that it is positive: Windows puts an NTSTATUS in the exit code of a crashed process, which reads as a negative number in an `int`, and an aborting child is exactly what these tests want. A test that only checked for "failed to start" would pass a child that never ran.

There is no shell in the middle. `cmd.exe` strips the first and last quote of a command line that both starts and ends with one, which turns `"<exe>" args 2> "file"` into a single unrecognisable command name, and `/bin/sh` and `cmd.exe` disagree on quoting anyway. On Windows the redirected handle must be created with a `SECURITY_ATTRIBUTES` whose `bInheritHandle` is true: `CreateFileA` given `nullptr` makes a handle that is not inheritable, `CreateProcess` copies the `STARTUPINFO` standard-handle fields into the child unchanged and without validating them, and the child then writes to a handle value that means nothing in its own process. Those writes fail silently, so the child looks as though it ran and produced nothing.

> **Known limitation (Linux).** `RunChildProcess` forks. A test process has threads by the time most tests run, and
> a forked child inherits every lock they hold -- the dynamic loader's among them -- so a child of a *large*
> executable can spin before `execv` ever maps the new image. The test binaries spawn each other fine; spawning
> `BasaltRuntime` from `BasaltTests` does not, which is why the runtime-startup checks of M15.3 are a manual check
> rather than a test. `posix_spawn` was tried and reproduces it. Whoever fixes this should make the helper spawn
> through a single-threaded relay (`vfork` into `execv`, or a small launcher) and prove it with a test that starts
> `BasaltRuntime`; until then, no test may depend on starting one.

## 13.3 Test layers and required test cases

| Layer | Binary / runner | Needs GPU | Content |
|---|---|---|---|
| 1. Unit | `BasaltTests`, suites `Unit` and `Slow` | no | pure logic per system |
| 2. GPU | `BasaltTests`, suite `Gpu` | yes (lavapipe in CI) | renderer passes, IBL, picking, golden images of hand-built render scenes |
| 3. Editor/RPC | `BasaltEditorTests`, suites `Editor` and `Slow` | yes, headless | every RPC command, undo/redo, importers, prefabs, play mode, export |
| 4. Feature scene | `BasaltEditor --headless --run-tests` on `Tests/Projects/FeatureTest` | yes | the Lua test suite over the every-feature scene, with the script-API coverage gate |
| 5. Sample games | same runner on `Tests/Projects/Samples/<Name>` | yes | small complete games with their own tests and an export smoke test |

### 13.3.1 Test data (`Tests/Data/`)

**glTF sample models** (Khronos glTF Sample Assets, github.com/KhronosGroup/glTF-Sample-Assets; each folder carries its upstream `LICENSE.md`, CC-BY 4.0 or CC0 as stated per model). `.glb` is used where upstream has one, otherwise `.gltf` + buffers + images:
- `glTF/Box/`
- `glTF/BoxTextured/`
- `glTF/DamagedHelmet/`
- `glTF/AlphaBlendModeTest/`
- `glTF/NormalTangentMirrorTest/`
- `glTF/TextureTransformTest/`
- `glTF/MetalRoughSpheres/`
- `glTF/expected.json`: the reference values for `Asset: gltf import of sample models`. It is hand-checked when the test is first written and committed.
  Its `MipMappedTextureCount` per model is read off the source files: a texture carries a chain when its own sampler's `minFilter` is one of the
  four `*_MIPMAP_*` values, and a texture whose `sampler` is absent takes the section 4.9 default of `NEAREST_MIPMAP_LINEAR` (04 §4.4.4).
- `glTF/NormalTangentMirrorTest/NormalTangentMirrorTest.NoTangents.glb` and `glTF/NormalTangentMirrorTest/Tangents.json`, for `Asset: gltf generates missing tangents`. The first is the upstream file with the `TANGENT` attribute removed from its JSON chunk (the binary chunk is untouched); the second records the upstream tangents of all 2770 vertices, one row per vertex, so the generated ones can be compared against them. Both are derived from the committed upstream file, not fetched.

**HDRIs:**
- `HDRI/TestStudio_1k.hdr` and `HDRI/TestOutdoor_1k.exr`: 1K HDRIs from polyhaven.com (CC0). The file names and the chosen source HDRIs are recorded in `Tests/Data/HDRI/SOURCES.md`.
- `HDRI/Constant_Grey_64.hdr`: a 128×64 equirectangular image with every pixel (0.5, 0.5, 0.5). Generated by `Tools/generate_test_data.py` and committed.

**Textures** (generated by `Tools/generate_test_data.py`, committed):
- `Textures/Checker_256.png`: sRGB, 8×8 squares of #202020/#E0E0E0, with an alpha channel that is 0 in the dark squares.
- `Textures/Normal_Flat_64.png`: every pixel (128, 128, 255).
- `Textures/Gradient_16bit.png`: 16-bit greyscale horizontal ramp.

**Audio** (generated by `Tools/generate_test_data.py`, which calls `ffmpeg` once; outputs committed):
- `Audio/Sine440_1s.wav`: 48 kHz, mono, 16-bit, amplitude 0.5.
- `Audio/Sine440_1s.ogg`, `Audio/Sine440_1s.mp3`, `Audio/Sine440_1s.flac`: the same signal in the other formats.
- `Audio/Noise_10s.ogg`: 10 s of white noise.

**Other data:**
- `Fonts/TestFont.ttf`: Inter Regular 4.1 (`extras/ttf/Inter-Regular.ttf` of the upstream release), OFL 1.1, with its `Fonts/LICENSE.txt` beside it.
- `Scenes/Valid/*.scene`: serializer fixtures, hand-written.
- `Scenes/Migrations/V1/*.scene`: version-migration fixtures, hand-written.
- `Fuzz/Scenes/*.scene`: 200 mutated scenes, generated once by `Tools/generate_fuzz_corpus.py` with seed 1234 and committed. They are also the `SceneFuzzer` corpus.
- `Fuzz/Rpc/*.json`: mutated JSON-RPC requests (valid requests for every command plus mutations), generated by the same script; the `JsonRpcFuzzer` corpus.

Both test binaries receive the absolute path of `Tests/Data` through the compile definition `BS_TEST_DATA_DIR` ([02-RepoAndBuild.md §2.2](02-RepoAndBuild.md)).
- `Lua/*.lua`: scripting fixtures, hand-written. They include the sandbox probes, `Spin.lua`, the import fixtures `AllProperties.lua` (one property per type) and `Broken.lua` (a syntax error), and the hot-reload pairs `Counter_v1.lua`/`Counter_v2.lua` and `Broken_v2.lua`.

### 13.3.2 Required test cases — `BasaltTests` (`Tests/Basalt/`)

Each row is one doctest test case. The suite is in brackets after the name. Columns follow **Given / When / Then**; "(expected)" marks an error log the test declares with the expect-log-error operation of §13.2.1.

**Build** (`Tests/Basalt/Build/`)

| Test name | Given | When | Then |
|---|---|---|---|
| `Build: every dependency links` [Unit] | the test binary, linked against every third-party library | one trivial call is made into each library: GLFW version query, a glm vector operation, EnTT registry create/destroy, Jolt default allocator + factory registration, Lua state open/close, a sol2 state, miniaudio version string, an spdlog logger, an nlohmann parse, a cgltf parse of `glTF/Box`, an stb image info query on `Checker_256.png`, the tinyexr version, the zstd version number, meshoptimizer vertex-cache optimisation on a quad, MikkTSpace on a quad, an NVRHI format-info query | every call succeeds and returns the documented value |

**Testing** (`Tests/Basalt/Testing/`)

| Test name | Given | When | Then |
|---|---|---|---|
| `Testing: expected log errors are enforced` [Unit] | two internal probe tests in the skipped doctest suite `SelfTestProbe` (`Tests/Basalt/Testing/SelfTestProbes.cpp`, compiled when `BS_TEST_SELF_TEST_PROBES` is ON, [02-RepoAndBuild.md §2.2](02-RepoAndBuild.md)): one logs an error it didn't declare; one declares 2 expected errors and logs 1 | the probes are run in a nested doctest run | both probes fail, with exactly the messages of §13.2.1 |
| `Testing: image compare rejects a clustered difference` [Unit] | a 640×360 reference image | it is compared in strict mode with: one whole tile different; eight tiles each holding one differing pixel; a quarter of a tile, and 18 of its 64 pixels; a whole tile under the loose mode; a 12×12 image whose partial tiles are fully different; a tile size of 0 | the whole tile fails with the fraction and the mean error inside their limits, and is reported at its own position; the eight scattered pixels pass; a quarter of a tile passes and 18 of 64 fails; the whole tile fails under the loose mode too; both partial tiles of the 12×12 image saturate; a tile size of 0 is one pixel per tile |
| `Testing: image compare thresholds` [Unit] | a 640×360 reference image | it is compared in strict mode with: itself; a copy with 0.4% of pixels off by 9; with 0.6% off by 9; with every channel +1; with every channel +2; an image of another size | itself and the 0.4% copy pass; the 0.6% copy fails; +1 passes; +2 fails on mean error; the size mismatch fails; the diff image marks exactly the differing pixels red |

**Core** (`Tests/Basalt/Core/`)

| Test name | Given | When | Then |
|---|---|---|---|
| `Core: UUID generates unique values` [Unit] | — | 1,000,000 UUIDs are generated | none is 0 and there are no duplicates |
| `Core: UUID hex round-trip` [Unit] | 1,000 random UUIDs | each is converted to hex and back; `"xyz"` is parsed | each round-trips exactly; the hex form is 16 lowercase hex characters; `"xyz"` gives an error result |
| `Core: Result carries value or error` [Unit] | `Result<int>` and `Result<void>` values | each is created as success and as failure | ok-checks, value access and error code/message behave as documented in [03-CoreSystems.md §3.1](03-CoreSystems.md) |
| `Core: event dispatch stops at handled` [Unit] | 2 overlays and 2 layers on the layer stack; the second overlay marks events handled | an event is dispatched | the top overlay sees it first; neither layer receives it |
| `Core: layer stack attach and detach order` [Unit] | 3 layers pushed in order | the application shuts down | attach was called in push order; detach is called in reverse order |
| `Core: a finished run answers for itself with the layers still attached` [Unit] | an application with one layer that closes it after 5 frames | the run loop ends | `OnRunComplete` ran once, with the frame count 5, the loop already asked to close and the layer not yet detached |
| `Core: thread pool runs all tasks` [Unit] | a thread pool | 10,000 tasks that each increment an atomic counter are submitted | every task's future becomes ready and the counter is 10,000 |
| `Core: thread pool captures task exceptions` [Unit] | a thread pool | a task that throws is submitted, then a normal task | the first future rethrows when read; the second task completes |
| `Core: main thread queue preserves submission order` [Unit] | 4 threads each submitting 250 numbered callbacks | the main-thread queue is executed | each thread's callbacks ran in that thread's submission order |
| `Core: input stops pointing at the window when it goes away` [Unit] | an application that is created and destroyed | the window is destroyed | `Input::GetWindow()` is null afterwards, so a later `SetCursorMode` cannot reach a dead window |
| `Core: linear allocator reset and growth` [Unit] | a linear allocator with 1 MB blocks | allocations with various alignments exceed 1 MB, then it is reset | every allocation is aligned as requested; a second block is chained; after reset the first block is reused |
| `Core: input pressed and released edges` [Unit] | a key held during frames 1–3 | input snapshots are taken for frames 1–4 | "pressed" is true only on frame 1; "down" on frames 1–3; "released" only on frame 4 |
| `Core: injected input equals real input` [Unit] | the same sequence of key, mouse and gamepad events | it is fed once as window events and once through input injection | the resulting input snapshots are identical |
| `Core: input actions map keys buttons and axes` [Unit] | an action bound to `Left` and to gamepad axis `LeftX < −0.5` | each binding is triggered separately; the axis is moved inside and outside the 0.15 dead zone | either binding triggers the action; the action value stays in [−1, 1]; values inside the dead zone read 0 |
| `Core: a window key event reaches the input system` [Unit] | a real `GlfwWindow` on a reachable display, an action bound to `W` | the window's key handler is called with GLFW's press, repeat, release and a modified press, and the character handler with a codepoint | each becomes the event of §3.5.3 it stands for; `IsKeyPressed` and the action's pressed edge are true only for the first press, the key and the action stay down across the repeat, the release ends both, the modifier reaches the event and the codepoint arrives as typed text. Completes without exercising the path where no display server is reachable; CI runs it under `xvfb-run` (§13.8.2) |
| `Core: a window mouse and scroll event reaches the input system` [Unit] | a real `GlfwWindow` on a reachable display and an input viewport at (100, 50) | the window's mouse-button, cursor-position and scroll handlers are called | the button's press and release are edges, the cursor position is reported in framebuffer pixels relative to the viewport's top-left, and the wheel arrives in lines. Skips where no display server is reachable, as the row above does |
| `Core: timestep clamps and scales` [Unit] | a real frame delta of 0.5 s | the timestep is computed with time scale 1, then 0.5, then in deterministic mode | delta time is 0.1 (the clamp), then 0.05, then exactly `FixedDeltaTime` |

**Log** (`Tests/Basalt/Core/`)

| Test name | Given | When | Then |
|---|---|---|---|
| `Log: ring buffer sequence and cursor` [Unit] | an initialised log | 10,050 records are written, then queried after sequence `n` | sequence numbers strictly increase; the query returns only records after `n`; the 50 oldest records were evicted and the query reports truncation |
| `Log: error counter counts per tag` [Unit] | 3 expected errors declared | 2 `Renderer` errors and 1 `Script` critical are logged, then the counter is reset | the per-tag counts are 2 and 1; after reset both are 0 |
| `Log: tagged macros set tag` [Unit] | — | a tagged core info macro with tag `Physics` and an untagged core macro are used | the records' tags are `Physics` and `Core` |
| `Log: verify aborts in subprocess` [Unit] | — | `BasaltTests --death-test verify` is run as a child process | its exit code is non-zero and its stderr contains the verify message |

**FileSystem** (`Tests/Basalt/FileSystem/`)

| Test name | Given | When | Then |
|---|---|---|---|
| `FileSystem: atomic write replaces file` [Unit] | an existing file | it is written with the atomic text write | the file has the new content and no `.tmp` file remains |
| `FileSystem: reads a file whole, whatever its size` [Unit] | a 6 MiB file of patterned bytes, an empty file and a directory | each is read with `ReadBytes` | the 6 MiB file comes back byte-identical, the empty file reads back empty, and the directory is an error |
| `FileSystem: interrupted write keeps old file` [Unit] | an existing file and a stale `.tmp` next to it, as left by a crash before the rename | the target is read, then written again | the read returns the old content; the new write succeeds and the stale `.tmp` is gone |
| `FileSystem: vfs resolves mount points` [Unit] | `assets://`, `engine://` and `user://` mounted on temp directories | `assets://A/b.png`, `engine://Meshes/Cube`, `user://Storage.json` and `foo://x` are resolved | the first three map into their roots; the unknown scheme returns an error |
| `FileSystem: vfs rejects escaping paths` [Unit] | the same mounts | `assets://../secret` and an absolute path are resolved | both return `ErrorCode::InvalidArgument` |
| `FileSystem: pak round-trip` [Unit] | 50 random blobs from 0 B to 4 MB | they are written to a pak and read back by handle and by path | every blob is byte-identical |
| `FileSystem: pak detects corruption` [Unit] | a valid pak with one entry byte flipped | that entry is read | the read returns `ErrorCode::CorruptAsset` and logs exactly one `Asset` error (expected) |
| `FileSystem: pak output is deterministic` [Unit] | a set of entries | the pak is written twice, with the entries in shuffled order the second time | the two files are byte-identical |
| `FileSystem: watcher debounces changes` [Unit] | a file watcher on a `FakeClock` | a file is written 3 times within 100 ms; files under `.tmp`, `Cache/` and `.basalt/` change; the clock advances; a second file is created and then deleted | exactly one change set is reported, 300 ms after the last write, and it contains none of the ignored paths; the deletion is reported exactly once, at least 300 ms after the addition |

**Reflection** (`Tests/Basalt/Reflection/`)

| Test name | Given | When | Then |
|---|---|---|---|
| `Reflection: every component is registered` [Unit] | the component registry after engine registration | its entries are listed | they are exactly the components of [05-ECS-Scene.md §5.2](05-ECS-Scene.md), under the script names listed there |
| `Reflection: field set validates types` [Unit] | an entity with a `Transform` | `Transform.Translation` is set to `"abc"` | the set fails with `ValidationFailed` at path `Translation` and the component is unchanged |
| `Reflection: field set clamps to range` [Unit] | an entity with a `RigidBody` | `Mass` is set to −5 | the stored value is the range minimum 0.001 and one `Warn` is logged |
| `Reflection: enum fields accept names only` [Unit] | a `RigidBody` | `BodyType` is set to `"Dynamic"`, `"dynamic"` and `2` | only `"Dynamic"` is accepted |
| `Reflection: every field type round-trips through JSON` [Unit] | a non-default value of every field type | each is converted to JSON and back | each value is unchanged |
| `Reflection: test values change every field` [Unit] | for every registered component, `ComponentRegistry::GetTestValues(descriptor)` ([03-CoreSystems.md §3.10](03-CoreSystems.md)) | the patch is applied with `PatchSource::Internal` to a default-constructed component | every `Serialize` field is reported in `ChangedFields` and none in `ClampedFields`; every `Custom` field declares a `TestValue` meta |

**Serialization** (`Tests/Basalt/Serialization/`)

| Test name | Given | When | Then |
|---|---|---|---|
| `Serialization: every component round-trips` [Unit] | an entity with all components (§13.2.5) | the scene is serialized, deserialized into a new scene and serialized again | the two JSON texts are identical |
| `Serialization: default fields are omitted` [Unit] | an entity with a default `Camera` | the scene is serialized | the camera is written as `"Camera": {}` |
| `Serialization: scene settings round-trip` [Unit] | a scene at the defaults, then one with `Gravity` and `FixedDeltaTime` overridden | it is serialized, reloaded and copied | the default scene writes an empty `Settings`; only the overridden keys are written; the reloaded scene holds the same values; `Scene::Copy` carries them; a null `FixedDeltaTime` loads as absent |
| `Serialization: malformed scene settings are refused` [Unit] | five files whose `Settings` is a short `Gravity`, an out-of-range `Gravity` or `FixedDeltaTime`, a negative `AmbientColor`, or a non-object | each is loaded | each returns `ErrorCode::ValidationFailed` with one `Scene` error (expected), and the scene keeps its previous settings |
| `Serialization: unknown fields are preserved` [Unit] | a scene file with `"Transform": {"Foo": 1}` and an unknown component `"FutureThing"` | it is loaded and saved | both unknown items are written back unchanged and exactly one `Warn` is logged |
| `Serialization: migrations run in order` [Unit] | a V1→V2→V3 migration chain registered by the test; `Scenes/Migrations/V1/Basic.scene`; a file declaring version 99 | both files are loaded | the V1 file is converted by each step in order; the version-99 file is rejected with `ErrorCode::VersionTooNew` |
| `Serialization: malformed json returns error` [Unit] | a truncated file, a file with wrong value types, and a file without `Format` | each is loaded | each returns an error result, logs one `Scene` error (expected), and nothing crashes |
| `Serialization: fuzz corpus never crashes` [Slow] | the 200 files in `Fuzz/Scenes/` | each is loaded | each load either succeeds or returns an error, with no crash; in the ASan job, with no sanitizer report |
| `Serialization: binary stream round-trip` [Unit] | every primitive, string and array type | each is written to a binary stream and read back; then a read goes past the end | each value is unchanged; the read past the end returns an error |

**Scene** (`Tests/Basalt/Scene/`)

| Test name | Given | When | Then |
|---|---|---|---|
| `Scene: create entity has required components` [Unit] | an empty scene | an entity is created | it has `ID`, `Name`, `Transform` and `Relationship`, and its UUID resolves through lookup |
| `Scene: deferred destroy invalidates entity immediately` [Unit] | a running scene with one entity | the entity is destroyed during an update | it reports invalid immediately; its storage still exists until the end-of-frame flush, after which it is gone |
| `Scene: destroy removes descendants` [Unit] | a 3-level hierarchy of 7 entities | the root is destroyed | all 7 are destroyed |
| `Scene: destroy twice is a no-op` [Unit] | a destroyed entity | it is destroyed again | one `Warn` is logged and nothing else happens |
| `Scene: reparent keeps world transform` [Unit] | a child with a known world position | it is reparented with "keep world transform" | its world position is unchanged (eps 1e-5) |
| `Scene: reparent rejects cycles` [Unit] | a parent with a descendant | the parent is reparented under the descendant | an error is returned and the hierarchy is unchanged |
| `Scene: transform propagation` [Unit] | a parent at (1, 0, 0) rotated +90° about Y, with a child at local (0, 0, −1) | transforms are updated | the child's world position is (0, 0, 0) (eps 1e-5) and its world matrix equals the hand-computed product |
| `Scene: copy is deep and equal` [Unit] | a scene with an entity with all components | it is copied and the copy is modified | the unmodified copy serializes identically to the original; modifying the copy leaves the original unchanged |
| `Scene: duplicate remaps internal entity refs` [Unit] | a subtree where a script `Entity` property points to a child inside it and another points outside | the subtree is duplicated | the inside reference points to the duplicate's matching child; the outside reference is unchanged |
| `Scene: find by uuid name and tag` [Unit] | entities with known UUIDs, names and tags | each lookup is used | each finds the right entity; tag lookup returns entities in creation order |
| `Scene: runtime component hooks build physics state` [Unit] | a running scene with an entity that carries no physics | a collider is added, frames run, a `RigidBody` is added and frames run again, then both are removed | the collider alone creates the implicit static body of [07-Physics.md §7.3.1](07-Physics.md) and does not move; the `RigidBody` recreates that one body rather than adding a second, so the same entity falls; removing one physics component keeps the body and removing the last destroys it (§5.7.1) |
| `Scene: runtime update order` [Unit] | a test script that records every callback | the scene runs 2 frames with 2 fixed steps each | the recorded sequence equals the order in [05-ECS-Scene.md §5.8](05-ECS-Scene.md) exactly |
| `Scene: entities created during update start next frame` [Unit] | a script whose `OnUpdate` calls `Scene.Instantiate` of a prefab whose root carries another script class, in frame 1 | frames 1 and 2 run | the spawned entity exists and has an instance by the end of frame 1, with `OnCreate`, `OnEnable` and `OnLateUpdate` -- `Instantiate` builds its instance inside the call, so step 5 of [05-ECS-Scene.md §5.7.1](05-ECS-Scene.md) still reaches it -- and its first `OnUpdate` is the second frame's. The spawner runs once, not once per frame. A script cannot give a `Scene.CreateEntity` entity a script, because [09-Scripting.md §9.5.3](09-Scripting.md) refuses an asset-reference field through `AddComponent`, so the prefab is the only scripted entity a script can make |
| `Scene: inactive entities receive no updates` [Unit] | a parent with scripted children | the parent is made inactive, frames run, then it is re-activated | the children get no callbacks while inactive; re-activation calls `OnEnable` |
| `Scene: a play session owns its scripts` [Unit] | a session over a copy of a scene whose entity carries a script | it is started, run for one frame, stopped, started over a second scene, then asked to load a third through `Scene.Load` | the scene starts with no scene and twice with a scene are refused; the scene's instances live in the session's own engine; one frame produces §5.8's callbacks; a stop releases the scene and ends the VM; the second start gets a fresh VM in the same engine; and a load runs the new scene in a session of its own (§9.3.1) |

**Prefab** (`Tests/Basalt/Scene/`)

| Test name | Given | When | Then |
|---|---|---|---|
| `Prefab: instantiate assigns fresh uuids` [Unit] | a prefab | it is instantiated twice | no UUID is shared between the instances or with the prefab |
| `Prefab: instantiate remaps internal refs` [Unit] | a prefab whose root has an `Entity` property pointing to a child | it is instantiated | the property resolves to the instance's own child |
| `Prefab: spawn params and forced ids` [Unit] | a prefab whose root has a known translation and scale | it is instantiated with spawn params, then again with a recorded id list | the set params replace the root's name, parent and translation while the unset fields keep the prefab's own values (§5.6.3 step 4); the second instance carries exactly the recorded UUIDs, in pre-order (§5.6.3 step 2) |
| `Prefab: overrides are tracked` [Unit] | a prefab instance | `Mesh.Materials` is edited on it | `"Mesh.Materials"` is added to its overrides; the root `Transform` counts as overridden without any edit |
| `Prefab: propagation updates non-overridden fields` [Unit] | two instances, one overriding `RigidBody.Mass` | `Mass` is changed in the prefab | the non-overriding instance takes the new value; the overriding one keeps its own |
| `Prefab: propagation adds and removes components and entities` [Unit] | an instance | an `AudioSource` and a child entity are added to the prefab, then removed | they appear on the instance, then disappear |
| `Prefab: apply revert and unpack` [Unit] | an instance with overrides | apply, then revert, then unpack | apply writes the instance values into the prefab; revert restores the prefab values; unpack removes `PrefabComponent` from the whole subtree |
| `Prefab: nested instances are unpacked on create` [Unit] | a subtree containing a prefab instance | a prefab is created from it | the inner instance is unpacked and one `Warn` is logged |
| `Prefab: runtime instantiate calls OnCreate after subtree exists` [Unit] | a prefab whose child script looks up its parent and siblings in `OnCreate` | it is instantiated at runtime | the lookups succeed |

**Asset** (`Tests/Basalt/Asset/`). Rows marked [Editor] need importers, which live in `BasaltEditorLib`, so they are in `Tests/Editor/AssetPipeline/` inside `BasaltEditorTests`.

| Test name | Given | When | Then |
|---|---|---|---|
| `Asset: missing handle resolves to error asset` [Unit] | an unknown handle | a material is requested with it three times | each request returns the error material, and exactly one `Warn` is logged |
| `Asset: type mismatch returns null` [Unit] | a mesh handle | it is requested as a `Texture2D` | the result is null and one `Asset` error is logged (expected) |
| `Asset: runtime manager loads from pak` [Unit] | a pak holding a material and a prefab | both are loaded by handle and by path | all four loads succeed |
| `Asset: mesh bounds are the union of the submeshes` [Unit] | two submeshes whose vertices are away from the origin | the bounds are recomputed | the bounds are the union of the two submesh bounds; an empty mesh has the zero AABB |
| `Asset: builtin handles are fixed` [Unit] | the built-in assets | each is looked up by its reserved handle, and the cube by `engine://Meshes/Cube` | each lookup finds the asset with the handle listed in [04-AssetSystem.md §4.9](04-AssetSystem.md) |
| `Asset: builtin closed primitives are watertight` [Unit] | the Cube, Sphere, Capsule, Cylinder and Cone | every triangle edge is counted by vertex position | every edge belongs to exactly two triangles: no boundary and no non-manifold edge. A seam duplicates a vertex and a pole row is one vertex per segment at one point, so the count is by position and zero-length edges are skipped |
| `Asset: meta file created for new source` [Editor] | `Checker_256.png` copied into `Assets/` | the editor asset manager refreshes (the operation behind `asset.refresh`) | `Checker_256.png.meta` exists with a new handle |
| `Asset: handle survives rename` [Editor] | a texture referenced by a scene | the file and its `.meta` are renamed together and the manager refreshes | the handle is unchanged and the scene's reference still resolves |
| `Asset: a move during an import imports the new path` [Editor, Gpu] | a material at `Materials/I.mat`, a one-worker pool held by a blocking task | the import is started, the source is moved to `Materials/J.mat` while the job is queued, then the pool is released | the import's failure is not reported, the entry is not `Failed`, and the next update imports it from the new path (§4.4 step 7) |
| `Asset: a delete during an import is not an import failure` [Editor, Gpu] | a material at `Materials/I.mat`, a one-worker pool held by a blocking task | the import is started, the source and its `.meta` leave the project while the job is queued, then the pool is released | the entry stays `Missing` and no error is logged: the scan has already said the source is gone, and `ImportAsyncInternal` refuses to start an import of a `Missing` entry for that same reason (§4.4 step 7) |
| `Asset: orphaned meta is reported` [Editor] | a source file and its `.meta` | the source is deleted and the manager refreshes | its `.meta` is reported under `Removed` |
| `Asset: gltf import of sample models` [Editor] | the 7 sample models | each is imported | mesh, submesh, vertex, index and material counts, AABBs (eps 1e-4) and key material values equal `Tests/Data/glTF/expected.json`; every imported image carries the mip chain its own sampler's min filter asks for, per `MipMappedTextureCount` (04 §4.4.4) |
| `Asset: gltf generates missing tangents` [Editor] | `NormalTangentMirrorTest` with its tangents removed | it is imported | the generated tangents match the MikkTSpace reference within 1e-3 |
| `Asset: texture mips are correct` [Editor] | `Checker_256.png` | it is imported | it has 9 mips; the 1×1 mip equals the linear-space average of all pixels, re-encoded to sRGB, within ±1/255 |
| `Asset: derived data cache hit miss and corruption` [Editor] | an imported asset | it is imported again; an import setting is changed; its cache entry is corrupted and it is imported again | the second import hits the cache without running the importer; the setting change misses; the corrupt entry is deleted and regenerated with one `Warn` |
| `Asset: material document defaults and validation` [Editor] | a `.mat` file with values outside their ranges and a key the format does not have, and one whose `Format` is `Prefab` | both are scanned and imported | the first is imported with its fields clamped (one `Warn` each) and the rest at their defaults; the second fails with a message naming the format |
| `Asset: hot reload swaps contents in place` [Editor] | a held reference to a loaded material | its `.mat` file is rewritten, the `FakeClock` advances 1 s and 60 frames tick | the reference still points to the same object, which has the new `BaseColor` |
| `Asset: script import extracts properties` [Editor] | a script declaring every property type, and a script with a syntax error | both are imported | the first yields a schema with the declared types, defaults and ranges; the second becomes an errored asset whose error has `file:line` (expected) |
| `Asset: font import builds sdf atlas` [Editor] | `Fonts/TestFont.ttf`, plus a file that is not a font | the font is imported and the other one scanned | the atlas is at most 2048×2048 and every codepoint of the Latin-1 charset is present with a positive advance (Inter maps 190 of the 191: no soft hyphen U+00AD, which a font may omit); the metrics, a distance field on both sides of the on-edge 128 and a kerning pair survive the blob; the non-font fails with one `Error` (expected) |
| `Asset: audio import records metadata` [Editor] | the `Sine440_1s.*` clips and one corrupt file | each is imported | each clip records 1.0 s (±1 ms), 1 channel, 48,000 Hz; the corrupt file becomes an errored asset (expected) |
| `Asset: hdr and exr import as environment maps` [Editor] | `TestStudio_1k.hdr` and `TestOutdoor_1k.exr`, and `Constant_Grey_64.hdr` | each is decoded, and the two 1K ones are imported | both 1K files decode to 1024×512 with every texel finite and none above the `FireflyClamp` of [04-AssetSystem.md §4.4.1](04-AssetSystem.md); the generated one decodes to 128×64 of exactly 0.5; the default settings validate and an out-of-range setting takes its default with one `Warn` |
| `Asset: environment map rejects a non-equirect source` [Editor] | a hand-written 3×3 `.hdr`, and a 5×2 one | both are imported | the first fails with `ImportFailed` and names the size it found; the second imports, §4.4.3 allowing one pixel of slack |
| `Asset: the built-in default sky is cooked from the engine HDRI` [Editor] | a project of its own, a device and a shader library over the directory the engine resources are staged in | the asset manager is initialised | `Resources/HDRIs/DefaultSky.hdr` is staged beside the executable, the built-in `000000000000000f` has both cubes ([04-AssetSystem.md §4.9](04-AssetSystem.md), 06-Renderer.md §6.7), at the radiance 1024 and prefiltered 256 of §4.2.2, and `<EditorBinaryDir>/EngineCache` exists (§4.6.4) |
| `Asset: environment map clamps fireflies and sanitises non-finite radiance` [Editor] | a float buffer holding one firefly, three texels with a NaN or an Inf and one texel under the clamp | it is sanitised at clamp 64, then at clamp 1 | the non-finite texels become 0 and are counted for the `Warn` of §4.4.3; the firefly lands at exactly the clamp's luminance, keeping its hue; a texel under the clamp is untouched |

**Renderer** (`Tests/Basalt/Renderer/`). All rows are [Gpu] unless marked otherwise. The tests named in [06-Renderer.md §6.18](06-Renderer.md) come first, with that chapter's exact names; 06 defines their setups and assertions in full, and the rows below summarise them.

| Test name | Given | When | Then |
|---|---|---|---|
| `Renderer: clip-space orientation and winding` | the orientation scene of [06-Renderer.md §6.1.5](06-Renderer.md) | it is rendered and read back | every check of §6.1.5 holds |
| `Math: reversed-Z projections` [Unit] | the projection parameters of [06-Renderer.md §6.1.2](06-Renderer.md) | the perspective and orthographic reversed-Z matrices are built | they match the §6.1.2 table and round-trip |
| `Math: cube face basis` [Unit] | each of the 6 cube faces | the texel-to-direction function and face view matrices are evaluated | every face matches the [06-Renderer.md §6.1.4](06-Renderer.md) table exactly (forward, right, up and texel (0, 0)), the three vectors are unit and mutually orthogonal in face order, forward maps to (0, 0, −1), the face view matrix has determinant −1, and a texel's direction fed back through the API's cube addressing rule returns that texel |
| `Math: SH basis` [Unit] | the L2 basis, the cosine lobe and the Hanning window of [06-Renderer.md §6.7.4](06-Renderer.md) | they are evaluated on the CPU | the five normalisation constants match their closed forms, the nine basis functions are orthonormal over the sphere (their Gram matrix is the identity), the lobe and window match their closed forms, `ShCoefficientIndex` covers the nine slots once each, and a uniform field of 1.0 evaluates to irradiance / π = 1 in every direction |
| `ShaderInterop: layouts` | every structure shared with shaders ([06-Renderer.md §6.3.7](06-Renderer.md)) | the sizes and offsets are checked at compile time; each struct, filled with field i = i + 1, is copied field by field by a compute shader | the compile-time checks pass and the readback is 1, 2, 3, … in declaration order |
| `ShaderLibrary: every Shaders.cfg entry resolves` | every entry and permutation of [06-Renderer.md §6.3.3](06-Renderer.md) | each is loaded | each loads and creates a pipeline |
| `Renderer: mirrored mesh` | an entity with scale (−1, 1, 1) and an unmirrored reference | both are rendered | the mirrored image is the reference mirrored, with no missing faces |
| `IBL: constant environment` | a uniform-radiance HDRI of 1.0, and a gradient environment of 1 + direction.y | each is processed | the uniform case gives SH irradiance/π = 1 ± 1e-3 in 32 directions and every prefiltered mip is 1 ± 1e-3; the gradient case gives the analytic C_00 and C_{1,−1} to ± 1e-3 with every other degree-1 and degree-2 coefficient below 1e-3, all nine coefficients match the same integral done on the CPU over the cube's own read-back texels to ± 1e-4, and every texel of every mip of the prefiltered cube lies within the source field's range, the uniform case additionally at 1 ± 1e-3 |
| `IBL: equirect mapping` | an HDRI whose only bright texel is at (u 0.5, v 0.5), and one at (u 0.5, v 0) | each is converted to a cube | the first lands at the centre of face −Z (index 5); the second on face +Y (index 2). Each case also displaces the feature by a known amount in u or v and requires the radiance's centre of mass to move by the predicted face and displacement, so the orientation is pinned and not only the face |
| `IBL: BRDF LUT` | the DFG LUT generated at startup | it is read back | 16 points, the centres of a 4 × 4 subdivision, match a CPU double-precision reference of 65,536 samples to ± 1e-2 — the measured Monte-Carlo error of the table's own 1024 samples — and the texel at NoV 1, r 0 is `(1, 0)` to ± 1e-3, its exact value ([06-Renderer.md §6.7.6](06-Renderer.md)) |
| `IBL: environment map blob round trip` | a radiance cube, its SH9 and a prefiltered cube generated from a gradient environment, packed into an `EENV` blob | the blob is decoded, and six corruptions of it are decoded | the blob is exactly the byte count [04-AssetSystem.md §4.6.2](04-AssetSystem.md) implies, both sizes and both mip counts survive, SH9 comes back bit for bit, the re-read radiance cube is byte-identical to the encoder's read-back so the face and mip orders agree, the two extreme face centres are 2.0 and 0.0 to ± 0.05 so the read-back returns the sky's pixels and not zeros, and each corruption — a wrong magic, a truncated tail, a wrong radiance mip count, a non-power-of-two prefiltered size, a byte inserted into the radiance data, a trailing byte — is refused as `CorruptAsset` |
| `IBL: environment map cooks to a blob` | a gradient environment of 1 + direction.y as a 2:1 float image | it is cooked into an `EENV` blob and decoded | the blob is [04-AssetSystem.md §4.6.2](04-AssetSystem.md)'s size exactly, both sizes and both mip counts are the ones §6.7.1 gives, the SH coefficients are grey and C_00 and C_{1,−1} are §6.7.4's to ± 1e-3, the decoded radiance cube looks up at 2.0 and down at 0.0 to ± 0.05, every texel of every prefiltered mip stays inside the source field's range, and an image that is not 2:1 is refused as `ImportFailed` while a size with no mip chain is refused as `InvalidArgument` |
| `Shadows: cascade fit` [Unit] | a camera and a directional light, and configurations that rotate the camera about its own position, translate it by whole and by fractional texels, use an orthographic projection, and set the shadow distance inside the near clip | [06-Renderer.md §6.8.3](06-Renderer.md) is evaluated | the splits match §6.8.3 step 1 and the unused entries hold s, the bounding sphere contains its slice with a radius that is a multiple of 1/16 m and does not change as the camera rotates, the light eye is 100 m beyond the sphere so a caster 90 m towards the light is inside the volume and every slice corner is too, the world origin lands on a texel boundary for every light and eye tried, and a camera translation moves the map by a whole number of texels — a quarter-texel move included |
| `Shadows: spot atlas allocation` [Unit] | requests of every importance, and enough of them to fill the atlas | [06-Renderer.md §6.8.6](06-Renderer.md)'s tile sizes and allocator are evaluated | an importance of 0.5, 0.15 and 0.14 asks for A/4, A/8 and A/16; no two allocations overlap and a 16×16 grid of A/16 requests covers every leaf exactly once; 16 small requests followed by 12 large ones put the 13th large one at a level-1 tile, which only a split parent can reach; the cap drops the least important and reports it unshadowed; the caller's order and each light's index are preserved |
| `Shadows: quality preset table` [Unit] | the four presets of [06-Renderer.md §6.10.6](06-Renderer.md) | the table is read cell by cell, with no GPU | every shadow row of the table holds the number §6.10.6 gives it, the default preset of the specification is Medium, and no preset asks for more shadowed cascades or point lights than §6.8.1's textures have layers for |
| `Shadows: stabilisation` | a scene with a directional light | the camera moves by 0.3 texel-world-sizes and the frame is re-rendered | the cascade-0 shadow map is byte-identical |
| `Shadows: spot light casts` | a spot light behind and above a box on a plane, so its shadow falls towards the camera | the frame is rendered twice, once with the light casting and once with it not | the two frames differ in more than 500 pixels and the darkest of them lost more than 5 % of its luminance |
| `Shadows: contact hardening` | a pole standing on a plane | it is rendered | the penumbra width on a scanline 0.1 m from the contact is less than 1/3 of the width at 2 m |
| `Shadows: no acne on a grazing face` | a slab whose camera-facing face is lit by a sun almost parallel to it, filling the frame | it is rendered | the standard deviation of the column means over the middle half of the frame, as a fraction of their mean, is under 0.02 |
| `Shadows: point light 6 faces` | a point light inside a box of 6 occluder planes, each with one hole, and a wall outside each plane; the camera sits at the light and renders each of the 6 walls in turn | the frame is rendered twice per wall, once with the light casting and once with it not | each wall's hole rim is more than 250 pixels wide, its centroid is within 12 pixels of where the hole projects, and the patch through it keeps 90 % of the light it would get with no shadow map |
| `Clusters: overflow` | 200 overlapping point lights | a frame is rendered | the renderer feedback counter is above 0 and the overflow `Warn` is logged |
| `GTAO: flat plane` | a camera facing a plane | GTAO runs | the mean visibility over the middle half of the frame is above 0.98 |
| `GTAO: corner` | a 90° inner corner seen straight on, so the crease runs up the middle of the frame | GTAO runs | the mean visibility of an 8-pixel-wide band at the crease is below 0.75, and below the visibility of the same wall a quarter of the way in from the left edge minus 0.05 |
| `Bloom: emissive glow spreads` | a 0.15 m emissive cube in front of a black clear colour and an unlit wall, seen from 6 m | the frame is rendered twice, once with `PostProcess.Bloom` off and once on at full intensity, and both are read back from `Output` | the mean luma of a 12-to-28-pixel square ring around the brightest pixel is at least 0.02 higher with bloom on, and the mean luma of a 24×24 patch in the top-left corner differs by less than 0.02 |
| `Bloom: a uniform frame is unchanged by the chain` | nothing drawn but the camera, the clear colour 0.5 grey, no sky, manual exposure | the frame is rendered twice from the same `RenderScene`, once with `BloomIntensity` 0 and once at 1, and both are read back from `Output` | the mean luma of the whole frame differs by less than 0.02: §6.10.2's chain is an average, so on a one-colour frame U(0) = L·C and `bloom = U(0) / L` is the frame itself -- a chain that multiplied per level fails here by a factor that grows with the level count, which the glow test cannot see |
| `Exposure: adaptation` | one plane filling the frame with an emissive 0.18 grey and a black clear colour, auto exposure with adaptation speed 1.5; then manual mode | 300 frames of 1/60 s of `RenderScene::DeltaTime`; then manual exposure is applied | auto exposure converges to 1 ± 2%, and to the exposure the histogram's one bin puts it at; manual mode gives exactly `2^(Comp − Manual)` |
| `Exposure: the read-back reads a copy that has landed` | the same 0.18-grey plane, auto exposure, one frame at a time | `FramesInFlight` single frames, then 300 | the stats stay at the neutral 1 until a copy has been fenced, and then converge on the histogram's bin centre — a read-back that maps a slot no frame has written divides the frame by garbage and the capture comes out black |
| `Exposure: a frame brighter than the key value is exposed down` | the same plane emitting 1.0 instead of 0.18 | 300 frames of 1/60 s | the exposure lands on the histogram's one bin, 0.18 ± 0.01, and is nowhere near 1: a 0.18 frame is the one frame whose correct exposure *is* 1, so only a brighter frame can tell an adaptation that converged from one that never ran |
| `Tonemap: reference values` | a scene of emissive 0.18 and 1.0 planes over a black clear, at manual exposures 1 and 10, and once with a vignette of 0.6 | each tonemapper is applied | each output matches the CPU reference implementation within 1/255, the section's inputs {0, 0.18, 1, 10} all appear on the frame, and the vignette changes the frame |
| `Renderer: fxaa softens a hard edge` | two emissive half-planes, one at 0 and one at 1, meeting along a 60° diagonal that crosses a 320×180 frame over a black clear; linear tonemapping at exposure 1, with bloom, vignette and AO pinned off; the presented image is captured once with `PostProcess.AA` off and once on | both halves of the pass run over the same scene | the unfiltered frame holds no pixel between 0.031 and 0.969 (the edge is a single-step jump, so the scene is the sharp case), FXAA on gives that frame a ramp of between 64 pixels and a quarter of the frame, and the mean of the frame moves by less than 4/255 |
| `Picking` | 3 cubes with known UUIDs | the pixel centre of each cube and a background pixel are picked | each cube's UUID is returned; the background returns the null UUID, and the answer arrives two frames after the click |
| `Editor: viewport grid` | a GPU context, a renderer over a hand-built scene, and a camera above the floor looking down at it | the grid is read with `IsVisible` as it starts, the frame is captured with it visible, and the two axes are found in the drawn pixels | a new grid is drawn, which is §10.7.1's `ShowGrid`; the frame differs from the same frame with the pass hidden and covers a band of the frame rather than all of it; the drawn pixels include red for X and blue for Z, and every drawn pixel is one of the two axes |
| `Editor: selection outline` | a hand-built scene with a parent and a child, one of them selected | the frame is captured with nothing selected, with the parent selected, and with the child selected | with nothing selected no outline grows; with a selection the outline covers the silhouette and not the frame; a *descendant* of the selection grows no outline of its own, so a group is outlined once |
| `Editor: viewport icons` | a scene holding one red point light and nothing that draws geometry | the frame is captured once with the icon pass hidden and once with it visible; the entity ID pass and the picker are registered | the two frames differ over a patch of at most a quarter of the frame and contain a red-dominant pixel where the light is; the pixel under the icon picks the light's UUID and a corner pixel picks nothing |
| `Editor: content browser renders the thumbnails of assets that have no image` | a running editor with a project open, and the built-in cube, the built-in empty prefab and a script's metadata | the types are asked whether they are rendered; the cube's thumbnail is requested and the cache updated until it exists; the empty prefab and a script are requested and updated | the rendered types are meshes, materials, prefabs and environment maps and nothing else; the cube's thumbnail is a 256 px PNG on disk and a 256 px texture in the cache, mostly the background with the cube covering between 1/50 and 1/2 of the frame and every pixel opaque; the empty prefab and the script get no thumbnail and are not queued again |
| `Editor: play stop leaves edit scene unchanged` | a running editor whose edit scene holds a root, a child under it and a third root, two of them selected | the transitions that do not apply are tried; `StartPlay` runs; the copy is moved, extended and destroyed in; it is paused, stepped, resumed and stepped again; `StopPlay` runs | the four refused transitions fail and the state stays `Edit`; `StartPlay` fails a second time; the runtime scene is a different scene with the same UUIDs and the same entity count, and `GetActiveScene` is it; the destroys the session made happened in the copy; the step counter is 3, then 2, then 1, then 0, and a step of 0 or 100001 is refused; after `StopPlay` the state is `Edit`, there is no runtime scene, the edit scene serializes to the document it had before, its destroyed entity is still there, the session's entity is not, and the selection still holds both UUIDs |
| `Editor: play starts from the options and steps a paused session` | a running editor whose edit scene holds one entity | `StartPlay` with `StartPaused`; one step is queued and one frame runs; `StopPlay` runs | the state is `Paused` and the options say so; the runtime scene exists; the step counter goes 1 then 0; the edit scene still serializes to the document it had before |
| `Text: layout` [Unit] | the default font at size 32 | `"Hello\nWorld"` is measured and laid out at every anchor | the metrics equal the stored reference and every anchor positions as in [06-Renderer.md §6.13](06-Renderer.md) |
| `Text: layout replaces what the font cannot draw` | a broken UTF-8 sequence, `'€'`, and a truncated one | each is decoded and laid out in the engine's font | a broken byte decodes to U+FFFD and costs one codepoint, a codepoint the font lacks is drawn as `?` (U+003F), and a truncated sequence at the end reads nothing past it (§6.13.2 step 1) |
| `Text: layout measures an empty run as one line` | the empty string, `"Hello\n"` and `" "` | each is laid out | an empty string is one line of zero width and a full line height, a trailing newline is a second empty line, and a space advances without inking (§6.13.2 steps 3 and 5) |

`Picking`, `Editor: viewport grid`, `Editor: selection outline` and `Editor: viewport icons` are in `Tests/Editor/`, not `Tests/Basalt/Renderer/`: the entity ID pass of [06-Renderer.md §6.12.1](06-Renderer.md), the readback of §6.12.2, the grid of §6.12.4, the outline of §6.12.3 and the icons of §6.12.4 are pass hooks of the editor (the runtime never renders them), so the tests link `BasaltEditorLib` and register the hooks on a `SceneRenderer` of their own.

The following tests are added by this chapter:

| Test name | Given | When | Then |
|---|---|---|---|
| `Renderer: headless device creation` | — | a headless device is created with validation, and 10 empty frames run | no validation error is logged |
| `Renderer: destroying a device releases the driver's per-device state` | — | six headless devices are created and destroyed one after another, each running one frame | every device after a destroyed one is created successfully, and the process has not gained more than one thread per device: a driver that keeps the device keeps its own worker threads (06 §6.1.7) |
| `Renderer: frustum planes follow reversed-Z` [Unit] | a camera at the origin looking down −Z | boxes at 1, 10, 200 units in front and 10 behind are tested against the frustum | the two in front are inside, the one past the far plane and the one behind are outside; every plane normal is unit length (§6.4.5) |
| `Renderer: aabb transform grows with the matrix` [Unit] | a box at (1, 0, 0) with half-extent 0.5 | it is transformed by a translation, by a translate-then-scale of 4, and by a quarter turn | the translation moves the centre only; the scale grows the half-extent to 2; the turn moves the centre and leaves the extent, which never shrinks (§6.4.5) |
| `Renderer: extraction clamps the camera fields` [Unit] | a camera with a 500° field of view, a 0 near clip and a 0 far clip | it is extracted | the field of view is clamped to [1°, 179°], the near clip to 0.001 and the far clip to at least `NearClip + 0.01` (§6.4.4 step 1) |
| `Renderer: extraction takes a named camera and its own chain` [Unit] | a primary camera at z = 10 and a second camera at x = 5 with its own post-process chain | extraction, then `Scene::SetRenderCamera` with the second, then with an entity that has no camera | the render scene takes the named camera's view, position, field of view and chain, keeps the target's aspect, and an entity without a camera changes nothing |
| `Renderer: extraction skips a non-finite transform` [Unit] | two cubes, one with a NaN in its world matrix | it is extracted | only the good cube is extracted and it is the only one with a pick id (§6.16) |
| `Renderer: extraction keeps its defaults without a camera` [Unit] | a scene with a mesh and no camera, then the same scene with one non-primary camera | it is extracted | the camera keeps the defaults of §6.4.3, the mesh is still extracted, and a non-primary camera is not a fallback (§6.4.4 step 1) |
| `Renderer: extraction falls back through the material slots` [Unit] | an entity with no material slot drawing a mesh with no default material | it is extracted | the item gets the built-in `DefaultLit` (§6.4.4 step 2) |
| `Renderer: a broken material handle gives the error material` [Unit] | an entity whose material slot holds a handle the registry does not know | it is extracted | the item gets the `ErrorMaterial`, not the built-in fallback (§6.4.4 step 2) |
| `Renderer: extraction assigns one pick id per entity` [Unit] | two cube entities | it is extracted | each has a distinct non-zero pick id, the table maps an id back to its entity, and index 0 is the invalid placeholder (§6.4.3) |
| `Renderer: extraction converts lights and world text` [Unit] | a sun rotated 90° about Y, a point light, a spot light with a 200° outer angle, a light of zero intensity, world text and screen text | it is extracted | the sun's direction to the light is +X and its angular diameter is 2° in radians; the zero-intensity light is skipped; the spot's outer angle is clamped to 80° with the inner one inside it; only the world text is extracted, falling back to the default font (§6.4.4 steps 3 and 6) |
| `Scene: the editor's frame advances the clock the renderer reads` [Unit] | an edit scene, ten `OnUpdateEditor(1/60 s)` calls | `BuildRenderScene` before and after | `TimeState` carries 1/60 s and ten frames, and `RenderScene::DeltaTime` is 1/60 s rather than 0, so §6.10.3's adaptation has something to integrate (§6.4.4) |
| `Renderer: a sky light whose environment has no cubes contributes no sky` [Unit] | a camera and a sky light whose `Environment` is the built-in default sky, which carries sizes and no cube maps | it is extracted, then with no environment at all | the render scene publishes no environment map either way, so the skybox pass does not run over unbound samplers (§6.6.6) |
| `Renderer: overflowing frame-local ids stay unbatched` [Unit] | 65,538 distinct opaque materials over one mesh, plus one item with no material | it is prepared | every item is drawn exactly once, and the material past the 16-bit limit and the material-less item are each their own batch (§6.4.6) |
| `Renderer: mirrored items never share a batch` | two cubes side by side, one with a scale of −1 on one axis | both are extracted and prepared | the flag is set only on the mirrored one, and the two end up in separate batches (§6.4.6) |
| `Renderer: transparent items sort back to front` | three blend cubes at 8, 20 and 12 units from the camera, added nearest first | they are prepared | none is batched, and the draw order is 20, 12, 8 (§6.4.6) |
| `Renderer: mesh validation rejects bad input` [Unit] | a triangle mesh, and one of each defect of [06-Renderer.md §6.4.2](06-Renderer.md): no vertices, a NaN position, an index past the vertex count, an `IndexCount` that is not a multiple of three, a submesh past the index buffer, a submesh past the vertex count | each is validated | the valid mesh passes; every defect fails with `ErrorCode::ValidationFailed` |
| `Renderer: upload queue drains within budget` [Unit] | three queued mesh uploads, then a budget of one request, then an empty queue | the queue is drained repeatedly | one whole request comes out per drain and the queue ends empty; a budget of zero on an empty queue drains nothing; a budget of one byte still drains a request bigger than the budget (§6.2.11) |
| `Renderer: upload queue byte accounting` [Unit] | a three-vertex mesh and a two-mip 4x4 RGBA8 texture | each request's byte size is computed | a mesh counts 12 B per position, 36 B per attribute and 4 B per index; a texture counts the size of every mip (§6.2.11) |
| `Renderer: upload context creates GPU resources` | a mesh and a texture queued through an `UploadContext` | the batch is submitted and `FlushUploads()` runs | all three mesh buffers and the texture exist on the assets, and both versions incremented (§6.2.11) |
| `Renderer: mesh upload creates buffers` | a triangle mesh | `MeshGpu::Upload` runs, twice | the position, attribute and index buffers exist; the CPU data survives; the second upload replaces them (§6.4.2) |
| `Renderer: texture upload creates textures` | a 4x4 two-mip RGBA8 texture, an unsupported format and a mip count that disagrees with the chain | `TextureGpu::Upload` and `TextureGpu::Create` run | the texture exists and keeps its mip chain; the two bad descriptions fail and leave the asset untouched (§6.4.7) |
| `Renderer: a texture upload is usable from a later command list` | a 4x4 two-mip RGBA8 texture uploaded on the upload command list | a command list of its own copies mip 0 into a staging texture and reads it back | no unknown-prior-state message is logged, and the staging copy holds the source pixels (§6.4.7) |
| `Renderer: font upload creates the atlas` | a font with an 8x8 atlas | `TextureGpu::Upload` runs | the atlas texture exists (§6.4.7) |
| `Renderer: overlay draws over the finished frame` | a 128x128 black frame, a solid rectangle over its left half and a run of text across its middle, drawn with the baked default font, and a billboarded world-space label at the origin | the frame is rendered with the overlay empty, then with the overlay drawn, then with the overlay drawn over a frame that also carries the world-space label | the empty frame lights no pixel; the drawn one lights the rectangle's pixels and the glyphs' pixels and nothing in the right-hand half; the world-space one lights the right-hand half, which the frame before it leaves black; no validation error is logged (§6.13.3, §6.13.5, §6.6.1 passes 7 and 13) |
| `Asset: the default font is baked` | a file system with the engine scheme mounted | `BuiltinAssets::Register` runs | the built-in font is a `Font` carrying the Latin-1 charset, an atlas with pixels in it, and metrics that describe the same font as its glyphs (§4.9, §4.4.7) |
| `Asset: font bake rejects a file that is not a font` | bytes that are not a font | `BakeFont` runs | it fails with `ImportFailed` (§4.4.7 step 1) |
| `Asset: font charset is the section 4.4.1 one` | both charsets | `FontCharsetCodepoints` runs | Ascii is 95 codepoints from U+0020 to U+007E; Latin-1 adds U+00A0 to U+00FF and neither holds a C1 control (§4.4.1) |
| `Renderer: pipeline cache reuses pipelines` | the fullscreen-triangle-over-present pipeline key | the same key is requested twice, then keys differing in topology and in cull mode | the first two return one pipeline; each differing key creates another; `Clear()` drops them and the next request recreates lazily (§6.3.5) |
| `Renderer: pipeline creation failure is logged once` | a key with no shaders | it is requested twice | the handle is null both times, one entry is cached and the failure is logged once (§6.16) |
| `Renderer: sampler cache reuses samplers` | one sampler description | it is requested twice, then once with `maxAnisotropy` raised, then after `Clear()` | the same description returns the same sampler; the differing one creates another; `Clear()` drops them (§6.3.5) |
| `Renderer: frame protocol drains uploads` | a mesh queued through an `UploadContext` | one `BeginFrame`/`EndFrame`/`Present` runs | the budgeted step-5 drain produces the same handles as `FlushUploads()` (§6.2.7) |
| `Material: uv transform follows KHR_texture_transform` | identity, scale-only and quarter-turn-plus-offset transforms | each is applied to the basis vectors | the result is `T × R × S` with the last row `(0, 0, 1)`, so `w` survives (§6.3.7) |
| `Material: constants carry the parameters` | a set of `MaterialParameters` | `BuildMaterialConstants` fills `MaterialConstants` | every factor is copied, `Flags` carries Unlit/DoubleSided/AlphaMode in bits 0, 1 and 2-3, and the default UV rows are the identity (§6.3.7) |
| `Renderer: every pass runs validation clean` | a render scene with every feature on: shadows for all 3 light types, GTAO, bloom, auto exposure, FXAA, overlay text | 5 frames are rendered in each value of `DebugViewMode` | no validation error is logged |
| `Renderer: prepass frame resources have the documented formats` | a `FrameResources` at an internal size of 128x64 under a 256x128 output | it is created | `Depth` is `D32` and `Normals` is `RG16_SNORM`, both at the internal size, and `GetOutputWidth/Height` still report the output size (§6.6.1, §6.14.2) |
| `Renderer: instancing batches identical draws` | 200 cubes using 7 materials | the frame's draw list is built | the opaque pass issues at most 7 draw calls (renderer statistics) |
| `Renderer: frustum culling` | 100 objects behind the camera | the frame's draw list is built | `RendererStats.OpaqueDrawCalls` is 0 and `RendererStats.CulledObjects` is 100 ([06-Renderer.md §6.15](06-Renderer.md)) |

NOTE on the two rows above: M5.2 of [16-ImplementationPlan.md](16-ImplementationPlan.md) delivers the CPU half of frame setup only — extraction, culling, sorting and batching — while the passes that issue the draws are M5.3 to M5.7. Both tests therefore drive `SceneRenderer::Prepare` and assert on the `RendererStats` and the batch list it produces, which is exactly the draw list the opaque pass consumes. They stay in the GPU suite and keep asserting on `Prepare`. M5.5 delivered the pass that consumes this draw list, and it issues exactly one draw per opaque batch (§6.6.3), so the batch count still *is* the draw-call count; what these two tests pin is the batching, while the pixels the opaque pass draws are pinned by `Renderer: golden materials` and `Renderer: mirrored mesh`. Turning a 200-cube scene into a capture would mean rebuilding `SceneFixture` on uploaded meshes and materials, which tests the upload path twice over rather than the batching.

NOTE on `Renderer: every pass runs validation clean`: the name is fixed by the plan and the gate does not change as the passes land — a frame runs and nothing may be logged as an error. M5.3 delivers the depth/normal prepass, so the test today builds a one-quad scene with a camera, draws five frames through `Renderer::Initialize` and the prepass, and fails on any `VALIDATION`, `VUID`, "could not be created" or "failed" message in the log ring buffer. The feature list in the left column (shadows, GTAO, bloom, exposure, FXAA, overlay) grows with M5.4 to M5.7 and the scene in this test grows with it. M8.6 added the debug views: the frames now run five at a time in each of the six `DebugViewMode` values, thirty frames in all, because the two views M8.6 added are new render states of an existing shader -- the overdraw view draws pass 5 with the depth test off and additive blending, the wireframe view draws it again with a wireframe fill mode -- and a view that never drew would pass this gate by never happening.
| `Renderer: golden materials` | a row of built-in spheres, one per material: metal and roughness at both extremes and in between, an emissive surface, an Unlit one, a Mask one and a double-sided one | captured per §13.5.2 | matches golden `Renderer_Materials` |
| `Renderer: golden shadows` | a ground plane with a box, a sphere and another box at three distances, under a low sun almost side-on, with four cascades split over a 54 m shadow distance so that a split falls across the casters' shadows | captured | matches golden `Renderer_Shadows` |
| `Renderer: golden ibl` | four built-in spheres with no sun under `TestStudio_1k.hdr`, standing on a ground plane that leaves the skybox visible above the horizon | captured per §13.5.2 | matches golden `Renderer_IBL` |
| `Renderer: golden gtao` | the stairs-and-corner scene | captured | matches golden `Renderer_GTAO` |
| `Renderer: golden transparency` | overlapping blended cubes | captured | matches golden `Renderer_Transparency` |
| `Renderer: golden tonemappers` | the materials scene | captured once per tonemapper -- the presented image, not `SceneColor`, because the curve lives in the pass between them | matches goldens `Renderer_Tonemap_ACES`, `Renderer_Tonemap_AgX`, `Renderer_Tonemap_KhronosNeutral`, `Renderer_Tonemap_Linear` |
| `Renderer: golden quality presets` | the `Renderer: golden shadows` scene, rendered through the four shadow presets of 06 §6.10.6 | captured once per quality preset by one renderer whose preset is changed between captures, so the recreation path of §6.14.2 runs | matches goldens `Renderer_Quality_Low`, `Renderer_Quality_Medium`, `Renderer_Quality_High`, `Renderer_Quality_Ultra`, and every consecutive pair differs by at least 1 500 / 300 / 1 200 pixels by at least 16 of 255 |
| `Renderer: golden debug views` | the materials scene, with GTAO on and the exposure pinned to 1 | captured once per value of `DebugViewMode` ([06-Renderer.md §6.17](06-Renderer.md)), each by a `SceneRenderer` of its own | matches goldens `Renderer_DebugView_Lit`, `Renderer_DebugView_Normals`, `Renderer_DebugView_AmbientOcclusion`, `Renderer_DebugView_ShadowCascades`, `Renderer_DebugView_Overdraw`, `Renderer_DebugView_Wireframe` |
| `Renderer: golden coverage` [Unit] | `Tests/Goldens/manifest.json` | it is compared with the `DebugViewMode` and `FrameQuality` enums | every enum value has a listed golden, every listed file exists, and no listed `Renderer_DebugView_*` or `Renderer_Quality_*` golden is a value the enum no longer has |

NOTE on `Renderer: golden materials`: the row above names the Khronos models `MetalRoughSpheres`, `TextureTransformTest`, `NormalTangentMirrorTest` and `AlphaBlendModeTest`. Only the editor's glTF importer can read them and `BasaltTests` deliberately does not link the editor library ([02-RepoAndBuild.md §2.1](02-RepoAndBuild.md)), so the scene is built from `BuiltinMeshes` until a renderer-side importer exists. The built-in spheres cover the same surface-evaluation axes (06 §6.5.2): both extremes of metal and roughness, emissive, the Unlit branch, a Mask material and a double-sided one. The models join the scene when the importer does; the golden is regenerated with `Tools/update_goldens.sh` when that happens.

NOTE on `Renderer: golden ibl`: the row above names `DamagedHelmet`. As for `Renderer: golden materials`, only the editor's glTF importer can read it and `BasaltTests` does not link the editor library, so the scene is four built-in spheres instead. They are a mirror (roughness 0), a rough metal, a dielectric and a near-black one, which is the spread that makes a wrong split-sum term visible (06 §6.5.5), and the environment is decoded from `Tests/Data/HDRI/TestStudio_1k.hdr` by the test itself. There is deliberately no directional light: every photon in the frame comes from the environment map, so the golden pins the IBL and nothing else. The sky rotation is 35° rather than 0 so that dropping or negating it moves every reflection. The spheres stand on a ground plane whose top is at the camera's eye height, which is what makes 06 §6.6.6's skybox pass observable: the sky fills the upper half of the frame, so a skybox that never ran or drew its triangle at the wrong depth changes most of the image rather than a few pixels, while the ground still gives the depth test something to reject the sky against.

NOTE on `Renderer: golden transparency`: the three blended cubes are built-in cubes at three depths, sized so that all three cover the same part of the frame, over an opaque backdrop, at alpha 0.55 each. The backdrop is what makes the golden meaningful: without one, a transparent pass that drew nothing would still produce a frame that looked like a frame. The golden pins 06 §6.6.7's back-to-front order along with the blend state, because premultiplied blending is not commutative — drawing the same three front to front changes 22 392 of the 230 400 pixels of the 640x360 image, by up to 42 of 255, which no threshold in §13.5.3 lets through.

NOTE on `Renderer: golden quality presets`: the four captures are of one scene -- the `Renderer: golden shadows` scene, built by the same helper -- so what changes between them is only the preset. One `SceneRenderer` takes all four, with `SetQuality` between captures, because §6.10.6 says changing the preset recreates the affected `FrameResources` at the next `Render` and that path is where a preset is most likely to be wrong: the test also checks each capture's cascade map is the width the preset asks for. Each golden pins the rows of 06 §6.10.6 that are implemented -- the cascade resolution, the cascade count cap, the `SHADOW_QUALITY` permutation that switches a 3x3 PCF for PCSS, and the blocker and filter sample counts. The remaining rows (GTAO, Bloom) arrive with 06 §6.9 and §6.10.2 and join this test then, which is what `Renderer: golden coverage` in 16-ImplementationPlan.md finishes. `Renderer_Quality_Medium` is the same image as `Renderer_Shadows`: the shadow golden is taken at the default preset, so the two agreeing to the pixel is the check that the preset table and the default agree.

NOTE on `Renderer: golden debug views`: the six views are not six pictures of one scene -- three of them are answers about the frame rather than pictures of it, and the exposure of 06 §6.10.3 adapts over the frames a renderer draws. Each capture therefore gets a `SceneRenderer` of its own, pinned to a manual exposure of 1, so that every golden is a number and not a moment in an adaptation. One renderer for all six would hand the view after the near-black overdraw frame an exposure adapted to it and display its frame blown out.

The scene-level goldens listed in [06-Renderer.md §6.18](06-Renderer.md) (`Cam_Materials`, `Cam_Shadows`, `Cam_IBL`, `Cam_AO`, `Cam_Transparency`, `Cam_Text`, `Cam_Bloom`) are the FeatureTest camera goldens `FeatureTest_Cam_*`, checked by `FeatureTest: goldens` (§13.3.3).

**Physics** (`Tests/Basalt/Physics/`). All rows are [Unit]. The tests of [07-Physics.md §7.11](07-Physics.md) come first, with that chapter's exact names; 07 defines them in full.

| Test name | Given | When | Then |
|---|---|---|---|
| `Physics: layer mapping` | the project layer settings | object layers are encoded and decoded, and the collision matrix is built | encoding round-trips; static never collides with static; the matrix is symmetric |
| `Physics: shape dimensions` | each collider type with non-uniform and negative scale | bodies are created | the Jolt shape dimensions are those documented in 07; a mesh with negative determinant has flipped winding |
| `Physics: hull fallback` | a convex `MeshCollider` on a 100k-vertex sphere mesh, one on a flat quad and one on a set of collinear points | convex colliders are built from them | the sphere and the quad get a hull -- Jolt builds a flat hull out of coplanar points, so [07-Physics.md §7.3.2](07-Physics.md) step 6 is not reached by a planar mesh; the collinear points get an AABB box that encloses them with the two flat axes floored at a millimetre, and exactly one `Warn` naming the mesh |
| `Physics: falling box` | a 1 kg box 10 m above the ground | the simulation runs, twice | it lands at t ≈ √(2h/g) ± 1 step, and both runs give identical positions |
| `Physics: contact pairing` | a compound body and a box | they touch and separate; then one of two touching bodies is destroyed | exactly one Enter and one Exit are reported; destruction reports an Exit for the other body in the same frame |
| `Physics: force modes` | a dynamic body of mass m | `Impulse` of m·1 m/s, `Force` of m·10 N for one step, `Acceleration` and `VelocityChange` are applied | velocity changes by 1 m/s and by 10·dt respectively; `Acceleration` and `VelocityChange` are independent of mass |
| `Physics: kinematic push` | a dynamic box resting on a kinematic platform | the platform moves with `MovePosition` | the box is carried along |
| `Physics: teleport` | a moving dynamic body | its `Transform.Translation` is written | it moves to the new position at the next step with no accumulated velocity from the jump |
| `Physics: runtime change` | a dynamic body with a `BoxCollider`, moving | `HalfExtents` is changed during play | the body is recreated and keeps its velocity |
| `Physics: character` | a character with `StepHeight` 0.3 and `MaxSlopeAngle` 45 | it walks into a 0.25 m step, a 0.4 m step and a 60° slope, and jumps on and off the ground | it climbs 0.25 m but not 0.4 m; it slides on 60°; `Jump` works only when grounded |
| `Physics: queries` | boxes on several layers and a trigger | raycasts with and without a layer mask, and `RaycastAll`, are cast | distance and normal on the box face are exact; the mask excludes layers; triggers are excluded by default; `RaycastAll` results are sorted by distance |
| `Physics: settings are clamped with one warning each` | out-of-range physics settings | they are applied | each is clamped with a warning |
| `Physics: a scene runs physics without an application` | a scene with a ground and a dynamic box, no `Application` and no `PhysicsSystem::InitializeGlobal` guard | the scene starts, runs a second of frames and stops | the start succeeds, the box falls and comes to rest on the ground, and the stop releases the physics system. Runs in its own process under CTest, which is the point: the case is only meaningful when Jolt's process globals are genuinely down |

The following tests are added by this chapter:

| Test name | Given | When | Then |
|---|---|---|---|
| `Physics: collider without rigidbody is static` | an entity with only a collider | the physics scene starts | it has an implicit `Static` body |
| `Physics: non convex mesh on dynamic body is rejected` | a dynamic body with a non-convex mesh collider | the physics scene starts | one `Physics` error is logged (expected) and no body is created |
| `Physics: triggers report enter and exit` | a body moving through a trigger | the simulation runs | one `TriggerEnter` and one `TriggerExit` are reported, and the body's motion is unaffected |
| `Physics: destroyed entity contacts are skipped` | an entity whose script destroys it in its own `OnCollisionEnter` | it collides with several bodies in one step | it receives no further callbacks and nothing crashes |

**Audio** (`Tests/Basalt/Audio/`). All rows are [Unit] and use the null backend. These are the tests of [08-Audio.md §8.11](08-Audio.md), with that chapter's exact names; 08 defines them in full.

| Test name | Given | When | Then |
|---|---|---|---|
| `Audio: headless init` | — | the audio engine is initialised headless | initialisation succeeds and it reports no device |
| `Audio: play produces signal` | `Sine440_1s.wav` on a source | it plays and the engine updates 0.1 s; then it stops and updates again | the headless mix has 4,800 frames with RMS above 0.1; after stop the RMS is 0 |
| `Audio: volume and groups` | a playing SFX source | the SFX group volume is set to 0.5; then the master volume to 0 | the RMS halves within 1%; then there is silence |
| `Audio: pause/resume` | a playing source | it is paused for several updates, then resumed | the cursor doesn't advance while paused, and playback continues from the same position |
| `Audio: one-shot stealing` | a one-shot pool of 8 | 9 one-shots are played, then the first handle is stopped | the 9th reuses the slot with the oldest serial; stopping the stale handle does nothing |
| `Audio: spatial attenuation` | sources at 2 m and 20 m (inverse model, min distance 1, max 50) | both play | the nearer source is louder |
| `Audio: formats` | the WAV, FLAC, MP3 and OGG test clips | each plays in streamed and in decoded mode | each produces signal |
| `Audio: pak VFS` | a clip packed into a test pak | it plays through `assets://` | it produces signal |
| `Audio: missing clip` | a source without a clip | `Play()` is called | exactly one warning is logged and it stays silent |

**Scripting** (`Tests/Basalt/Scripting/`). All rows are [Unit]. The tests of [09-Scripting.md §9.10](09-Scripting.md) come first, with that chapter's exact names; 09 defines them in full.

| Test name | Given | When | Then |
|---|---|---|---|
| `Scripting: sandbox` | a session VM | `io`, `dofile`, `loadfile`, `os.execute`, `string.dump` and `debug.getinfo` are accessed; a binary chunk is loaded; an undeclared global is read and written | all are nil; the binary load is rejected; the global access raises |
| `Scripting: watchdog` | a script with `while true do end` in `OnUpdate` | a frame runs | the call is interrupted within budget + 100 ms; the instance is faulted; the next frame runs |
| `Scripting: memory limit` | a script that keeps allocating | it passes the soft, then the hard limit | the soft limit logs once; the hard limit raises "not enough memory" (expected) |
| `Scripting: lifecycle order` | an instrumented script | the scene starts, an entity is instantiated at runtime, `SetActive` toggles, an entity is destroyed, the scene stops | the recorded order equals [09-Scripting.md §9.3.4–§9.3.6](09-Scripting.md) |
| `Script: scratch state copies a returned class table` | a scratch state | a chunk returns a class table with methods, value-type properties, an array, nested tables and an `OnUpdate` function | the JSON copy has the fields and the nested table; arrays are arrays; `Vec3` is a component array; functions become null; the chunk name reaches the error position prefix |
| `Script: scratch state reports syntax and runtime errors` | the same state | a chunk with a syntax error, then one that errors at runtime | each is reported with its line; the state is still usable |
| `Script: scratch state enforces its limits` | states with a 16 MiB and a 2 s limit | one allocates forever, one loops forever | both are cut off; the allocation error names the limit and the loop names the budget |
| `Script: scratch state has no process access` | a state with the [09-Scripting.md §9.3.3](09-Scripting.md) sandbox | it reads `io`, `package`, `require`, `dofile`, `loadfile`, `load`, `os.execute`, `os.exit`, `os.remove`, `os.rename`, `os.setlocale`, `os.tmpname` and `debug` | all are nil; a value type still works and `print` does not fail the chunk |
| `Scripting: property schema` | scripts declaring every property type, overrides and invalid values | they are imported and instantiated | defaults, overrides and invalid values follow [09-Scripting.md §9.2.2](09-Scripting.md); schema errors make the asset errored |
| `Scripting: api registry entries are documented` | `ScriptEngine::InitializeGlobal` has run and a session is active | every entry described in `ScriptApiRegistry` is looked up in the session VM | every described entry is bound, and every bound callable has a described entry ([09-Scripting.md §9.5.1](09-Scripting.md)) |
| `Scripting: proxies` | a held component proxy | the component is removed and written; 1,000 components are added in between (storage relocation); the entity is destroyed and accessed | the write after removal raises; the proxy stays correct after relocation; the destroyed-entity access raises with the documented message |
| `Scripting: vector semantics` | an entity's transform | `e.Transform.Translation.x = 5` is executed, then a whole-vector assignment | the first doesn't change the transform; the second does |
| `Scripting: transform methods` | an entity under a rotated, scaled parent | every method of the [09-Scripting.md §9.6.7](09-Scripting.md) Transform table; a wrong argument type and an unknown method | each world reading carries the parent's transform; `Translate` is local unless told otherwise; `LookAt` accepts a vector and an `Entity`; each conversion round-trips; the two raises carry the documented message; every kind of member counted once |
| `Scripting: math and random` | a session VM started with `Deterministic` and a seed | every function and both constants of [09-Scripting.md §9.6.3](09-Scripting.md) and §9.6.4; a wrong argument type, an inverted range and a negative step | each returns what the table says and keeps the type of its inputs; a seed reproduces a stream and two sessions agree; `Random.Range` is closed for two integers and half-open otherwise; `math.random` draws from the same generator; every entry counted exactly once |
| `Scripting: time` | a session VM, then the scene it drives | every field of [09-Scripting.md §9.6.13](09-Scripting.md) before the scene starts and after it is set; `TimeScale` written in range, above it and below it; a read-only field and an unknown field | a read is the scene's clock and not a copy; the frame count is an integer and the durations are numbers; `TimeScale` is clamped to [0, 100] and reaches the scene; a write to a read-only or unknown field raises while a read of it is nil; every field counted on the side it is read on |
| `Scripting: input` | a session VM and injected events through `Input::Inject` | the four tables of [09-Scripting.md §9.6.12](09-Scripting.md) and a name it does not have; a key pressed, held and released across frames and pressed-and-released inside one; a mouse button; a move under a content scale above 1; a gamepad on slot 1; an action the project bound; the cursor mode; an unknown name, an argument of the wrong kind, a name from the neighbouring namespace and a gamepad that is not there | a value, a name and a code answer the same question; the three edges are the frame's and not the last one's; the pointer is in logical pixels while a wheel tick is not; a gamepad is numbered from 1 and stored as the engine's slot; an action answers what its bindings do; the cursor mode reaches `Input` and comes back as a string; each raise carries the documented message; every function counted exactly once |
| `Scripting: log` | a session VM and the log records from before it started | one call per level, a `%` in the message, extra arguments, `print`, and a bad format string | each record carries the level, the `Script` tag, the formatted message and the caller's line; `print` joins its values with tabs; a format error raises and writes nothing |
| `Scripting: hot reload` | a running script with state, required modules, and a faulted instance | the script is changed; changed with a syntax error; given a new property | the new method applies and `self` state is kept; the syntax error keeps the old code; the new property gets its default; the faulted instance is un-faulted; required modules are patched |
| `Scripting: coroutines` | coroutines using `Wait`, `WaitFrames`, `WaitUntil` and `WaitForFixedUpdate` | frames run; the entity is made inactive; the entity is destroyed | each resumes at the documented point; all pause while inactive; all stop on destroy |
| `Scripting: error convention` | one Lua class with a method per bullet of both lists of [09-Scripting.md §9.5.4](09-Scripting.md) | each is called from the instance | every raise bullet raises a message in the documented `<Module>.<Function>: <reason>` shape and every lookup bullet answers `nil` or `false` and records nothing else; `Assets.Get` on a missing path also warns exactly once. Three bullets need a context this fixture has no -- play-only APIs outside a running scene, `Test.*` outside a test run and `Wait*` outside a coroutine -- and are covered where those live |
| `Scripting: storage` | the `Storage` module | values round-trip; data beyond 1 MB is saved; a corrupt file is loaded | round trips are exact; the limit is enforced; the corrupt file is renamed and the store starts empty |
| `Scripting: scene` | the `Scene` module over a running scene with four entities | creation with and without a name, a destroy, the two lookups' misses, the three collection queries, the primary camera, a scene load by path and by handle, and the pause flag | the default name is the default name; a nil answer and a raise stay distinct; the collections answer in creation order; an unknown component name raises; a load is recorded and consumed once; a non-scene asset is refused with what the script passed quoted |
| `Scripting: assets` | the `Assets` module over a registry with three entries | a path, a handle, a missing path and a missing handle; the three fields; two values naming one asset; a bad argument; the same missing path twice | a path and a handle find the same asset; the fields answer what the registry holds and a write to one is refused; equality is by handle; both bad arguments raise with the documented message; the second ask for a missing path is silent |
| `Scripting: test api` | a session VM in and out of test mode | all seventeen calls of [09-Scripting.md §9.6.20](09-Scripting.md) in a session that is not a test run; each assertion in one that is; the six waits from a coroutine and from outside one; a key, an action and a pointer position through `Input` | every call outside a test run raises the documented message while `Test` stays a bound table; the first failed assertion is the one kept and later ones are not; tables compare key by key and the failure names the first key that differs; each wait yields the marker and payload the runner acts on, and each outside the test's function raises with its own name; the input calls reach `Input` by the next frame |
| `Scripting: test runner` | declarations read from a project's `Tests` directory, and one test driven to a result in a session | every rule of [09-Scripting.md §9.8.1](09-Scripting.md) on a file that breaks it; a `Run` file, a `Tests` file and one case of one; each of the six waits counted in frames; a failed assertion, a raise, an Error record and the run's own frame budget | a declaration reads without a session and says why a file is invalid; a file that does not compile is listed with its reason; a test that returns passes on its first frame; the first failure is the one kept, and an Error record of the run fails the test with the record's message; each wait costs exactly the frames §9.6.20 gives it, a press held for the frames asked and released for one the test observes; a screenshot reaches the caller in the frame it was asked for |
| `Scripting: eval` | `lua.eval` in Play and Edit contexts | expressions and statements are evaluated, returning every value kind; a write is attempted in Edit | results convert to JSON as documented; the Edit-context write raises |
| `Scripting: API coverage gate` | an artificially unregistered call | the coverage gate runs | the call is reported as uncovered |

The following tests are added by this chapter:

| Test name | Given | When | Then |
|---|---|---|---|
| `Scripting: error faults instance and game continues` | two scripted entities, one raising in `OnUpdate` | frames run | one `Script` error with `file:line` is logged (expected); the other script keeps updating; the faulted instance gets no more callbacks |
| `Scripting: property values are typed` | a `Float` script property | a string override is assigned in `ScriptComponent` | the assignment fails with `ValidationFailed` |
| `Scripting: require resolves through vfs` | a module `Utils/Math.lua` inside a test pak | `require("Utils.Math")` is called twice | the module loads through the VFS and the second call returns the cached table |
| `Scripting: api registry entries are documented` | the script API registry | its entries are listed | every entry has a non-empty signature and doc string |
| `Scripting: value types` | a session VM | the constructors, the component fields, the operators, the methods, the statics and the constants of [09-Scripting.md §9.6.2](09-Scripting.md) | each returns what the table says; a rotation compares within 1e-4 because a quaternion product accumulates a single-precision error; `Vec3(a)` copies and `local b = a` shares |

### 13.3.3 Required test cases — `BasaltEditorTests` (`Tests/Editor/`)

**Editor** (`Tests/Editor/Editor/`). All rows are [Editor].

| Test name | Given | When | Then |
|---|---|---|---|
| `Editor: every command undoes and redoes exactly` | for each `EditorCommand` type, a scene and its serialized JSON | the command executes, is undone, then redone | after undo the JSON equals the original; after redo it equals the post-execute JSON |
| `Editor: random command sequences undo to start` | a scene and 50 seeded random sequences of 30 commands | each sequence runs and is undone completely | the scene JSON equals the original every time |
| `Editor: continuous gizmo drag merges into one undo step` | a selected entity | 60 mergeable field-set commands from one drag execute | the history has one new entry |
| `Editor: selection combines, validates and orders` | a scene with three roots and a child | `Select` in each `SelectionMode`, `Set` with duplicates, and `Validate` after an entity is destroyed | `Replace` keeps one, `Add` appends once, `Toggle` flips, `Remove` takes out; `Set` keeps the order and the first occurrence; `GetActive` is the last; `Validate` drops what the scene does not hold |
| `Editor: content browser draws and its file operations keep the registry in step` | a running editor with a project whose `Assets/` holds a folder, a script, a material and a file the project does not know | one ImGui frame is drawn with the panel over a real project and again with no project; a script is renamed, moved into the folder and a material is deleted; a path outside `Assets` is offered for deletion; a `FileDrop` carries one supported and one unsupported file | the frames report no ImGui error; the rename and the move keep the handle and move the `.meta` with the source; the delete lands in the OS trash and leaves the entry Missing; the path outside `Assets` is refused and the file stays; the supported file is imported into the shown folder and the unsupported one is skipped; a texture gets a letterboxed 256 px thumbnail cached as one PNG under `Cache/Thumbnails` within two updates, and a type the cache does not render queues nothing |
| `Editor: the gizmo drag writes the edited world matrix back into the scene` | a scene with a child under a parent that is rotated a quarter turn and scaled twice | the child's own world matrix is converted back to a local pose, a one-metre world delta and a four-metre world delta are converted for a child and for a second child, and a rotated child round-trips | the round trip rebuilds the same world matrix; a one-metre world drag moves the child one metre in world space at half a metre of the parent's units and keeps its scale; the second child moves four metres along world Z; the rotated child rebuilds the same world matrix |
| `Editor: the viewport renders the edit scene with the editor camera` | a GPU context, an initialised renderer, a project with the built-in cube and sun and a panel over it | three frames are rendered with no scene open, three with a cube in the scene, three again from four times as far back, a `Capture` at 320x200, and a `Capture` at 160x100 from an entity camera and from the editor camera | with no scene there is no image; the image is the size the panel measured and is not an empty clear; moving the camera back changes the pixels; a capture is exactly the size asked for and leaves the panel rendering at the size it measured; a named camera's frame differs from the editor camera's |
| `Editor: editor camera starts at the defaults of a new scene` | none | the default camera is read | the pose is the table's initial one, yaw 0 looks along -Z, the view is the inverse of the world transform and the projection maps the near plane to depth 1 |
| `Editor: editor camera clamps its state` | none | a pose outside every range is set, then settings outside their ranges are clamped | the pitch stops at ±89, the yaw wraps into [0, 360), the distance to its limits and the far plane stays above the near plane |
| `Editor: editor camera flies, orbits, pans and dollies` | none | one second of flying, a boosted second, a climb while pitched up, wheel notches while flying, a look past the pitch limit, an orbit, a pan and two dollies | the fly covers FlySpeed along the view, Shift multiplies it, E climbs along world up, the wheel scales the fly speed inside 0.1–200, the pitch stops at the limit, the orbit keeps the focal point and the distance, the pan moves the focal point by PanFactor per pixel per metre of distance, and a dolly keeps the focal point fixed |
| `Editor: editor camera focus animates over 0.2 seconds` | none | a 2 m box and a point box are focused, then input and SetPose interrupt a transition | the transition ends after 0.2 s at the bounding-sphere distance of the formula, a point frames as a one-metre box, and both interruptions cancel it |
| `Editor: a view transition moves the whole pose and any input ends it` | none | a `MoveTo` whose yaw is 340 degrees away the long way, a `FocusAt`, a `ResetView` and an `OrbitBy` during a transition | the yaw takes the short way round and the pose arrives exactly, `FocusAt` lands on the perspective angles around the box's centre, `ResetView` lands on the default pose, and a drag orbits at once and cancels the transition |
| `Editor: the orientation gizmo projects the axes, hit-tests them and maps them to views` | none | the axes at the default view and at nine other orientations, the disc's place in the image, a cursor over each end, the disc's middle, its rim and outside it, and one click per axis | the directions are unit vectors that match the camera's basis, an axis pointing at the viewer is drawn downwards, the disc sits 20 px from the top-right corner and stays on screen in a small image, each end and the label's rim answer as the table says and nothing outside does, and X, Z and Y ask for the right-hand, front and top views with the top keeping the yaw |
| `Editor: the viewport takes the wheel only while the pointer is over it` | none | the gate for hovered, focused, both, neither, and each with a text field typing elsewhere | the camera takes input when hovered or focused, the wheel only when hovered, and a text field in another panel takes both |
| `Editor: inspector draws and edits are undoable` | a scene with two tagged entities, one the other's parent, both panels over an ImGui frame | one frame is drawn; a field is edited on one entity, then on both through the selection | the frame reports no ImGui error; the single edit is one undoable entry that redoes, and the two-entity edit is one composite entry that undoes both |
| `Editor: play stop leaves edit scene unchanged` | an edit scene with physics and scripts, serialized | play runs 120 frames, then stops | the edit scene's JSON is identical |
| `Editor: autosave and recovery` | a dirty scene | the `FakeClock` advances 121 s; then a restart is simulated | the autosave file is written; recovery is offered and restores the scene |
| `Editor: an autosave record reads back and a foreign one is refused` | an `AutosaveRecord` and hand-built documents | `ToJson`, `FromJson`, `KeyFor`, `KeyOf` | The record round-trips through its JSON with the scene handle, the path, the time, the session id and the undo index; a document of another format or a version this build does not write is refused; a key is the scene handle in hex and `untitled` when there is none |
| `Editor: the recent projects list keeps the newest project first` | a scratch `$XDG_CONFIG_HOME` | `RememberProject`, `LoadRecentProjects`, `ForgetProject`, `SaveRecentProjects` | A missing file is an empty list, remembering moves a project to the front instead of duplicating it, entries that are not absolute `.bsproj` paths are dropped, forgetting removes one entry, the list is capped at ten with the newest kept, and a file this build cannot read is ignored and replaced by the next save |
| `Platform: the user data and config directories follow the environment` | a scratch directory as `$XDG_DATA_HOME` and `$XDG_CONFIG_HOME` | `GetUserDataDirectory`, `GetUserConfigDirectory` | Both follow the environment variables when they are set and fall back to `~/.local/share` and `~/.config` when they are empty |
| `Editor: project settings are written, undone and validated` | a headless editor with an open project | `SetProjectSettingsCommand` through the undo stack | The settings document leaves out Format, Version, Name and EngineVersion; a change reaches the `.bsproj` and the open project, undo and redo rewrite both, the description names what changed, the merge drops the identity fields, and a document the project file would reject is refused with the file and the project untouched |
| `Editor: the dotted paths the settings panel edits read and write nested values` | a plain JSON document with two nested objects | `GetJsonPath`, `WithJsonPath` | A path that is not there, or one that walks under a value, reads as null; a write replaces the value and creates the objects a new path needs; writing a section replaces it and drops its old values |
| `Editor: the physics collision matrix is written on both sides` | hand-built `Settings.Physics` documents, including section 13.4.1's `Ghosts` case | `ReadLayerNames`, `IsCollisionEnabled`, `WithCollisionPair` | A document with no `Collisions` collides everywhere and one whose layer has no entry still collides with a layer that does (section 7.9 symmetrises by union); turning a pair off writes both entries -- materialising a keyless layer's full list and keeping the layer's own names -- and turning it on restores both; an out-of-range index changes nothing |
| `Editor: the theme's base font size follows the editor settings` | a GPU context, a headless window and one ImGui context | `ImGuiLayer::SetFontSize` | The theme's `FontSizeBase` is the size the layer holds, a size outside 10-24 is clamped to the range of 10.7.1, and setting the size it already has changes nothing |
| `Editor: the session state round-trips through its file` | a plain `EditorState` and hand-built documents | `EditorState::ToJson`, `FromJson`, `EditorCameraSnapshot` | The document the editor writes reads back with the scene, the camera, the panels and the two flags; another format and a version this build does not write are refused; a document holding only Format and Version reads as the defaults |
| `Editor: a project reopens the scene and the panels it left open` | a headless editor with an open project and a second scene of its own | `CloseProject`, `OpenProject` | Closing writes `.basalt/EditorState.json` with the open scene, the closed panel and the camera's pose; reopening opens the remembered scene in place of the project's startup scene, restores the pose and re-closes the panel |
| `Editor: the unsaved-changes prompt answers once and is then gone` | a plain `UnsavedChangesPrompt` | `Request`, `IsShowing`, `AnswerWith`, `Dismiss` | A request shows it with the scene it names, a second request while it is up does not restart it, answering ends it and keeps the answer, and a later question starts from Pending again |
| `Editor: the keyboard shortcuts select, delete, redo and save` | a headless editor with two extra entities in its edit scene | `KeyPressedEvent`s: Ctrl+A, Delete, Ctrl+Z, Ctrl+Y, Ctrl+Shift+Z, Ctrl+S, F | Ctrl+A selects every entity, Delete removes the selection in one undoable entry and clears it, Ctrl+Z walks back, both Ctrl+Y and Ctrl+Shift+Z redo, Ctrl+S writes the scene and clears the dirty flag, and F starts a view transition — framing the selection at the perspective view, or returning to the default pose with nothing selected |
| `Editor: the console filters, collapses and clears the log it shows` | six records covering all five levels and three tags, held in a vector | the filters one at a time: a level off, every level off, a hidden tag, a search, Clear's sequence cut-off, Collapse | a record shows unless a filter hides it, Critical shows whatever the toolbar says, the search is a case-insensitive substring of the message or the tag, Clear hides everything up to a sequence, and Collapse merges *adjacent* records of one level, tag and message into one row with a count |
| `Renderer: an output size below the internal floor still recreates the frame` | a Vulkan device and a `SceneRenderer` at 64x48 | a frame, then `SetOutputSize(16, 16)` and another | both sizes share the floored internal size of §6.6.1, and the `Output` of the second frame is 16 by 16 rather than the first set's |
| `Renderer: a resize tells the pass hooks to rebuild their targets` | a Vulkan device and a `SceneRenderer` at 64x64 with one hook that owns a framebuffer over the frame's output | two frames, then `SetOutputSize(96, 64)` and two more | the hook is told once, with the new size, and its framebuffer is rebuilt over the output of the new texture set rather than the released one |
| `Editor: the entity menu creates the entities it names` | the fixture's project, its startup scene | one `CreateEntityCommand` per Entity menu item, a second Cube, a Cube created under the selected camera, then three undos | each kind makes an entity carrying the components its name promises (the built-in mesh and the lit material for a primitive, `DefaultSky` for a sky light, Camera + PostProcess for a camera, the silent clip and the default font where an asset is required), a created entity sits at its parent's origin and is its parent's child, a repeated name gets " 1", and the undos remove exactly as many entities as the menu made |
| `Editor: editor settings load, clamp and reset` | a temp directory with and without `.basalt/EditorSettings.json` | the defaults are read; a file is written, read back and read again with `AutosaveIntervalSeconds` 0; a foreign `Format` and an unparseable file are each written over a good one | the defaults are section 10.7.1's table; a written file round-trips, a value outside a range is clamped to it and `0` keeps meaning disabled; a foreign or unparseable file leaves the defaults in use with the file kept as `EditorSettings.json.bad` |
| `Editor: unsaved quit is refused without force` | a dirty scene | `editor.quit` is called without, then with `Force` | the first fails with `InvalidState` and the application is not asked to close; the second quits |
| `Editor: opening a project opens its startup scene` | a running editor over the `project.new` skeleton | the project's startup scene, the edit scene's handle and path are read; an entity is created and selected; `OpenScene` runs on the startup scene again; a null handle and a scene opened while playing are tried | the startup scene is the edit scene and its path is `Scenes/Main.scene`, with the starter camera and light in it; reopening it without `Force` is refused `InvalidState` because the scene is dirty, and with `Force` it replaces the scene, drops the unsaved entity and clears the selection; a null handle fails `NotFound` and opening while playing fails `InvalidState`; the clean scene quits without `Force` |
| `Editor: a new scene is created, saved and reloaded` | a running editor over the `project.new` skeleton | `NewScene` for `Default3D` and for `Empty`, a `.txt` path, a path that leaves `Assets/` and an existing path with and without `Overwrite`; an entity is added and `SaveScene` runs, then a save-as and `project.save` | the scene file and its `.meta` exist and the `.meta` names the handle the registry gave; the editor follows the new scene and `Default3D` brings the starter camera and sky light; a non-`.scene` path and `../` fail `ValidationFailed` and an existing scene fails `AlreadyExists`; `Empty` opens with no entities; the saved file holds the added entity under the scene's own name and reopens with it; a save-as gets a new handle and leaves the old file alone; `project.save` writes a dirty scene that has a path and reports it, and does not rewrite an unchanged `.bsproj` |
| `Editor: script test selection` | three test files, two of them sharing a prefix and two of them tagged | the filter `*`, an empty one, a glob over the shared prefix, an exact name and `tag:<Tag>` | an empty filter and `*` keep all three; `Alpha*` keeps both of the prefix's files, a name keeps one and nothing reorders them; a tag keeps the files carrying it and a tag no file carries keeps nothing |
| `Editor: script test result lines` | four hand-built results: a pass, a failure, a timeout and a file that never ran | `FormatTestLine` over each | `PASS name (n frames, s s)`, `FAIL name: message (n frames)`, `TIME` where the result is a timeout and `FAIL` where it is not, and `ERROR name` with one indented `path:line: message` under it for each script error |
| `Editor: script test JUnit report` | a summary of one pass, one failed assertion and one file that never ran, and a clean summary | `WriteJUnitReport` into a directory that does not exist yet | the directories are created and the file written: a suite holding the test, failure and error counts, one case per result carrying its name, file, time and frames, a `failure` for the failed assertion, an `error` for the file that never ran whose message and source come from its first script error, and `&` and `<` escaped |
| `Editor: script API coverage gate` | the process-wide registry with counting off | `ResetCounts`, then `CollectCoverageReport`, `WriteCoverageReport` and `FormatCoverageGate` | the report covers every entry the engine describes, sorted, with nothing covered while counting is off; the JSON names the format and the version; the gate fails listing the entries while anything is uncovered and says nothing when nothing is |
| `Editor: script test batch runs in the editor` | a headless editor over the `project.new` skeleton, given a passing and a failing `*.test.lua` | `RunScriptTests` with a report path of its own | one result per test, the failing one first in name order with its message and at least a frame, the passing one having run past the two frames it waited for, the report written into the directory it named, and afterwards the state is `Edit`, there is no runtime scene and the edit scene holds the entities it held before |
| `Editor: script test batch refuses an empty or unmatched selection` | the same editor with an empty `Tests` directory, and then one test file in it | a run with no test files, with a filter nothing matches, and with a filter that does match | no test files is `NotFound`, a filter that matches nothing is `ValidationFailed` naming the filter, and the filter that matches runs exactly the one test and passes |

**Rpc** (`Tests/Editor/Rpc/`). All rows are [Editor]. There is one test file per command namespace: `<Namespace>CommandsTests.cpp` for `Engine`, `Editor`, `Project`, `Scene`, `Entity`, `Component`, `Asset`, `Prefab`, `Script`, `Play`, `Input`, `Viewport`, `Selection`, `Log`, `Lua`, `Shaders`, `Events`, `Stats`, `Test`, `Export`, `Job` and `Batch`.

**For every command in [11-AgentControl.md §11.4](11-AgentControl.md) there are exactly two named test cases:**
- `Rpc: <method> succeeds`. Given the editor state the command needs, when a representative valid call is made, then the documented result fields and the resulting editor state are correct. For example, `Rpc: entity.create succeeds` checks that the entity exists with the given components and that the returned `ID` resolves.
- `Rpc: <method> rejects invalid params`. Given the same state, when a schema-invalid or semantically invalid call is made, then the exact error code the command documents for that case is returned (from the table in [11-AgentControl.md §11.3.5](11-AgentControl.md)). Commands without params send an unexpected extra field and expect `ValidationFailed`.

Cross-cutting tests:

| Test name | Given | When | Then |
|---|---|---|---|
| `Rpc: transport rejects missing token` | a running HTTP server | requests arrive with no `Authorization` header, a wrong token, a bad `Host` header, and an `Origin` header | the first two get 401; the last two get 403 |
| `Rpc: transport http errors` | a running HTTP server | requests use an unknown path, a non-POST method, an oversize body, and a non-JSON content type | they get 404, 405, 413 and 415 ([11-AgentControl.md §11.2.3](11-AgentControl.md)) |
| `Rpc: transport notifications and array batches` | a running HTTP server | a notification (no `id`) and a JSON-RPC array batch are sent | the notification gets 204 and is executed; the batch returns one response per request, in order |
| `Rpc: request timeout cancels queued request` [Editor] | a queue holding a request whose handler holds it for two seconds, and behind it one sent with `_timeoutMs: 1000` | the queue is ticked | the second is answered `-32007 Timeout` over the socket and its handler never runs; the next slice drops it from the queue. Needs the socket, because the `Cancelled` flag is set by the HTTP thread when its wait expires -- [11-AgentControl.md §11.2.4](11-AgentControl.md) |
| `Rpc: continuations complete over frames` | play mode running | `play.runFrames` with 30 frames is sent; in a second run, play stops while it is pending | the first responds after exactly 30 frames; the second returns `InvalidState` |
| `Rpc: pausing the agent queues everything and continuations still run` | "Pause agent" on | requests are sent, then the pause is turned off | none runs while paused; afterwards they run in FIFO order |
| `Rpc: entity and asset reference forms` | known entities in a parent/child pair and two assets, one of them the project's own | every `EntityRef` form (UUID, `{ID}`, `{Path}`, `{Name}`) is used on `component.get`, and every `AssetRef` form (handle, path, `engine://`) on `asset.info` and on an asset-typed field of a `Fields` object, singly and in a list | each form resolves to the entity or asset it names; an unknown reference is `NotFound` and names the field; a reference of the wrong kind for the field is `ValidationFailed` and changes nothing |
| `Rpc: transport handles concurrent clients` | 4 HTTP clients | each sends 100 `entity.create` calls | 400 entities exist; every response matches its request `id`; execution is FIFO by arrival |
| `Rpc: batch atomic rollback` | a scene | an atomic 3-step batch whose step 3 fails runs; then a batch containing a method not allowed in atomic batches | steps 1 and 2 are undone and the scene is byte-identical; the error data has `FailedIndex = 2`; the disallowed method is rejected before anything executes |
| `Rpc: batch ref substitution` | a batch whose step 2 uses `{"$ref": "0.ID"}` | it runs; then every `$ref` grammar case of [11-AgentControl.md §11.4.22](11-AgentControl.md) runs, including the error cases | the reference resolves to the entity created in step 0; each grammar case gives its documented result |
| `Rpc: mutations are undoable` | for each mutating method, a scene | the method is called, then `editor.undoTo` the previous index | the result includes `UndoIndex`, and the scene JSON returns to its previous state |
| `Rpc: play context writes are not undoable` | play mode running | `component.set` with `Context = Play` is called | nothing is added to `editor.history` |
| `Rpc: long requests are frame sliced` | a synthetic handler that takes 3 ms on the `FakeClock` | 500 such requests are queued | at most 3 run per frame (within the 8 ms budget), and all complete in FIFO order |
| `Rpc: schemas match registry` | the command registry | `engine.listCommands` is called | it returns every registered command, and every schema validates against the JSON Schema 2020-12 meta-schema |
| `Rpc: invalid params never reach the main thread` | a command with a params schema | one request is valid, one has an unknown parameter and an out-of-range value, one omits a required parameter | the first runs; the other two get `ValidationFailed` with one `data.Errors` entry per problem and the handler never runs |
| `Rpc: the editor serves its own command list` | a `HeadlessEditorFixture` editor | `engine.listCommands` is sent to the server the editor started for itself | every registered command comes back, every schema passes `CheckSchema`, and the running editor's registry is the one that answered |
| `Rpc: params schemas accept what they describe` | the schemas of [11-AgentControl.md §11.3.1](11-AgentControl.md) | each accepts what it describes and rejects what it must not | a UUID in upper case, a two-component `Vec3`, a zero `Quat`, an `AssetsPath` with `..` and a `perspective` where `Perspective` belongs are all refused |
| `Rpc: params validation names every problem at once` | a schema with four properties | params wrong in four of them, including an unknown parameter | four entries come back, each with the `Path` of the parameter it is about |
| `Rpc: schemas the engine cannot enforce are a test failure` | every schema the builders produce, and four broken ones | each is checked with `CheckSchema` | the built ones are clean; an unknown keyword, a `required` with no property, a pattern that does not compile and a non-boolean marker are each refused |
| `Rpc: engine.info succeeds` | a `HeadlessEditorFixture` editor | `engine.info` is sent | the engine and protocol versions, the build configuration, the platform, the headless and null-GPU flags, the GPU name and its Vulkan version, the open project's name and the play state come back |
| `Rpc: engine.ping succeeds` | a `HeadlessEditorFixture` editor | `engine.ping` is sent twice | both are answered with a `Frame` and a millisecond-resolution `Time`, and the second `Time` is not earlier than the first |
| `Rpc: engine.info rejects invalid params` | the same | `engine.info` is sent with an unknown parameter | `ValidationFailed` |
| `Rpc: engine.ping rejects invalid params` | the same | `engine.ping` is sent with an unknown parameter | `ValidationFailed` |
| `Rpc: editor.undo succeeds` | a running editor with three commands pushed | `editor.undo`, then `editor.redo` | each returns the `UndoIndex` it landed on and the description of the entry it took back or re-applied, and the third undo reports the description of the third entry, not of the one the cursor landed on |
| `Rpc: editor.undo rejects invalid params` | the same | `editor.undo` is sent with a parameter it does not have | `ValidationFailed` |
| `Rpc: editor.undo refuses when there is nothing to undo` | a clean editor | `editor.undo`, then `editor.redo` | both are `InvalidState`; neither crashes on an empty stack |
| `Rpc: editor.redo rejects invalid params` | the same | `editor.redo` is sent with a parameter it does not have | `ValidationFailed` |
| `Rpc: editor.undoTo succeeds` | the same | `editor.undoTo` to the index `editor.undo` reported, then to the base and to a future index | the first lands there and reports the description it undid; the base index is refused and an index above the current is `InvalidState` |
| `Rpc: editor.undoTo rejects invalid params` | the same | `editor.undoTo` with a negative index, with no index and with a non-integer | `ValidationFailed`, and the stack is untouched |
| `Rpc: editor.history succeeds` | the same | `editor.history` with the default limit, then with `Limit: 1` | entries come back newest first with the cursor's entry `Applied: true` and a redoable one above it `Applied: false` and its own index; the limit is honoured |
| `Rpc: editor.history rejects invalid params` | the same | `editor.history` with `Limit: 0` and with `Limit: 501` | `ValidationFailed` |
| `Rpc: editor.getState succeeds` | a running editor with one entity selected | `editor.getState` is sent | the play state, the open scene's handle, path and dirty flag, the selection in order and `AgentPaused` come back |
| `Rpc: editor.getState rejects invalid params` | the same | `editor.getState` is sent with a parameter it does not have | `ValidationFailed` |
| `Rpc: editor.setLogLevel succeeds` | a running editor | `editor.setLogLevel` sets `Warn`, then `Info` | each returns the level it replaced; an unknown level is `ValidationFailed` and the level is unchanged |
| `Rpc: editor.setLogLevel rejects invalid params` | the same | an unknown level and no level at all | `ValidationFailed` |
| `Rpc: editor.quit succeeds` | a running editor with a clean stack | `editor.quit` is sent, then `engine.ping` | the reply is `{Queued: true}`, the close flag is set within the frame and the server still answers the next request |
| `Rpc: editor.quit refuses to lose unsaved changes` | a dirty stack | `editor.quit` without `Force`, then with `Force` | the first is `InvalidState` naming the unsaved changes and nothing closes; the second sets the close flag |
| `Rpc: editor.quit rejects invalid params` | the same | a parameter the command does not have | `ValidationFailed` |
| `Rpc: project.info succeeds` | the fixture's project | `project.info` is sent | the name, path, directory, engine version, asset count, the startup scene with its handle in `BuildScenes`, the open scene and `RecoverableAutosaves` come back |
| `Rpc: project.info rejects invalid params` | the same | a parameter the command does not have | `ValidationFailed` |
| `Rpc: project.getSettings succeeds` | the same | with no section, then `Section: "Window"`, then `"Project"` | the whole document comes back with the defaults filled in and without the four identity fields; a section comes back as that section and nothing else; the `Project` section names its assets and `_paths` maps every handle it returned to its path |
| `Rpc: project.getSettings rejects invalid params` | the same | `Section: "Nonsense"` | `ValidationFailed` |
| `Rpc: project.setSettings succeeds` | the same | `GameVersion` is patched, undone with `editor.undo`, then `Settings.Window.Width` and `Settings.Window.Height` are patched one after the other | each patch is one undo entry and the value reads back from the file; the second nested patch keeps the first one's key, so the merge is recursive, and the undo restores what the patch replaced |
| `Rpc: project.setSettings rejects invalid params` | the same | a patch that is not an object, then a patch naming `Name` | `ValidationFailed` for both, and the project keeps its name: an agent cannot rename the file out from under the editor that has it open |
| `Rpc: project.new succeeds` | a `HeadlessEditorFixture` editor | `project.new` into an empty directory | the skeleton of [10-Editor.md §10.2.3](10-Editor.md) is on disk, the reply names the `.bsproj`, and it is the project the editor has open |
| `Rpc: project.new rejects invalid params` | the same | a name the pattern forbids, no directory, and a directory that is not empty | all three are `ValidationFailed` |
| `Rpc: project.open and project.close succeed` | the same | `project.close`, then `project.new` with `Open: false` and `project.open` on it | after `project.close` there is no project; opening the new one makes it the open one and the reply names it |
| `Rpc: project.open rejects invalid params` | the same | `project.open` with no path, then with a path that is not a project | `ValidationFailed`, then `NotFound` |
| `Rpc: project.save succeeds` | a running editor with a dirty scene that has a path | `project.save` is sent, then sent again | the first writes the scene and reports its path, and does **not** rewrite the unchanged `.bsproj`; the second writes nothing at all |
| `Rpc: project.save rejects invalid params` | the same | a `SaveAs` parameter | `ValidationFailed`: saving as a scene is `scene.save` |
| `Rpc: project.clearCache succeeds` | the fixture's imported project | `project.clearCache` is sent, then sent again | the cache directory is gone and `DeletedBytes` counts what it held; a second call deletes nothing and reports 0 rather than failing |
| `Rpc: project.clearCache rejects invalid params` | the same | a `Keep` parameter | `ValidationFailed`, and the cache is still there |
| `Rpc: selection.get succeeds` | a running editor with three entities | nothing is selected, then the editor selects all three itself | an empty list and a null `Active`; then all three in selection order with the last one active, which is how the hierarchy panel's selection is reported |
| `Rpc: selection.get rejects invalid params` | the same | a parameter the command does not have | `ValidationFailed` |
| `Rpc: selection.set succeeds` | the same | the selection is set by `{Name}`, then by `{Path}`, then by ID, then to empty | the reply is the selection the editor ended up with and the last entry becomes the active entity; nothing is added to the undo stack and the scene is not dirty, because selection is not undoable ([§11.4.13](11-AgentControl.md)) |
| `Rpc: selection.set rejects invalid params` | the same | `Entities` that is not an array, an `EntityRef` with two ways of naming the entity, and a string that is not a UUID | `ValidationFailed` for all three |
| `Rpc: selection.set reports what it could not resolve` | two entities named `Same` | a `{Name}` that matches nothing, an ID that is not an entity, and `{Name: "Same"}` | `NotFound`, `NotFound`, and `Ambiguous` whose `data.Candidates` names both entities with their paths; nothing is selected by any of the three |
| `Rpc: component.types succeeds` | a running editor | `component.types` is sent | every component the engine registers is listed with its fields, their types, defaults, ranges and enumerators; the components every entity has say `Removable: false`, and the ones only the engine writes are not listed at all |
| `Rpc: component.types rejects invalid params` | the same | a `Component` parameter | `ValidationFailed` |
| `Rpc: component.schema succeeds` | the same | `component.schema` for `Camera`, then for `ID`, then for a component that does not exist | the schema is an object with `additionalProperties: false` and nothing required, the enum field's values and the numeric field's range come from the descriptors, a read-only field carries `x-basalt-readonly`, the schema passes `CheckSchema`, and the last call is `NotFound` |
| `Rpc: component.schema rejects invalid params` | the same | `Component` that is a number, and no `Component` at all | `ValidationFailed` for both |
| `Rpc: component.add succeeds` | a running editor with one entity | `component.add` with `Fields`, then again with the component already present, then with no `Fields` | the first stores the named values on the entity and returns an `UndoIndex`; the second is `ValidationFailed`; the third adds the component at its defaults |
| `Rpc: component.add rejects invalid params` | the same | a component the engine does not have, a field the component does not have, and an entity that is not there | `NotFound`, `ValidationFailed`, `NotFound` -- and no component was added by any of the three |
| `Rpc: component.get succeeds` | an entity with a `Camera` | `component.get` for it, then for a component the entity does not have | every serialised field is reported, including the ones never written; the second is `NotFound` |
| `Rpc: component.get rejects invalid params` | the same | a `Context` that is not `Edit` or `Play`, an `Entity` that is not a UUID, and no `Component` | `ValidationFailed` for all three |
| `Rpc: component.remove succeeds` | an entity with two components | `component.remove` for one, then `UndoStack::Undo`; then for `Transform`, then for a component the entity never had | the named component is gone and the other is untouched, undo puts it back, `Transform` is `ValidationFailed`, and the absent one is `NotFound` |
| `Rpc: component.remove rejects invalid params` | a running editor with one entity | a component that does not exist, `Context: "Play"` outside play mode, and no parameters | `NotFound`, `InvalidState`, `ValidationFailed` |
| `Rpc: component.set succeeds` | an entity with a `Camera` | `component.set` naming two fields, then `UndoStack::Undo` | `Applied` holds both values, the component holds them too, the field that was not named keeps its value, and one undo restores both |
| `Rpc: component.set reports what it clamped` | an entity with a `Camera` | `component.set` with `FieldOfView: 5000` | `Clamped` is `["Camera.FieldOfView"]`, `Applied` says 179, and the component holds 179 |
| `Rpc: component.set rejects invalid params` | an entity with a `Camera` | no `Fields`, a read-only field of `ID`, a field the component does not have, and a component the entity does not have | `ValidationFailed`, `ValidationFailed`, `ValidationFailed`, `NotFound` |
| `Rpc: component.fitCollider succeeds` | an entity whose `Mesh` is the built-in capsule, with a box and a capsule collider | `component.fitCollider` | both colliders are in `Fitted`, the box's half-extents and the capsule's radius and half-height are the capsule's local bounds, one undo entry takes both back |
| `Rpc: component.fitCollider rejects invalid params` | entities with and without a `Mesh` | one with no `Mesh`, one with a `Mesh` and no collider, and no `Entity` | `NotFound`, `NotFound`, `ValidationFailed`; nothing was fitted |
| `Rpc: scene.new succeeds` | a running editor | `scene.new` for `Scenes/Level.scene` from the `Empty` template, then again without `Overwrite`, then with `Overwrite` | the file exists and its handle is 16 characters; the second is `ValidationFailed` and its message says `Overwrite`; the third replaces the file and keeps the same handle |
| `Rpc: scene.new rejects invalid params` | a running editor | a path with no `.scene`, no `Path`, and a template that is not one of the two | `ValidationFailed` each time, and no file was written |
| `Rpc: scene.open succeeds` | a running editor with a second scene file | `scene.open` by assets-relative path, then by handle | the scene the editor holds is the file's, `EntityCount` is what the file holds, and the handle names the same asset |
| `Rpc: scene.open rejects invalid params` | a running editor | a path nothing in the project names, a built-in mesh as the reference, and no `Scene` | `NotFound`, `ValidationFailed` (a wrong-type asset), `ValidationFailed` |
| `Rpc: scene.save succeeds` | a running editor with a scene of its own and one entity the file does not hold | `scene.save`, then a save-as | the first writes the entity -- the file on disk contains it -- and keeps the handle; the save-as writes a new file and its handle, and the editor follows it |
| `Rpc: scene.save rejects invalid params` | a running editor with two scene files | a save-as onto the existing file without `Overwrite`, then a path with no `.scene` | `ValidationFailed` for the first (the engine's `AlreadyExists`), `ValidationFailed` for the second |
| `Rpc: scene.info succeeds` | a running editor | `scene.info`, then `scene.setSettings` and `scene.info` again | the first reports the scene's name, entity count, handle and path, and a null `FixedDeltaTime`; the second reports the new gravity and the scene holds it too |
| `Rpc: scene.info rejects invalid params` | a running editor | a `Context` that is not `Edit` or `Play`, and `Play` in Edit | `ValidationFailed`, then `InvalidState` |
| `Rpc: scene.setSettings succeeds` | a running editor | a patch setting gravity and a fixed step, then one setting only the ambient colour, then a `null` fixed step, then an undo | the scene holds each patch on top of what it already had; the fixed step returns to the default; one undo takes the last one back |
| `Rpc: scene.setSettings rejects invalid params` | a running editor | a gravity outside §5.1.2's range, a fixed step outside [1/240, 1/20], and no `Patch` | `ValidationFailed` each time, and the scene's settings are untouched |
| `Rpc: scene.tree succeeds` | a running editor with a parent and one child | `scene.tree` under a named root, then with `Depth: 1` and `IncludeComponents: false`, then with no `Root` | the first lists the subtree with the entity's own components and not its `ID`/`Name`; the second stops at the root and reports `ChildCount` instead of `Children`; the third returns the scene's roots |
| `Rpc: scene.tree rejects invalid params` | a running editor | `Depth: 0`, `Depth: 65`, and a `Root` nothing in the scene is | `ValidationFailed`, `ValidationFailed`, `NotFound` |
| `Rpc: scene.query succeeds` | a running editor with three entities of its own, one with a `BoxCollider` and one with a `Mesh` | by component, by name glob with a `Limit`, by `Without`, and under a subtree | `Total` is 1 and `Truncated` is false for the first; the glob's `Total` counts everything and `Entities` is truncated; `Without` leaves the one entity with neither; a leaf's subtree is empty |
| `Rpc: scene.query rejects invalid params` | a running editor | an unknown component name, a `Limit` of 0, and an `Under` nothing in the scene is | `ValidationFailed`, `ValidationFailed`, `NotFound` |
| `Rpc: scene.dump succeeds` | a running editor with a parent and one child | `scene.dump` of the parent, then with `IncludeChildren: false` | the first returns §5.5's document with both entities and the scene's own `Name` and `Settings`; the second returns only the requested one |
| `Rpc: scene.dump rejects invalid params` | a running editor | an `Entities` entry that names no entity, and an `EntityRef` with two forms | `NotFound`, `ValidationFailed` |
| `Rpc: scene.raycast succeeds` | a running editor with a mesh entity | a ray down onto it, a ray that misses, and one shorter than the hit | the first hits at the surface with the mesh's normal and a positive distance; the second is `Hit: false` with nulls rather than zeros; the third misses because it is too short |
| `Rpc: scene.raycast rejects invalid params` | a running editor | a zero `Direction`, a `MaxDistance` of 0, and `Context: Play` | `ValidationFailed`, `ValidationFailed`, and `InvalidState` -- `Play` needs a physics subsystem with bodies in it |
| `Rpc: scene.recoverAutosave succeeds` | a running editor with an autosave file for its own scene | `scene.recoverAutosave` before the file exists, then after one is written | the first is `NotFound`; the second recovers, the scene holds the autosave's entities, it is dirty, and the autosave is gone -- so a second call is `NotFound` |
| `Rpc: scene.recoverAutosave rejects invalid params` | a running editor | a `Scene` nothing in the project names, and no `Scene` | `NotFound`, `ValidationFailed` |
| `Rpc: entity.create succeeds` | a running editor with its default scene | `entity.create` with a name, a `Transform` written through `EulerAngles` and a tag | the reply's ID and `Path`, no `Clamped`; the entity is in the edit scene tagged and turned 90 degrees about Y; one undo takes the whole create back |
| `Rpc: entity.create rejects invalid params` | a running editor | an unknown component, an unknown field, `Rotation` with `EulerAngles`, a `RigidBody` with a `CharacterController`, and a parent nothing is | `ValidationFailed` four times, `NotFound` for the parent, and the scene is unchanged |
| `Rpc: entity.createMany succeeds` | a running editor | a two-entry batch whose second entry parents to the first by `Key` | `IDs` in order, `Keys` naming the first entity, both entities in the scene with the child under the parent, and one undo entry for the batch |
| `Rpc: entity.createMany rejects invalid params` | a running editor | no `Entities`, an empty array, a forward `Key`, a duplicate `Key`, and an invalid entry in the middle | `ValidationFailed`, `ValidationFailed`, `NotFound`, `ValidationFailed`, and `ValidationFailed` whose `data.Errors[0].Path` is `Entities[1]` -- with nothing created |
| `Rpc: entity.destroy succeeds` | a running editor with a three-deep subtree | `entity.destroy` on its root | `Destroyed` counts the subtree, the scene lost three entities, and one undo brings the hierarchy back |
| `Rpc: entity.destroy rejects invalid params` | a running editor | an `Entity` nothing is, no `Entity`, and two forms of one reference | `NotFound`, `ValidationFailed`, `ValidationFailed` |
| `Rpc: entity.duplicate succeeds` | a running editor with an entity at z = 3 | `entity.duplicate` with `Count: 2` and an offset of 2 along Z | two IDs, two new entities at z = 5 and z = 7 as [10-Editor.md §10.4.2](10-Editor.md) says, and one undo |
| `Rpc: entity.duplicate rejects invalid params` | a running editor | an `Entity` nothing is, a `Count` of 0 and one of 1001 | `NotFound`, `ValidationFailed`, `ValidationFailed` |
| `Rpc: entity.get succeeds` | a running editor with a parent and a child that has a `BoxCollider` | `entity.get` with `IncludeWorld`, then with a component filter | the header fields, `Path`, `Children`, every field of every component with `EulerAngles` computed and no header inside `Components`, and `World`; the filter returns only what was asked for |
| `Rpc: entity.get rejects invalid params` | a running editor | an `Entity` nothing is, no `Entity`, and `Context: Play` with nothing playing | `NotFound`, `ValidationFailed`, `InvalidState` |
| `Rpc: entity.rename succeeds` | a running editor with "Old Name" | `entity.rename` to `New/Name` | the reply's `Path` is the normalised `New_Name`, the entity is named that, and one undo puts `Old Name` back |
| `Rpc: entity.rename rejects invalid params` | a running editor | an `Entity` nothing is, and an entity with no `Name` | `NotFound`, `ValidationFailed` |
| `Rpc: entity.setParent succeeds` | a running editor with a parent at x = 5 and a child at x = 1 | `entity.setParent` keeping the world pose, then to null | `Path` is `Frame/Floor` and the child's local translation gave up the parent's 5; null makes it a root again and `Path` is its own name |
| `Rpc: entity.setParent rejects invalid params` | a running editor | no `Parent`, a parent nothing is, and an entity as its own parent | `ValidationFailed`, `NotFound`, `ValidationFailed` |
| `Rpc: entity.setActive succeeds` | a running editor with an entity | `entity.setActive` false then true, then undo | `UndoIndex`, the entity reports itself inactive, active again, and inactive after the undo |
| `Rpc: entity.setActive rejects invalid params` | a running editor | an `Entity` nothing is, no `Active`, and a string where a bool belongs | `NotFound`, `ValidationFailed`, `ValidationFailed` |
| `Rpc: entity.setTag succeeds` | a running editor with an entity | `entity.setTag` "Static", then a `scene.query` by that tag, then an empty tag | the component holds the tag, the query finds exactly the one entity, and an empty tag clears it rather than naming the entity "Entity" |
| `Rpc: entity.setTag rejects invalid params` | a running editor | an `Entity` nothing is, a 65-character tag and no `Tag` | `NotFound`, `ValidationFailed`, `ValidationFailed` |
| `Rpc: job.status succeeds` | a running editor with a job of its own | `job.status` for it, then for a job nobody owns | the reply carries the kind, a live state, a progress in 0..1, the phase, a start time and a null end time; the unknown job is `NotFound` |
| `Rpc: job.status rejects invalid params` | a running editor | no `JobID`, then a `JobID` that is not a UUID | `ValidationFailed` both times, and no handler runs |
| `Rpc: job.wait succeeds` | a running editor with a job that finishes after three frames | `job.wait` for it, then for a job nobody owns | the first keeps the request open across the frames and answers `Succeeded` with the job's result and an end time; the second is `NotFound` |
| `Rpc: job.wait rejects invalid params` | a running editor | no `JobID`, then a `TimeoutMs` above 3600000 | `ValidationFailed` both times |
| `Rpc: job.wait times out and says what the job is doing` | a running editor with a job that never finishes | `job.wait` with `TimeoutMs: 1` | `Timeout` with `data.JobID` and a live `data.State`, and the job is still running afterwards -- a timed-out wait cancels nothing |
| `Rpc: job.cancel succeeds` | a running editor with a running test run and a queued export | `job.cancel` for the queued export, then for a job nobody owns | the export answers `Cancelled` and `job.status` agrees; the running test run is untouched; the unknown job is `NotFound` |
| `Rpc: job.cancel rejects invalid params` | a running editor | a `JobID` that is a number, then an unknown `Force` parameter | `ValidationFailed` both times |
| `Rpc: job.list succeeds` | a running editor with one live and one finished job | `job.list` with `IncludeFinished` true, then false | the first lists both without a `Result`; the second leaves out the finished one and keeps the live one |
| `Rpc: job.list rejects invalid params` | a running editor | `IncludeFinished` as the string `"yes"` | `ValidationFailed`, and no handler runs |
| `Rpc: asset.list succeeds` | a running editor with three materials in two folders | `asset.list` with no parameters, then by `Folder`, by `Materials/*`, by `Materials/**`, by a type nothing has, and with `IncludeEngine` | the first lists every project asset sorted by path with `Handle`/`Type`/`Loaded`/`Parent` present and no built-in; the folder reaches everything under it; `*` stops at the `/` and `**` does not; an empty result is not an error; the built-ins are in only when asked |
| `Rpc: asset.list rejects invalid params` | a running editor | `Type` as `"Widget"`, then `IncludeEngine` as the string `"true"` | `ValidationFailed` both times |
| `Rpc: asset.info succeeds` | a running editor with one material | `asset.info` by path, then by handle | the same asset both times, with `ImporterVersion`, `Settings`, `SubAssets`, `Dependencies`, `Dependents`, `Loaded`, an `ImportStatus` of the three spellings and a null `ImportError` |
| `Rpc: asset.info rejects invalid params` | a running editor | no `Asset`, then a path in no project | `ValidationFailed`, then `NotFound` -- a reference that resolves to nothing is not a bad request |
| `Rpc: asset.getData succeeds` | a running editor with a material that names one field | `asset.getData` | `Data` carries `Format`, `Version` and every field the file omitted at its default |
| `Rpc: asset.getData rejects invalid params` | a running editor | no `Asset`, an unknown path, then a built-in mesh | `ValidationFailed`, `NotFound`, then `ValidationFailed`: only a Material, a Prefab or a Scene has content to read |
| `Rpc: asset.thumbnail succeeds` | a running editor with a texture copied into `Assets/` | `asset.thumbnail` | a `PngPath` that is absolute and exists on disk |
| `Rpc: asset.thumbnail rejects invalid params` | a running editor | no `Asset`, an unknown path, then a `Size` of 8 | `ValidationFailed`, `NotFound`, then `ValidationFailed` -- §11.4.7 bounds `Size` at 32 to 1024 |
| `Rpc: asset.refresh succeeds` | a running editor | a file copied into `Assets/` behind the editor's back, then a refresh with `Wait`, then two refreshes with nothing to do | the four lists, nothing failed, the asset `Ok`, and two settled answers with nothing added or changed |
| `Rpc: asset.refresh rejects invalid params` | a running editor | `Wait` as a string | `ValidationFailed` -- §11.4.7 types it a boolean |
| `Rpc: asset.import succeeds` | a running editor | an outside file imported into `Textures` | a `JobID` whose job succeeds with `{ Handle, Path, Type, SubAssets }`, the file and its `.meta` in the project, and the asset `Ok` |
| `Rpc: asset.import rejects invalid params` | a running editor | a missing source, a `.txt`, then an existing target with and without `Overwrite` | `NotFound`, `ValidationFailed`, then `ValidationFailed` and a job that keeps the handle -- §11.4.7 keeps identity across an overwrite |
| `Rpc: asset.reimport succeeds` | a running editor | an imported asset reimported with `Settings` | a job that succeeds, and `asset.info` reads the merged setting back |
| `Rpc: asset.reimport rejects invalid params` | a running editor | no `Asset`, an unknown path, then a `Settings` that is not an object | `ValidationFailed`, `NotFound`, then `ValidationFailed` |
| `Rpc: asset.create succeeds` | a running editor | a material with one field, then the same call twice, then a folder, then a prefab | a handle and a file on disk, `ValidationFailed` then the same handle when forced, a folder whose `Handle` is null, then `InvalidState` -- §11.3.5 maps the engine's `Unsupported` |
| `Rpc: asset.create rejects invalid params` | a running editor | no `Path`, no `Type`, `Type` of `"Widget"`, then a path outside `Assets/` | `ValidationFailed` every time, and nothing written outside the project |
| `Rpc: asset.setData succeeds` | a running editor with one material | a patch, then `editor.undo`, then a full document, then both at once | the patched value, the previous value after the undo, and `ValidationFailed` for `Data` and `Patch` together -- §11.4.7 makes them mutually exclusive |
| `Rpc: asset.setData rejects invalid params` | a running editor | no `Asset`, an unknown path, then neither `Data` nor `Patch` | `ValidationFailed`, `NotFound`, then `ValidationFailed` |
| `Rpc: asset.move succeeds` | a running editor with two materials | a file into a folder that does not exist yet, then a folder, then a move onto another asset | the file and its `.meta` moved with the handle intact, the folder's assets still resolving, and `ValidationFailed` for the taken target |
| `Rpc: asset.move rejects invalid params` | a running editor | no `NewPath`, then a reference in no project | `ValidationFailed`, then `NotFound` |
| `Rpc: asset.delete succeeds` | a running editor with one material | `asset.delete`, then the same call again | the file and its `.meta` gone from the project, and a second delete is not a success |
| `Rpc: asset.delete rejects invalid params` | a running editor | no `Asset`, then a reference in no project | `ValidationFailed`, then `NotFound` |
| `Rpc: play.start succeeds` | a running editor with an open project | `play.start` with `StartPaused`, then `play.stop` | the context is playing and paused, then Edit with the state restored |
| `Rpc: play.state reports the session` | a running editor | `play.state`, a start, `play.step` of 5, `play.state`, a stop | Edit at frame 0 with a scale of 1, then Paused at frame 5 with `FramesRun` 5 and no script errors |
| `Rpc: play.setTimeScale reports the previous scale` | a running editor with a session | `play.setTimeScale` to 4, then `play.state` | `Previous` 1, and the state reports 4 |
| `Rpc: play rejects invalid params` | a running editor | the session commands with no session, `Frames` 0, a scale over 100, then `play.waitUntil` | every one is rejected: a session command without a session, a range the schema bounds, and `Unsupported` for the chunk |
| `Rpc: input.key succeeds` | a running editor with a session | a `Tap`, a run of frames, a `Press`, a step, then a `Release` | each answers with the frame it applies at, the frames run, and the scheduled releases are all injected |
| `Rpc: input.mouse and input.gamepad succeed` | a running editor with a session | a position, a tapped button, a scroll, a gamepad axis and a pressed button | every one answers with the frame it applies at |
| `Rpc: input.sequence succeeds` | a running editor with a session | two steps at frames 0 and 4 with `Advance` | `FirstFrame` 1 and `LastFrame` 5, and nothing left pending once the last step has been simulated |
| `Rpc: input rejects invalid params` | a running editor with a session | no params, an unknown key or action, a bad `Mode`, `Frames` over 100000, a mouse call with nothing in it, an axis with no value, an empty step list | every one is rejected |
| `Rpc: log.poll succeeds` | a running editor | `log.poll` at Warn, at every level, again from the answer's `Next`, then `log.clear` and a poll again | the filtered records carry the record's fields, the second poll is empty, and Clear hides nothing the log itself lost |
| `Rpc: events.poll succeeds` | a running editor | an empty poll, a play session, a poll for `PlayStateChanged`, then one for a type nobody published | the session published Edit→Playing and back, the filtered poll carries the data of each, and an unasked-for type is absent |
| `Rpc: stats.get succeeds` | a running editor | `stats.get` | the frame counters, the entity count, no bodies and no Lua memory, and the loaded asset and job counts |
| `Rpc: observation rejects invalid params` | a running editor | a `Limit` out of range, a negative `After`, an unknown level or event type, and a parameter no schema has | every one is rejected before a handler runs |
| `Rpc: viewport camera succeeds` | a running editor | `viewport.getCamera`, a pose through `viewport.setCamera`, another get, a `Target` look, a `viewport.focus` on an entity and a `viewport.setDebugView` | the pose comes back as it went in, the target places the camera, the focus frames the entity and the debug view sticks |
| `Rpc: viewport screenshot writes a PNG at the size asked for` | a running editor with a scene holding a camera | `viewport.screenshot` at 64x48 from the editor camera with `ReturnBase64`, then `"Game"`, then an entity named by its UUID, then one with no `Path`, then one whose `Path` is not a `.png` | the answer names the PNG and the frame it was taken on, the file on disk is a PNG whose IHDR is 64 by 48, the bytes come back too, all three cameras answer, a shot with no path lands in `.basalt/screenshots`, and a name that lies about its format is refused |
| `Rpc: viewport pick answers with the entity under a pixel` | a running editor and the editor camera in front of a cube | a `viewport.pick` at the middle of a 1280x720 view, one at a corner, and the same view at 64x36 | the middle answers with the cube's UUID, the corner answers `null`, and the smaller view answers the same cube (§11.4.12) |
| `Rpc: viewport captureSequence captures a PNG every Nth frame` | a running editor with a paused session | `viewport.captureSequence` with 6 frames and `Every` 2 at 32x24, then a ratio of 600 | three PNGs come back, each a PNG on disk in `.basalt/screenshots` and named in order, six frames were run, and the ratio past 120 pictures is refused |
| `Rpc: viewport captureRenderDoc is deferred until the API loader lands` | a running editor | `viewport.captureRenderDoc` | `InvalidState` with `data.Reason` `RenderDocNotLoaded`, as §11.4.12's note says until there is a loader for the in-app API |
| `Rpc: prefab.create succeeds` | a running editor with an authored entity | `prefab.create` for `Prefabs/Block.prefab`, then again without `Overwrite` | the file exists, its handle is 16 characters and the entity now names it; the second is `ValidationFailed` and says `Overwrite` |
| `Rpc: prefab.create rejects invalid params` | a running editor | a path with no `.prefab`, no `Entities`, and an entity that does not exist | `ValidationFailed` each time and no file was written |
| `Rpc: prefab.instantiate succeeds` | a prefab in the project | `prefab.instantiate` with a translation and a name | the instance exists, is one entity, and carries the name and the translation |
| `Rpc: prefab.instantiate rejects invalid params` | a running editor | `Rotation` and `EulerAngles` together, a path that is not in the project, and a built-in mesh as the reference | `ValidationFailed`, `NotFound`, `ValidationFailed` |
| `Rpc: prefab.applyOverrides succeeds` | a prefab instance with a field changed on it | `prefab.applyOverrides`, then `UndoStack::Undo` | the prefab carries the new value, the instance has no claim left, and one undo restores the previous document |
| `Rpc: prefab.applyOverrides rejects invalid params` | a running editor | no `Entity`, an unknown field name, and an entity that is not an instance | `ValidationFailed` each time |
| `Rpc: prefab.revertOverrides succeeds` | a prefab instance with a field changed on it | `prefab.revertOverrides`, then `UndoStack::Undo` | the claim is gone and the instance is back on the prefab's value; one undo gives the claim back |
| `Rpc: prefab.revertOverrides rejects invalid params` | a running editor | no `Entity` and an entity that is not an instance | `ValidationFailed` each time |
| `Rpc: prefab.unpack succeeds` | a prefab instance | `prefab.unpack`, then `UndoStack::Undo` | no entity in the subtree carries a `PrefabComponent`; one undo puts it back |
| `Rpc: prefab.unpack rejects invalid params` | a running editor | no `Entity` and an entity that is not an instance | `ValidationFailed` each time |
| `Rpc: viewport rejects invalid params` | a running editor | a `viewport.focus` with no entity, a `viewport.setDebugView` with none or with a name that is not a debug view, a pitch past the camera's own limit, a `viewport.pick` with no pixel and with a pixel outside the view it named, a `viewport.captureSequence` outside a session, and a parameter no schema has | every one is rejected before a handler runs |
| `Rpc: batch atomic rollback` | a running editor | a batch with an unknown inner method, one whose third request has params the inner schema refuses, a batch containing `batch`, and a batch that succeeds | the first two leave the scene exactly as it was and name the request that failed, the nested one never runs, and a good batch runs every request in one frame and names its undo index |
| `Rpc: batch ref substitution` | a running editor | a batch that creates an entity and adds a component to it through `{"$ref": "0.ID"}`, then a forward reference and a path that resolves to nothing | the component lands on the entity the first request made, and both bad references are refused with the path named |
| `Rpc: export.validate succeeds` | a running editor on a fresh project | `export.validate` | `Ok` is true exactly when `Errors` is empty, the messages carry all four fields of an `ExportMessage`, and a project with no icon and no company warns |
| `Rpc: export.validate rejects invalid params` | a running editor | `export.validate` with a parameter §11.4.20 does not define | `ValidationFailed`, and the handler never runs |
| `Rpc: export.build exports the project as a job` | a running editor on a template project and a runtime directory of the editor's version | `export.build` with `SmokeTestFrames: 0`, then `job.wait` | the command answers a `JobID`, the job succeeds, its `Result` is §12.2's `ExportResult` with `SmokeTest.Ran` false, the package is on disk and no staging directory is left; a parameter §11.4.20 does not define is `ValidationFailed` |

| `Editor: creating an entity under a parent puts it there` | the command fixture's scene | `CreateEntityCommand` with a parent | the entity is under that parent with its own local transform, and undo takes it away |
| `Rpc: every namespace rejects invalid params` | every command in a running editor's registry | each is sent with one unknown parameter | every one answers `ValidationFailed`, and no handler runs -- which is why `editor.quit` can be in this list |

**Jobs** (`Tests/Editor/Jobs/`). All rows are [Editor]. These are [11-AgentControl.md §11.6](11-AgentControl.md)'s own rules, on the registry rather than through a command: a command would put the params plumbing in front of every assertion.

| Test name | Given | When | Then |
|---|---|---|---|
| `Jobs: a job runs its steps and reports its progress` | a job of three steps | it is submitted and ticked three times | it is `Queued` before the first tick and `Running` after it, its progress is the steps done over the total, and on the third it succeeds with its result, a progress of 1 and an end time; a finished job is still findable and out of the running count |
| `Jobs: a failed job keeps its error` | a job whose step fails | it is ticked | it is `Failed` with the step's `JobFailed` error and no result |
| `Jobs: four imports run at once and the fifth waits` | five import and reimport jobs | they are ticked | four run and the fifth stays `Queued`; when one finishes the fifth starts on the next tick |
| `Jobs: a test run and an export wait for each other` | four imports, a test run and an export | they are ticked | the imports and the test run start -- imports do not hold a test run up -- while the export waits; once the test run finishes the export starts on the next tick |
| `Jobs: cancelling a running job waits for the step in progress` | a running job | it is cancelled | the cancel flag is set and the job stays `Running` until its step checks the flag, then it retires; cancelling twice is not an error |
| `Jobs: a queued job is cancelled at once` | a queued export behind a running test run | it is cancelled | it is `Cancelled` at once with an end time and its step never ran; cancelling a finished job returns its state unchanged; an unknown id is refused |
| `Jobs: the hundred finished jobs are kept` | 120 finished jobs | the registry is read | the oldest are gone, the newest are kept, exactly 100 remain, and each finish notified the listener once |
| `Jobs: closing the editor cancels everything it owns` | a running import and a queued export | `CancelAll` is called | no job is left to find, nothing is queued and no cancel flag is readable |
| `Jobs: a job's phase and progress are what the wire reports` | an export job | its phase is set twice and it finishes | the phase is what it was set to, and a finished job reports a progress of 1 |

**Enginectl** (`Tests/Editor/Enginectl/`). All rows are [Editor].

| Test name | Given | When | Then |
|---|---|---|---|
| `Enginectl: argument parsing maps to requests` | the CLI parser, with no server | `basaltctl entity create --Name Block --Components '<json>'` and a flag of every schema type are parsed, `screenshot`'s `--camera`/`--size`/`--out`/`--debug-view` and two sizes the command would refuse | each produces the expected JSON-RPC request; a camera becomes the name, the path, the entity name or the UUID the schema wants; a bad size is a usage error; a `screenshot` with no flags sends no parameters at all |
| `Enginectl: exit codes` | a headless editor; then none | a successful call, `screenshot --size 96x64 --out <file>`, a size of 4x4, an RPC error, a usage error and a call with no running editor are made | the exit codes are 0, 1, 2 and 3; the PNG the CLI asked for is on disk at the size asked for |
| `Enginectl: mcp tools list matches registry` | `basaltctl mcp` against a headless editor | `tools/list` is requested | the tools are `engine_<namespace>_<verb>` for every registered command, with identical schemas |
| `Enginectl: mcp call round trip` | `basaltctl mcp` against a headless editor | `tools/call` for `engine_entity_create`, an invalid call, the screenshot tool, and `resources/read` for the agent guide | the entity is created; the invalid call returns `isError: true`; the screenshot returns image content; the guide is returned |
| `Enginectl: mcp protocol revisions` | `basaltctl mcp` | `initialize` is sent with each protocol revision listed in [11-AgentControl.md §11.5.6](11-AgentControl.md) | each handshake succeeds and reports the negotiated revision |
| `Enginectl: endpoint discovery and start` | fake connection-info files and `BasaltStubEditor` (`Tests/Editor/Enginectl/StubEditor.cpp`) | discovery runs over a live, stale and foreign-protocol file; an MCP session's first request runs with no editor; `start` runs against a stub that becomes ready, one that dies first, one that never becomes ready and an editor that cannot be spawned; `stop` runs against one that quits and one that hangs | discovery follows the documented order; the MCP session starts the editor and its one command becomes a tool; `start` returns `engine.info` on readiness, reports the dead child's log tail, times out and kills, and is exit 3 when the editor cannot be started; `stop` reports a hang without `--kill` and terminates with it |
| `Enginectl: tetris workflow` [Slow] | a headless editor and a fresh project, with the Tetris sample's own sources read off disk | the steps of [11-AgentControl.md §11.8](11-AgentControl.md) run through the RPC commands: the settings patch, `script.write`, the game entity, a deterministic play session, `test.run`, and an export | the game's five tests pass and the packaged game's smoke test passes. Steps 3 and 4 -- one material per piece colour and a Block prefab -- are not run: they belong to a Tetris drawn with meshes, and the sample draws itself with the immediate-mode overlay, so it reads neither

**Export** (`Tests/Editor/Export/`)

| Test name | Given | When | Then |
|---|---|---|---|
| `Project: the game manifest reads back what was written` [Unit] | the manifest of 12-Export.md §12.4's example | `ParseGameManifest` reads it | every field comes back as written, `Input.Actions` verbatim |
| `Project: a manifest without the optional sections keeps its defaults` [Unit] | a manifest with only the required keys | `ParseGameManifest` reads it | every section keeps the documented default and the window title is the project name |
| `Project: the game manifest refuses what it cannot use` [Unit] | the example with one key broken at a time | `ParseGameManifest` reads it | each is `ValidationFailed` naming the JSON path, and nothing is clamped or repaired |
| `Export: the default icon resamples for every platform` [Editor] | `Basalt/Resources/Branding/DefaultIcon.png` | `BuildIconSet` runs on it | the seven Windows PNGs are 16, 24, 32, 48, 64, 128 and 256 px, the `.icns` header's length is the file's own size and its eleven entries are §12.3.4's types and sizes in order, and the Linux icon is 256 x 256 |
| `Export: an icon that is not square is refused` [Editor] | a file that is not a PNG | `BuildIconSet` runs on it | it fails with `ValidationFailed` rather than writing an icon |
| `Export: the Linux layout launches the game from its own folder` [Editor] | a runtime directory with the files of §12.3.3 | `WriteLinuxLayout` runs | `<Name>` and `<Name>.sh` are 0755, the launcher runs the executable beside it, the paks and the manifest are the cooked bytes and `<Name>.png` is 256 x 256 |
| `Export: the macOS layout builds the bundle of section 12.3.2` [Editor] | a runtime directory with the files of §12.3.2 | `WriteMacOsLayout` runs | the bundle holds the executable, both loader libraries, the rewritten ICD manifest, `Info.plist`, `AppIcon.icns` and the cooked payload |
| `Export: the exporter lays out the folder the game runs from` [Editor] | the FeatureTest project, cooked inputs in a directory and a runtime directory of the editor's version | `Exporter::LayoutPackage` runs | the package folder is `<OutputDirectory>/<Name>`, holds the runtime, the cooked `game.json` and the default 256 px icon, and a runtime directory of another version is refused with `VersionUnsupported` |
| `Export: a bundle name Apple and XML both complain about is written correctly` [Editor] | a name of 26 characters holding an `&` | `WriteMacOsLayout` runs | `CFBundleName` is the first 15 characters escaped, `CFBundleDisplayName` keeps all of it, no raw `&` is in the plist and the executable keeps the whole name |
| `Export: a packaged game that runs clean passes its smoke test` [Editor] | a stand-in runtime that prints `SMOKE TEST PASSED frames=300 seconds=1.25`, writes 300 log lines and exits 0 | `RunSmokeTest` runs it | the result `Ran` and `Passed`, exit code 0, 300 frames, the line as `Summary` and the last 200 log lines as `LogTail` |
| `Export: a smoke test that fails says why` [Editor] | a runtime that prints the FAILED line and exits 1, one that crashes before printing anything, and a run that never ends | `RunSmokeTest` and `RunProcess` run them | the FAILED line is the `Summary` with `Passed` false, a crash reports exit 139 and `"the runtime produced no smoke test result (exit 139)"`, `SmokeTestTimeout` is `max(60 s, frames x 0.2 s)` and an overrun is killed well inside its deadline |
| `Export: a signing command runs against the staged package` [Editor] | a project export setting, a staging directory and a recorder script | `RunSigningCommand` runs | an empty command does nothing, a command that succeeds sees the absolute staging path as its last argument, and one that exits 3 fails with `"Signing command failed (exit 3): boom"` |
| `Export: validate reports missing assets` [Editor] | a scene referencing a deleted asset | `export.validate` runs | the asset is listed as an error |
| `Export: validate reports the project rules` [Editor] | a fresh project, then one with a second build scene | `export.validate` runs | the startup scene is not reported as never loaded, a second build scene no script names is `W002` and names the scene, and the missing icon and company are `W004` and `W006` |
| `Export: the game manifest describes the project` [Editor] | the FeatureTest project is exported | `CookPaks` runs | `game.json` carries the project's name, identifier and scenes as assets-relative paths, the mount order `Basalt.pak` then the game pak, the documented defaults for every settings section it did not set, and none of the editor's own `Test`/`Export` settings |
| `Export: pak is byte identical across runs` [Slow] | the FeatureTest project | it is exported twice | the `.pak` files have the same SHA-256 |
| `Export: feature test smoke test passes` [Slow] | the FeatureTest project | it is exported | the exported runtime's 300-frame smoke test exits 0 |
| `Export: sample games smoke test passes` [Slow] | every directory under `Tests/Projects/Samples/`, each copied into the editor's own temp directory | each is exported and its packaged game runs 120 frames | each export produces an executable, cooks a non-empty package and answers 0; one failing sample is reported by name and the loop carries on, and an empty `Samples/` fails the case rather than passing it |
| `Export: dist runtime has no editor symbols` [Slow] | a linker map, and the real `build/dist/bin/BasaltRuntime.map` when this tree has built the `dist` preset | `Tools/check_dist_symbols.py` runs on each | a map of runtime symbols exits 0; a map with `ImGui` or `RpcServer` lines exits 1 and names them; the real map exits 0. The Dist build in CI runs before this label, so on CI the third subcase is a real Dist runtime |
| `Export: the macOS layout builds the bundle of section 12.3.2` | a layout whose package path is a `.app` | the layout is written | every file of [12-Export.md §12.3](12-Export.md) is there: `Contents/MacOS/<Name>` and the launcher are 0755, the loader and MoltenVK are in `Contents/Frameworks`, the ICD manifest names the loader relatively, `Info.plist` carries the bundle identifier and `NSHighResolutionCapable`, and `AppIcon.icns` is whole. The test writes files and signs nothing, so it runs everywhere and is not Slow; `codesign --verify` is what a real macOS run adds |

**FeatureTest** (`Tests/Editor/FeatureTest/`)

| Test name | Given | When | Then |
|---|---|---|---|
| `FeatureTest: every component present with non-default fields` [Editor] | `AllFeatures.scene` | the component coverage gate (§13.6.2) runs | it passes |
| `FeatureTest: scene round-trips` [Editor] | `AllFeatures.scene` | it is loaded and saved to a temp file | the copy is byte-identical to the committed file |
| `FeatureTest: goldens` [Editor] | `AllFeatures.scene` | every `Cam_*` camera (§13.4.2) is captured per §13.5.2 | each matches golden `FeatureTest_<CameraName>` |

## 13.4 The FeatureTest project (every feature, every API)

Location: `Tests/Projects/FeatureTest/FeatureTest.bsproj`. It is a normal game project ([10-Editor.md §10.2](10-Editor.md)), opened, tested and exported with the normal tools.

### 13.4.1 Project settings (non-default where possible)

- **Scenes:** `StartupScene` is `Scenes/AllFeatures.scene`. `BuildScenes` is `Scenes/AllFeatures.scene` and `Scenes/Secondary.scene`.
- **Input actions:**
  - `MoveLeft`: A, Left, or gamepad axis `LeftX < −0.5`
  - `MoveRight`: D, Right, or gamepad axis `LeftX > 0.5`
  - `Jump`: Space, or gamepad A
  - `Fire`: left mouse button, or gamepad axis `RightTrigger > 0.5`
  - `Pause`: Escape
- **Physics:**
  - gravity (0, −9.81, 0), fixed rate 60 Hz, max substeps 5;
  - layers `Default`, `Static`, `Characters`, `Ghosts`, `Projectiles`;
  - collision matrix: `Ghosts` collides only with `Static`; every other pair collides.
- **Rendering:** quality `Medium`.
- **Audio:** `Music` group volume 0.7.
- **Tests:** test seed 1234.

### 13.4.2 Entity list of `Scenes/AllFeatures.scene`

Children are shown indented under their parent. Fields not listed keep their defaults. Positions are in metres and angles in degrees. Each zone sits at its own X offset, so each golden camera frames one zone.

| Entity | Components (key non-default values) |
|---|---|
| **Main Camera** | Transform (0, 6, 22), pitch −12; Camera (Perspective, FieldOfView 55, NearClip 0.2, FarClip 500, Primary); PostProcess (Exposure Manual, ManualExposure 0.5, ExposureCompensation 0.25, AdaptationSpeed 2.0, BloomIntensity 0.06, AORadius 0.75, AOIntensity 1.2, Tonemapper ACES, AntiAliasing FXAA, Vignette 0.2); AudioListener |
| **Sun** | Transform rotation (pitch −50, yaw 30); DirectionalLight (Color (1, 0.96, 0.9), Intensity 4, ShadowDistance 150, CascadeCount 4, LightSize 0.03, ShadowBias 0.003, NormalBias 0.6) |
| **Sky** | SkyLight (Environment `HDRIs/TestStudio_1k.hdr`, Intensity 0.8, Rotation 45, ShowSkybox, SkyboxBlur 0.1) |
| **Ground** | Transform scale (200, 1, 200); Mesh (Mesh `engine://Meshes/Plane`, Materials [`Materials/Ground.mat`]); BoxCollider (HalfExtents (0.5, 0.01, 0.5), Friction 0.8); RigidBody (Static, Layer `Static`) |
| **MaterialGrid** (x = −40) | Transform only |
| &nbsp;&nbsp;`Sphere_M<m>_R<r>` ×25 | m, r ∈ {0, 25, 50, 75, 100} (percent). Mesh (`engine://Meshes/Sphere`, material `Materials/Grid/M<m>_R<r>.mat` with Metallic m/100 and Roughness max(r/100, 0.045)) |
| &nbsp;&nbsp;`Mat_Emissive` | cube, material Emissive (4, 1, 0.2), EmissiveStrength 2 |
| &nbsp;&nbsp;`Mat_Unlit` | cube, material Shading Unlit |
| &nbsp;&nbsp;`Mat_Mask` | quad, material AlphaMode Mask, AlphaCutoff 0.4, BaseColorMap `Textures/Checker_256.png` (alpha 0 in the dark squares) |
| &nbsp;&nbsp;`Mat_Blend` | cube, material AlphaMode Blend, BaseColor alpha 0.5 |
| &nbsp;&nbsp;`Mat_DoubleSided` | quad, material DoubleSided |
| &nbsp;&nbsp;`Mat_UVTransform` | cube, material UVScale (3, 3), UVRotation 30, UVOffset (0.1, 0.2) |
| &nbsp;&nbsp;`Mat_NormalMapped` | cube, material NormalMap set, NormalScale 0.8 |
| &nbsp;&nbsp;`Mat_Occlusion` | cube, material OcclusionMap set, OcclusionStrength 0.8 |
| **Models** (x = −20) | Transform only |
| &nbsp;&nbsp;`DamagedHelmet` | instance of the prefab generated from `Models/DamagedHelmet.glb`; Transform (0, 1.5, 0) (an override) |
| &nbsp;&nbsp;`AlphaBlendModeTest`, `NormalTangentMirrorTest`, `TextureTransformTest` | instances of the sample models' generated prefabs |
| **Lights** (x = 0) | Transform only |
| &nbsp;&nbsp;`Spot_Shadowed` | SpotLight (Color (1, 0.8, 0.6), Intensity 30, Range 20, InnerAngle 15, OuterAngle 25, SourceRadius 0.1, CastShadows) |
| &nbsp;&nbsp;`Point_Shadowed` | PointLight (Color (0.6, 0.8, 1), Intensity 20, Range 8, SourceRadius 0.08, CastShadows) |
| &nbsp;&nbsp;`Point_Plain` | PointLight (Color (1, 0.2, 0.2), Intensity 5, Range 4) |
| &nbsp;&nbsp;`ShadowCasters` | 6 cubes at heights 0.5–4 m. Child `NoCast` has `Mesh.CastShadows = false`; child `NoReceive` has `Mesh.ReceiveShadows = false`. |
| **AOStairs** (x = 15) | 8 stair cubes, plus a corner made of 3 wall cubes (for the AO and GTAO goldens) |
| **Physics** (x = 30) | Transform only |
| &nbsp;&nbsp;`BoxStack` → `Box_0` … `Box_4` | each box: Tag `Stack`; Mesh Cube; RigidBody (Dynamic, Mass 2, LinearDamping 0.1, AngularDamping 0.1); BoxCollider (Friction 0.6, Restitution 0.1, Density 500) |
| &nbsp;&nbsp;`Ball` | Mesh Sphere, scale 0.8; RigidBody (Dynamic, Mass 1, ContinuousDetection, InitialLinearVelocity (2, 0, 0), InitialAngularVelocity (0, 0, 3)); SphereCollider (Radius 0.5, Restitution 0.8, Friction 0.3) |
| &nbsp;&nbsp;`Pill` | Mesh Capsule; RigidBody (Dynamic, GravityFactor 0.5, LockRotation (true, false, true), LockTranslation (false, false, true), Layer `Projectiles`); CapsuleCollider (Radius 0.3, HalfHeight 0.4, Offset (0, 0.1, 0)) |
| &nbsp;&nbsp;`ConvexRock` | Mesh `Models/Rock.glb` mesh; RigidBody Dynamic; MeshCollider (Convex, Density 2500) |
| &nbsp;&nbsp;`StaticTerrain` | Mesh `Models/Bumps.glb`; MeshCollider (Convex false); RigidBody Static |
| &nbsp;&nbsp;`MovingPlatform` | Mesh Cube, scale (3, 0.3, 3); RigidBody Kinematic; BoxCollider; Script `Scripts/MovingPlatform.lua` (Amplitude 3, Period 4) |
| &nbsp;&nbsp;`TriggerZone` | RigidBody (Static, IsTrigger); BoxCollider (HalfExtents (2, 2, 2)); Script `Scripts/TriggerCounter.lua` |
| &nbsp;&nbsp;`Character` | CharacterController (Height 1.7, Radius 0.35, MaxSlopeAngle 40, StepHeight 0.35, GravityFactor 1.2, Layer `Characters`); Script `Scripts/CharacterWalker.lua` |
| &nbsp;&nbsp;`Ramp30`, `Ramp60`, `Steps` | static box colliders: a 30° ramp, a 60° ramp, and 0.3 m steps |
| &nbsp;&nbsp;`Ghost_A`, `Ghost_B` | each: RigidBody (Dynamic, Layer `Ghosts`) + BoxCollider. They overlap at start and must pass through each other. |
| **Audio** (x = 45) | Transform only |
| &nbsp;&nbsp;`Speaker` | AudioSource (Clip `Audio/Loop.ogg`, Volume 0.8, Pitch 1.1, Loop, PlayOnStart, Spatial, MinDistance 2, MaxDistance 30, Rolloff 1.5, Group SFX) |
| &nbsp;&nbsp;`Music` | AudioSource (Clip `Audio/Music.ogg` imported with `LoadMode` Stream, Spatial false, Group Music, PlayOnStart, Loop) |
| **UI** | Transform only |
| &nbsp;&nbsp;`ScoreText` | Text (Text "Score: 0", Font `Fonts/TestFont.ttf`, Size 40, Color (1, 0.9, 0.2, 1), Space Screen, Anchor TopRight, Alignment Right, Offset (−20, 20)) |
| &nbsp;&nbsp;`WorldLabel` | Transform (0, 3, 0); Text (Text "World", Space World, Size 0.4, Anchor Center, Alignment Center) |
| **Spawner** | Script `Scripts/Spawner.lua` with properties Projectile = `Prefabs/Projectile.prefab`, Interval 0.5, Speed 12 |
| **TestDriver** | Tag `Driver`; Script `Scripts/FeatureDriver.lua`, which declares one property of every property type, all with non-default overrides |
| **DisabledEntity** | Active false; Mesh Cube; Script `Scripts/MustNotRun.lua`, which raises an error if any of its callbacks runs |
| **Golden cameras:** `Cam_Materials`, `Cam_Models`, `Cam_Shadows`, `Cam_IBL`, `Cam_AO`, `Cam_Transparency`, `Cam_Text`, `Cam_Bloom`, `Cam_DebugViews`, `Cam_Ortho` | Camera (Primary false), each placed to frame its zone. `Cam_Ortho` is Orthographic (OrthographicSize 12, NearClip 0.5, FarClip 200, ClearColor (0.2, 0.3, 0.4, 1)). |

**`Prefabs/Projectile.prefab`:**
- Root `Projectile`: Mesh Sphere at scale 0.2; RigidBody (Dynamic, Layer `Projectiles`); SphereCollider (Radius 0.1); Script `Scripts/Projectile.lua`, which destroys the entity after 2 s or on its first collision.
- Child `Trail`: PointLight (Range 2).

**`Scenes/Secondary.scene`:** a camera, a directional light, and an entity `SecondaryMarker` with Tag `Secondary`. `SceneLoad.test.lua` uses it.

### 13.4.3 Lua test suite (`Tests/*.test.lua`)

Every test uses `Scene = "Scenes/AllFeatures.scene"`. Script error faulting can't be tested from Lua (any script error fails a Lua test, [09-Scripting.md §9.8](09-Scripting.md)); it is covered by the C++ test `Scripting: error faults instance and game continues`. Every file calls every function of its module(s) at least once with valid arguments, and at least once with an invalid argument (asserting the documented error or `nil` result).

| File | Covers | Key assertions |
|---|---|---|
| `Math.test.lua` | `Vec2`, `Vec3`, `Vec4`, `Color`, `Quat`, `Math` | Operators and methods match hand-computed values. `Quat.Euler` and `ToEuler` round-trip. `Vec3.Forward == Vec3(0, 0, -1)`. |
| `Random.test.lua` | `Random` | `Seed(7)` gives a repeatable sequence. `Range(1, 6)` returns integers in [1, 6]. `InsideUnitSphere` has length ≤ 1. |
| `Entity.test.lua` | `Entity` | `Name`, `Tag`, `ID`; `SetActive`; parent, children and `FindChild`; `GetScript`; `SendMessage`; equality |
| `Components.test.lua` | `HasComponent`, `GetComponent`, `AddComponent`, `RemoveComponent`, and the reflected fields of every component | Every script-writable field of every component is written and reads back equal, on entities the test creates. |
| `Transform.test.lua` | `Transform` methods | World/local conversions, `LookAt`, `Translate`, `Rotate` and `TransformPoint` round-trip (eps 1e-4). |
| `Camera.test.lua` | `Camera` methods | `WorldToScreen` of a point on `ScreenToWorldRay(p)` gives back p, for perspective and for orthographic cameras. |
| `Mesh.test.lua` | `Mesh`, `MaterialInstance` | `SetMaterial` changes `GetMaterial`. A material instance's `SetColor` does not change the source asset. |
| `Lights.test.lua` | light components | Every field of every light component (and `SkyLight`) is written and read back; toggling `CastShadows` and `Active` produces no errors; `Test.Screenshot` captures before and after for the test report. |
| `Scene.test.lua` | `Scene`, except `Load` | Create, instantiate, find and destroy work. `GetPrimaryCamera` returns `Main Camera`. `SetPaused(true)` stops `OnUpdate` counters. |
| `Prefab.test.lua` | `Scene.Instantiate` | Cloning `Prefabs/Projectile.prefab` by path gives an instance with its own ID and the prefab's name; a world position lands under a parent as a local one; a non-prefab asset raises. |
| `SceneLoad.test.lua` | `Scene.Load`, `Game` | After loading `Secondary.scene`, `SecondaryMarker` exists the next frame, and a `Game.Value` set before the load persists. |
| `Prefab.test.lua` | `Scene.Instantiate`, `Prefab` component | Instantiation works by path and by asset. Children are present. `Prefab` fields are readable. |
| `Assets.test.lua` | `Assets` | `Get` by path, `GetByID`, and the `Type`, `Path` and `ID` fields. A missing path returns nil. |
| `Physics.test.lua` | `Physics` module | A raycast hits `Box_0` at the known distance. Layer masks work. `OverlapSphere` returns the expected set. Gravity set/get. |
| `RigidBody.test.lua` | `RigidBody` methods | For each force mode, `AddForce(F)` for one fixed step changes velocity by F/m·dt (± 2%). Sleep, wake and mass. |
| `CharacterController.test.lua` | `CharacterController` | Walks up `Steps`, stops on `Ramp60`, `Jump` leaves the ground, and `IsGrounded` toggles accordingly. |
| `Collisions.test.lua` | collision and trigger callbacks | `Ball` hitting `Ground` fires Enter exactly once. The `TriggerZone` count increments. `Ghost_A` and `Ghost_B` never collide. |
| `Audio.test.lua` | `Audio`, `AudioSource` | Play, stop, pause, seek and playback position; `PlayOneShot`; group volumes |
| `Input.test.lua` | `Input` | Keys, mouse, gamepad and actions injected through `Test.*` are seen. Setting the cursor mode in headless mode raises no error. |
| `Time.test.lua` | `Time` | In deterministic mode, `DeltaTime == FixedDeltaTime`. `TimeScale` 0.5 halves the growth of `TimeSinceStart`. |
| `Coroutines.test.lua` | coroutine API | `Wait`, `WaitFrames`, `WaitUntil`, `WaitForFixedUpdate`, `StopCoroutine` and `StopAllCoroutines` |
| `UI.test.lua` | `UI` | Draw calls succeed. `MeasureText` grows with text length and size. `GetScreenSize` equals the viewport size. |
| `Debug.test.lua` | `Debug` | Each draw function is accepted with and without a duration. |
| `Log.test.lua` | `Log`, `print` | Records appear in the log with tag `Script` and the correct level. |
| `Renderer.test.lua` | `Renderer.Settings` | Setting each quality preset, `RenderScale` and `VSync` reads back. |
| `Application.test.lua` | `Application` | `IsEditor` is true, the platform string is valid, and `GetWindowSize` works. `Quit` stops play; it is the last step of the test. |
| `Storage.test.lua` | `Storage` | Set, get, has and delete for each value type. `Save` writes `.basalt/Storage.json`. |
| `Lifecycle.test.lua` | callbacks | The callback log equals the documented order, and `MustNotRun.lua` never runs. |
| `TestModule.test.lua` | the `Test` module itself | Every `Test.*` function is used at least once, `Test.ExpectLogError` included: a case that produces an `Error` record declares it first (section 9.8.2 of 09-Scripting.md). |

### 13.4.4 Test runner

The runner is specified in [09-Scripting.md §9.8](09-Scripting.md) and [10-Editor.md §10.1.4](10-Editor.md):
- test names are file stems, e.g. `Physics` for `Physics.test.lua`, or `<stem>/<case>` for files with several cases;
- `--test-filter <glob>` is a glob over test names, or `tag:<Tag>` ([01-Architecture.md §1.9.1](01-Architecture.md));
- the output lines are `PASS`/`FAIL`/`TIME`/`ERROR`;
- the JUnit XML goes to `--test-report <file>` (default `<Project>/.basalt/test-results/junit.xml`).

The test infrastructure uses two more flags of `BasaltEditor --headless --project <bsproj> --run-tests [--test-filter <glob>] [--test-report <file>]` ([01-Architecture.md §1.9.1](01-Architecture.md)), both used by CI:

- `--coverage`: enables script-API coverage counting for every session, and after the run applies the gate of §13.6.1. If any entry is uncovered, it prints the gate message and the exit code is 1.
- `--coverage-report <path>`: writes the coverage JSON of §13.6.1. Valid only together with `--coverage`.

CI always passes `--test-report` explicitly, so it doesn't depend on the default path.

## 13.5 Golden-image tests

### 13.5.1 Naming and files

- **Golden names** follow `<Source>_<Subject>`:
  - `<Source>` is `Renderer` (hand-built render scenes in `BasaltTests`) or `FeatureTest` (cameras in `AllFeatures.scene`);
  - examples: `Renderer_Shadows`, `FeatureTest_Cam_IBL`.
- **Files:** `Tests/Goldens/<GoldenName>.png`, RGBA8 PNG, 640×360.
- **Manifest:** `Tests/Goldens/manifest.json`, a JSON object with these fields:

  | Field | Type | Value |
  |---|---|---|
  | `Format` | string | `"GoldenManifest"` |
  | `Version` | int | `1` |
  | `CiImage` | string | the CI image the goldens are bound to, for example `"engine-ci:2026.12.3"` |
  | `CapturedOn` | string | what actually produced the images: the `CiImage` tag when `Tools/update_goldens.sh` ran in the container, otherwise a description of the machine. It differs from `CiImage` only until the goldens are regenerated in the CI image |
  | `Renderer` | string | the Vulkan device name reported by lavapipe, for example `"llvmpipe (lavapipe)"` |
  | `Goldens` | array | one object per golden: `Name` (string, the golden name), `Width` and `Height` (int, 640 and 360), `Frame` (int, the captured frame, 60) |

- **Failure output:** on failure, the actual and diff images are written to `<build>/test-results/Goldens/<GoldenName>.actual.png` and `<GoldenName>.diff.png`. CI uploads `<build>/test-results/` as an artifact when a job fails.

### 13.5.2 Capture rules

- **Size and timing:** rendered at 640×360 in deterministic mode and captured at frame 60, so physics settles identically on every run.
- **Exposure:** `PostProcess.Exposure` is forced to `Manual`, using the scene's `ManualExposure`, during golden capture. This removes histogram adaptation as a source of cross-driver drift.
- **Overlays:** the editor grid, icons and gizmos are off. Debug views are on only for the `DebugView` goldens.

### 13.5.3 Comparison algorithm (`Tests/Common/ImageCompare`)

**Inputs:** the expected and actual images (RGBA8, rows top to bottom) and five settings: pixel threshold (0–255), maximum differing fraction, maximum mean absolute error (in 0–255 units), tile size, and maximum fraction of one tile that may differ. The settings per mode are in the table below.

**Outputs:** pass or fail, the number and fraction of differing pixels, the mean absolute error, the largest channel difference, the number of tiles over the local limit, and the densest tile with its top-left corner.

**Comparison steps:**
1. If the sizes differ, fail with `size mismatch <W>x<H> vs <W>x<H>`.
2. For each pixel, `d = max(|dR|, |dG|, |dB|)`; alpha is ignored. A pixel differs if `d > threshold`. Accumulate `S = Σ(|dR| + |dG| + |dB|)` over all pixels, and the maximum `d`.
3. `DifferingFraction = differing pixels / (W·H)` and `MeanAbsError = S / (3·W·H)`.
4. **The local limit.** The image is divided into tiles of `tile size` on a side; the tiles on the right and bottom edges are partial and are measured over the pixels they actually hold. A tile's density is its differing pixels over its own pixels. The densest tile is recorded whatever its density. A tile is **saturated** when its density is strictly greater than `maximum fraction of one tile`.
5. Pass if and only if `DifferingFraction ≤ maximum differing fraction`, `MeanAbsError < maximum mean absolute error` **and** no tile is saturated.

The local limit is what makes the differing-pixel budget a budget spread over the image instead of an average over it. A frame whose differences all sit inside one tile has a rendering defect — a hole in a mesh, a shadow that stopped being cast, a material slot that resolved to the wrong asset — and no whole-image fraction can see it when the frame is large enough: an 8×8 block of a 640×360 frame is 0.028 % of the pixels, against the 0.5 % the strict mode allows. The sphere of `Renderer: golden shadows` had exactly such a hole, 81 pixels of it, and passed the whole-image check.

A tile size of 0 means one pixel per tile.

The same rule is what lets a golden pin a feature whose whole effect is small, provided the scene is arranged for it. The blend band of [06-Renderer.md §6.8.5](06-Renderer.md) step 3 only changes the pixels where two neighbouring cascades disagree, which means the penumbra of a shadow, and only the part of that penumbra inside the band's few rows. Removing the band from `Renderer: golden shadows` as it stands today moves 153 pixels and pushes the densest 8×8 tile to 0.42, which the strict mode fails. The same measurement on the scene this golden used before M7.3 — a higher sun, a 60 m shadow distance, a split that crossed the sphere's shadow at its narrow end — moved 19 pixels in a densest tile of 0.09, and passed: the band was implemented and untested. The two numbers differ only in where the split falls relative to the shadows.

**Diff image** (written on failure):
- a differing pixel becomes opaque red `(min(255, d·8), 0, 0, 255)`;
- every other pixel becomes the expected pixel's luminance at quarter brightness, `L/4` in R, G and B, with `L = 0.2126R + 0.7152G + 0.0722B`.

**Modes:**

| Mode | Used for | `PixelThreshold` | `MaxDifferingFraction` | `MaxMeanAbsError` | `TileSize` | `MaxTileDifferingFraction` |
|---|---|---|---|---|---|---|
| `--golden-mode strict` (default) | CI with lavapipe | 8 | 0.005 | 1.0 | 8 | 0.25 |
| `--golden-mode loose` | real GPUs: developer machines and the nightly self-hosted runners | 16 | 0.02 | 3.0 | 8 | 0.5 |

The loose mode's local limit is twice the strict one because a different device also moves pixels along every high-contrast edge, and a tile straddling one can be a third different with nothing wrong. Both local limits are calibrated on lavapipe, where the same build reproduces a golden pixel for pixel; the loose one has no measurement behind it because no real GPU is available here, and it should be revisited with data the first time a real-GPU run saturates a tile.

### 13.5.4 Updating goldens

`Tools/update_goldens.sh`:
1. Runs the `engine-ci` container (§13.8.1) with the repository mounted.
2. Builds the `release` preset.
3. Runs `BasaltTests -ts=Gpu --update-goldens Tests/Goldens` and `BasaltEditorTests -tc="FeatureTest: goldens" --update-goldens Tests/Goldens`.

   > The second of those matches no case today -- `-tc` is a filter, and the only golden in `BasaltEditorTests` is `ImGuiRenderer: golden frame`. It is a silent no-op, and what it leaves unpinned is the editor's own view of a scene: the grid, the selection outline, the gizmos and the overlay over a real project. Tracked as issue #3; the case is meant to exist.
4. Rewrites `manifest.json`.
5. Writes `Tests/Goldens/CHANGES.md`: a table of changed goldens with before and after image paths.

The PR that changes goldens must include before and after images for every changed golden; paste the table from `CHANGES.md` into the PR description. Reviewers approve each changed image.

## 13.6 Coverage gates

All four gates fail the build. Their failure messages list every missing item by name, so the fix is obvious.

### 13.6.1 Script API coverage

**Data.** The script API registry ([09-Scripting.md §9.5](09-Scripting.md)) has one entry per bound item. Each entry has:

| Field | Meaning | Example |
|---|---|---|
| ID | Dense index of the entry, used to index the call counters | `17` |
| Module | Lua module or type | `Physics`, `Entity`, `RigidBody`, `Test` |
| Name | Function, method, field or callback name | `Raycast`, `AddForce`, `Translation`, `OnCreate` |
| Kind | `Function`, `Method`, `PropertyRead`, `PropertyWrite` or `Callback` | `Function` |
| Signature | Human-readable signature, as in the generated docs | `Physics.Raycast(origin: Vec3, dir: Vec3, maxDist: number, [layerMask: integer], [includeTriggers: boolean]) -> RaycastHit\|nil` |
| Doc | One-line description | |

Each entry has a thread-safe 64-bit call counter.

**Counting.** Coverage counting is switched on before any VM is created, when `--run-tests` is given with `--coverage`, and by `test.run` with `Coverage: true`.
- **Functions and methods:** when counting is on, every binding made through the registry increments its entry's counter on each call. When counting is off, no counting code is on the call path, so normal runs pay nothing.
- **Reflected component fields:** reads and writes through component proxies count `PropertyRead` and `PropertyWrite` separately.
- **Callbacks** (`OnCreate`, `OnCollisionEnter` and the rest): counted whenever the engine invokes one on any instance.

**Report.** `--coverage-report <path>` (with `--coverage`) writes a JSON object:

| Field | Type | Value |
|---|---|---|
| `Format` | string | `"ScriptApiCoverage"` |
| `Version` | int | `1` |
| `Total` | int | number of entries |
| `Covered` | int | entries with a non-zero counter |
| `Missing` | array of strings | one per uncovered entry, `"<Module>.<Name> (<Kind>)"`, for example `"Physics.SphereCast (Function)"`, sorted |

**Gate.** With `--coverage`, if any entry is uncovered after all tests ran, the runner prints `Script API coverage gate FAILED: <n> of <total> entries never called:`, then one line per missing entry formatted as two spaces, a dash, a space and the `Missing` string (for example `  - Transform.EulerAngles (PropertyWrite)`), and exits 1.

### 13.6.2 Component coverage

`FeatureTest: every component present with non-default fields` loads `AllFeatures.scene` and checks each `ComponentDescriptor` in `ComponentRegistry`:
1. **Presence:** at least one entity has the component. `IDComponent`, `NameComponent`, `RelationshipComponent` and `WorldTransformComponent` are present on every entity; `InactiveTag` comes from `DisabledEntity`.
2. **Non-default fields:** every field with `FieldFlags::Serialize` differs from its reflected default in at least one entity. The random `ID` field is excluded.

Each missing item is reported as a separate non-fatal test failure, for example `Component coverage: RigidBody.InitialAngularVelocity is default in every entity`.

### 13.6.3 RPC command coverage

The rule comes from [11-AgentControl.md §11.10](11-AgentControl.md): every registered command needs at least one successful call **and** at least one error-path call.

**Counting:** the command registry keeps two counters per method, `Success` and `Error`.
- Every dispatch that returns a result increments `Success`.
- Every dispatch that returns a JSON-RPC error, other than a parse error or an unknown-method error, increments `Error`.
- Counting is switched on by `BasaltEditorTests` at startup.

**Gate:** after the doctest run, `BasaltEditorTests` checks that every registered method has `Success ≥ 1` and `Error ≥ 1`. It does this only when no test filter was given (none of `-tc`, `-tce`, `-ts`, `-tse`, `-sf`, `-sfe`, in either doctest spelling) **or** when `--rpc-coverage-report` was passed, because asking for the report is asking for the gate. CTest registers one case per doctest case, so `Tests/CMakeLists.txt` registers the gate as its own test -- `Editor: the rpc coverage gate`, the `Rpc` suite with `--rpc-coverage-report` -- which is the run that exercises it in CI.

On failure it:
1. prints `RPC coverage gate FAILED: <n> of <total> commands incomplete:`, then one line per command, such as `  - prefab.unpack (no error-path call)`;
2. writes the `--rpc-coverage-report` JSON, which has the same fields as §13.6.1 with `Format` `"RpcCoverage"` and `Missing` entries like `"prefab.unpack (Error)"`;
3. exits 1.

The pair of tests per command required by §13.3.3 (`succeeds` and `rejects invalid params`) satisfies the gate by construction.

> **NOTE (implementation, M10.11).** Four points on how the gate is built.
> 1. **The counters are process-wide.** Every test that starts an editor builds its own `CommandRegistry`, and the gate runs after all of them are gone, so `RpcCoverage.h` holds one set of counters for the process; each registry contributes to it. Counting is on by default, and a test that builds a registry to exercise the dispatcher -- the queue, the busy check, the frame continuations -- turns it off, because those commands are not part of the surface an agent can reach.
> 2. **A call is counted where the answer goes out**, not where the handler returns. Commands that span frames (`play.step`, `asset.thumbnail`, `input.sequence`) answer from a frame continuation, and that is where their success is known.
> 3. **A params refusal is the command's error path.** Validation happens on the HTTP thread before the dispatcher sees the request (§11.2.4 step 6), so the server records the refusal itself. A parse error and an unknown method still do not count.
> 4. **A command that cannot succeed yet is deferred, not skipped.** `play.waitUntil` evaluates a Lua chunk and there is no VM in this build, so it can never have a successful call, and `viewport.captureRenderDoc` needs a loader for the RenderDoc in-app API that this build does not have (11-AgentControl.md 11.4.12's note); both are on the gate's deferral list with the milestone that unblocks them, and a test pins each to the answer it gives while deferred (`Rpc: play.waitUntil is deferred until the script engine lands`, `Rpc: viewport captureRenderDoc is deferred until the API loader lands`). That test fails when the command starts working, which is what keeps the list from going stale. The report lists deferred commands under `Deferred` and leaves them out of `Missing`.

### 13.6.4 Golden coverage

`Renderer: golden coverage` (Unit), see §13.3.2.

## 13.7 Running tests locally

| Purpose | Command |
|---|---|
| Configure and build | `cmake --preset debug`, then `cmake --build --preset debug` |
| One suite | `ctest --preset debug -L <Unit\|Gpu\|Editor\|Slow>` |
| FeatureTest with the coverage gate | `build/debug/bin/BasaltEditor --headless --project Tests/Projects/FeatureTest/FeatureTest.bsproj --run-tests --coverage` |
| One doctest case | `build/debug/bin/BasaltTests -tc="Scene: reparent keeps world transform"` |

### 13.7.1 `Tools/run_all_tests.sh` and `Tools/run_all_tests.ps1`

**Arguments:**
- `--preset <name>` (default `debug`);
- `--skip-gpu`;
- `--skip-slow`;
- `--keep-going`.

**Steps,** in order. The script stops at the first failing step unless `--keep-going` is given.
1. **Build:** `cmake --preset <preset>`, then `cmake --build --preset <preset>`.
2. **Static checks:** `clang-format --dry-run --Werror` over the first-party sources (`Basalt/`, `Editor/`, `Runtime/`, `Tools/basaltctl/`, `Tests/` excluding `Tests/Data/`), then `python3 Tools/check_includes.py`.
3. **Unit tests:** `ctest --preset <preset> -L Unit --output-on-failure`.
4. **GPU and editor tests** (skipped with `--skip-gpu`): `ctest -L Gpu`, then `ctest -L Editor`.
5. **Project tests** (skipped with `--skip-gpu`): the FeatureTest runner with `--coverage`, then the runner for every sample project. Both need the `--run-tests` batch mode of [10-Editor.md §10.1.4](10-Editor.md), which arrives with M9.8, so the script asks `BasaltEditor --help` whether the option exists and prints `SKIPPED` with a note when it does not; the steps run again by themselves once it does.
6. **Slow tests** (skipped with `--skip-slow` or `--skip-gpu`): `ctest -L Slow`.
7. **Summary:** prints a table (step, result, duration). The script exits 0 only if every executed step passed. Skipped steps are printed as `SKIPPED`, so a partial run can't be mistaken for a full one.

`AGENTS.md` requires a full run, with no skips, before every commit, on a machine with a Vulkan device (lavapipe is enough).

`Tools/check_includes.py` runs two passes and prints the offending file and line for every failure:
1. **Include boundary:** fails if any file under `Basalt/` has an `#include` naming a path under `Editor/`, or a header that only exists in `Editor/Source`.
2. **Banned patterns:** fails on the regex `\.string\(\)` in first-party sources, unless the line carries `// check-allow: string()` ([14-CodeStyle.md §14.3.2](14-CodeStyle.md)).

`Tools/check_shader_permutations.py` ([02-RepoAndBuild.md §2.2.7](02-RepoAndBuild.md)) runs in the same `format` job. It compares both `Shaders.cfg` files with the define table of [06-Renderer.md §6.3.3](06-Renderer.md). It exits 0 when they are consistent, 1 on a mismatch (one line per problem on stderr), and 2 when a file can't be read or parsed. Any non-zero exit fails the job.

## 13.8 CI (GitHub Actions)

### 13.8.1 CI container image

Linux jobs run in `ghcr.io/<owner>/engine-ci:<tag>`.
- **Build:** the image is built from `Tools/ci/Dockerfile` by the workflow `ci-image.yml`. It runs on pushes to `main` that change `Tools/ci/**`.
- **Tag:** `YYYY.MM.N`, read from `Tools/ci/IMAGE_VERSION`.

The image is `ubuntu:24.04` plus:
- **Packages:** `build-essential gcc-13 g++-13 clang-18 clang-format-18 clang-tidy-18 lld-18 ninja-build python3 python3-pip git curl xz-utils pkg-config`, `libclang-rt-18-dev` (the sanitiser runtimes: `clang-18` ships none, so the `ci-linux-clang` link fails without it), `llvm-18` (for `llvm-symbolizer`, which the sanitiser needs to turn an address into a source line; the image links it to `/usr/local/bin/llvm-symbolizer` because the package installs it versioned and the sanitiser looks for the unversioned name on `PATH`), plus the X11/Wayland development packages listed in [02-RepoAndBuild.md §2.4](02-RepoAndBuild.md).
- **Lavapipe:** `mesa-vulkan-drivers vulkan-tools` (which also pulls in `libvulkan1`; `LD_LIBRARY_PATH` keeps the SDK's loader ahead of it). The installed Mesa version is written to `/etc/engine-mesa-version`: a Dockerfile `LABEL` cannot run a command, so the label would carry the literal text of `dpkg-query`.
- **CMake:** installed with `pip install --break-system-packages cmake==3.31.6`.
- **Vulkan SDK:** the LunarG SDK at the version in `Tools/ci/versions.env` (`VULKAN_SDK_VERSION`, which must equal the version pinned in [02-RepoAndBuild.md §2.3](02-RepoAndBuild.md)), unpacked to `/opt/vulkansdk` with the tarball's version directory stripped, and `VULKAN_SDK` set to the platform-specific directory inside it (`/opt/vulkansdk/x86_64`, whose `bin` holds the tools and whose `share/vulkan/explicit_layer.d` holds the layer manifests).
- **The SDK on the search paths.** Since SDK 1.3.28x the loader is not in `$VULKAN_SDK/lib` but in `$VULKAN_SDK/lib/VulkanLoader/lib`, and CMake's `FindVulkan` searches `$VULKAN_SDK` and `CMAKE_PREFIX_PATH` for the file names it knows: with only `VULKAN_SDK` set it reports the header version and then fails with `Could NOT find Vulkan (missing: Vulkan_LIBRARY)`. So the image exports what the SDK's own `setup-env.sh` exports: `CMAKE_PREFIX_PATH` with `$VULKAN_SDK` and `$VULKAN_SDK/lib/VulkanLoader`, `LD_LIBRARY_PATH` with the loader's directory (what the test binaries need at run time), and `PKG_CONFIG_PATH` with its `pkgconfig`.
- **A build-time SDK check:** the image build fails if `$VULKAN_SDK/lib/VulkanLoader/lib/libvulkan.so` or `$VULKAN_SDK/include/vulkan/vulkan.hpp` is missing, or if `dxc --version` does not run, so a future SDK layout change breaks the image build instead of every job.
- **A build-time device check:** the image build also runs `vulkaninfo --summary`, which is the enumeration the `Gpu` tests perform. An image whose ICD does not load fails there, with the loader's own message, instead of failing a dozen tests with `No Vulkan physical device was found`.
- **Environment:** `VK_ADD_LAYER_PATH` pointing at the SDK's `share/vulkan/explicit_layer.d`: the loader does not search `$VULKAN_SDK` by itself, and `Gpu` tests always run with validation enabled (§13.2). The ICD is **not** named by `VK_DRIVER_FILES` or `VK_ICD_FILENAMES`: Mesa renamed the manifests between 24.x (`lvp_icd.x86_64.json`) and 25.x (`lvp_icd.json`), and pinning either name makes every `Gpu` test fail with no device on a Mesa upgrade. The loader searches its system directory instead and skips the manifests whose hardware is absent.
- **Goldens and the Mesa version.** The goldens bind to the image tag, and the Mesa version is part of that (§13.5). A Mesa upgrade inside a new tag can move a rendered pixel, so a change to `mesa-vulkan-drivers` that the image picks up is a change that may require regenerating the goldens.

Goldens are bound to the image tag (the manifest's `CiImage`). A PR that changes the tag must regenerate the goldens in the same PR.

### 13.8.2 `.github/workflows/ci.yml`

**Triggers:** pushes to `main`, and every pull request. **Concurrency:** group `ci-<git ref>`, with in-progress runs cancelled. **Pinned tool versions** (workflow environment): CMake 3.31.6 and Ninja 1.13.2 on the hosted Windows and macOS runners (the container has its own, and Ninja has no 1.12 release on PyPI). The workflow copies of the two pins must equal the ones in `Tools/ci/versions.env`.

**Presets.** CI uses only the configure presets of [02-RepoAndBuild.md §2.2.4](02-RepoAndBuild.md): `ci-linux-gcc` (GCC 13, Release), `ci-linux-clang` (Clang 18, Debug + ASan/UBSan), `ci-windows` (MSVC, Release), `ci-macos` (Apple Clang, Release) and `dist`. Every build directory is `build/<preset>`, and binaries are in `build/<preset>/bin`. Warnings are errors (`BS_WARNINGS_AS_ERRORS` defaults to ON) and `compile_commands.json` is always exported. CI runs CTest with `ctest --test-dir build/<preset>`, so it needs no test presets.

**Jobs:**

| Job | Runner | Needs | Runs on |
|---|---|---|---|
| `format` | `ubuntu-24.04`, in the CI container | — | push and PR |
| `linux-gcc` | `ubuntu-24.04`, in the CI container | `format` | push and PR |
| `linux-clang-asan` | `ubuntu-24.04`, in the CI container | `format` | push and PR |
| `linux-clang-tidy` | `ubuntu-24.04`, in the CI container | `format` | PR only |
| `windows` | `windows-2022` | `format` | push and PR |
| `macos` | `macos-26` (Apple Silicon) | `format` | push and PR |

The container is `ghcr.io/<repository owner>/engine-ci:<tag>` (§13.8.1). The `env` context is not available in a job's `container` field, so the tag is written literally in each of the four Linux jobs. When `Tools/ci/IMAGE_VERSION` changes, all four and `Tests/Goldens/manifest.json` change in the same PR.

**Runner labels are pinned, never `-latest`.** `macos-14` was retired on 2 November 2026 (the `actions/runner-images` release notes) and every container job failed to start until this moved to `macos-26`; a `-latest` label would have moved on its own.

**Steps per job**, in order. Any failing step fails the job.

| Job | Steps |
|---|---|
| `format` | 1. Check out. 2. Run `clang-format-18 --dry-run --Werror` on every tracked `.h`/`.cpp` under `Basalt/`, `Editor/`, `Runtime/`, `Tools/basaltctl/` and `Tests/` (excluding `Tests/Data/`). 3. `python3 Tools/check_includes.py`. 4. `python3 Tools/check_shader_permutations.py`. |
| `linux-gcc` | 1. Check out. 2. Restore the dependency cache. 3. Restore the compiler cache and set up ccache (**Caches** below). 4. Configure `ci-linux-gcc` with ccache as the compiler launcher and build, then save the compiler cache whatever that build did. 5. Print the Vulkan environment (`vulkaninfo --summary`, the ICD and layer directories, the test binary's Vulkan libraries) so a device problem names itself; the step never fails. 6. CTest label `Unit` (`-j 4`) under `xvfb-run -a` -- the windowed input cases of 03-CoreSystems.md §3.5.3 create a real
 `GlfwWindow` and skip themselves when no display server is reachable, so without this they would silently stop covering the
 GLFW input path -- then `Gpu` (lavapipe) serially, then `Editor` (`-j 4`) excluding `the rpc coverage gate`, each with JUnit output. 7. CTest `the rpc coverage gate` (§13.6.3) on its own, with `ctest --timeout 3000` and a 60-minute step timeout. It is one process over the whole `Rpc` suite and by far the longest test here, so it runs apart: a kill or a hang costs the gate and nothing above it; the step also prints one line of the container's memory, disk and process count every twenty seconds and runs CTest with `-V`, because the runner has killed this step outright and left only exit code 137, and a probe line and the last test name before a kill are the only evidence such a death leaves. 8. The FeatureTest runner with `--coverage`, `--test-report build/ci-linux-gcc/test-results/junit-featuretest.xml` and `--coverage-report build/ci-linux-gcc/test-results/script-coverage.json`. 9. The runner (`--run-tests`) for every `Tests/Projects/Samples/*/*.bsproj`; the first failure fails the step. 10. Configure `dist`, build the `BasaltRuntime` target and run `python3 Tools/check_dist_symbols.py build/dist/bin/BasaltRuntime.map`, teeing its output (§13.8.3). 11. CTest label `Slow` (exports, smoke tests, strip check). The dist build comes before `Slow` on purpose: `Export: dist runtime has no editor symbols` reads `build/dist/bin/BasaltRuntime.map` when the tree has one, so on CI the rule is checked against a real Dist runtime and not only against a map made for the test. |
| `linux-clang-asan` | 1. Check out. 2. Point `LSAN_OPTIONS` at the checked-out copy of `Tools/ci/asan-suppressions.txt` (`$PWD`, not `${{ github.workspace }}`: the container sees the workspace at `/__w/<repo>/<repo>`). 3. Restore the dependency cache. 4. Restore the compiler cache and set up ccache (**Caches** below). 5. Configure `ci-linux-clang` with ccache as the compiler launcher and build, then save the compiler cache whatever that build did. 5a. Read `library_path` out of the lavapipe ICD manifest and export it as `LD_PRELOAD` (**Leak suppressions** below); the step warns instead of failing when no manifest is there. 6. With `ASAN_OPTIONS=detect_leaks=1:abort_on_error=1:strict_string_checks=1`, `LSAN_OPTIONS` from step 5 and `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`: CTest label `Unit` (`-j 4`), CTest label `Editor` (`-j 4`) excluding the gate, the test `Serialization: fuzz corpus never crashes`, and the FeatureTest runner. 7. The gate, on its own, with `ctest --timeout 4800` and a 90-minute step timeout, for the reason given in the `linux-gcc` row. |
| `linux-clang-tidy` | 1. Check out with full history. 2. Restore the dependency cache. (No compiler cache: this job builds `BasaltShaders` only and compiles no C++ translation unit.) 3. Configure `ci-linux-clang` and build the `BasaltShaders` target (generated headers that analysis needs). 4. Run `clang-tidy-18 -p build/ci-linux-clang --warnings-as-errors='*'` on every `.cpp` under `Basalt/`, `Editor/`, `Runtime/` or `Tools/basaltctl/` changed between the PR base and `HEAD`. |
| `windows` | 1. Check out. 2. Install Python 3.12, then CMake and Ninja at the pinned versions with pip. 3. Install the Vulkan SDK (`Tools/ci/install_vulkan_sdk.ps1`). 4. Enter the MSVC x64 developer environment (`ilammy/msvc-dev-cmd@v1`). 5. Restore the dependency cache. 6. Restore the compiler cache and set up ccache (**Caches** below). 7. Configure `ci-windows` with ccache as the compiler launcher, when one could be had, and build, teeing both into a log; then save the compiler cache whatever that build did. 8. CTest label `Unit` (`-j 4`). 9. Configure `dist`, build the `BasaltRuntime` target, and run `python Tools/check_dist_symbols.py build/dist/bin/BasaltRuntime.map`, teeing its output. 10. On failure, `python Tools/ci/show_build_errors.py .` (§13.8.2). |
| `macos` | 1. Check out. 2. Install Python 3.12, CMake and Ninja as on Windows. 3. Install the Vulkan SDK (`Tools/ci/install_vulkan_sdk.sh`). 4. Restore the dependency cache. 5. Restore the compiler cache and set up ccache (**Caches** below). 6. Configure `ci-macos` with ccache as the compiler launcher and build, teeing both into a log; then save the compiler cache whatever that build did. 7. CTest label `Unit` (`-j 4`). 8. If `BasaltTests --list-gpus` prints a line starting with `0:`, run CTest label `Gpu` serially, excluding tests whose name contains `golden` (strict goldens are lavapipe-only); otherwise print a notice that GPU tests were skipped. 9. Configure `dist`, build `BasaltRuntime`, and run `python3 Tools/check_dist_symbols.py build/dist/bin/BasaltRuntime.map`, teeing its output. 10. On failure, `python3 Tools/ci/show_build_errors.py .` (§13.8.2). |

**Cadence.** Every job here runs on every push and pull request, `linux-clang-asan` included: §13.8.4's merge rule makes it a required check, and a nightly-only sanitizer run would mean a `main` that can go red overnight with nothing to have caused it. The job was expensive enough that running it less often was worth considering; what made it expensive was the RPC coverage gate's editor startup (§13.6.3), which each of its 170 test cases paid in full. That is fixed where it came from, so the job stays on every push.

**Leak suppressions.** `linux-clang-asan` runs LeakSanitizer with `abort_on_error=1`, so one leak fails whichever test ran last. Suppressions are read from `LSAN_OPTIONS`; ASan's own `suppressions=` parser accepts only its four interceptor and ODR types and refuses a file holding a `leak:` line. `Tools/ci/asan-suppressions.txt` holds **no patterns today**, and the reason it once held four is the part worth keeping.

Those four were three allocations inside the Vulkan SDK — a per-physical-device record and a shader-validation cache object the validation layers make, and one allocation the loader makes per `VkInstance` it destroys after its physical devices were enumerated — plus one buffer inside the Mesa lavapipe driver. None of them was ever fixed. What removed them is that the job now **preloads the software driver** (`LD_PRELOAD`, path read from the lavapipe ICD manifest, set after the build so only the tests see it). The loader `dlclose()`s an ICD once the last instance goes away, and driver memory still live at that moment has no loaded module for LeakSanitizer to map its addresses against: the report prints every frame as `<unknown module>`, which is simultaneously why the leak looked like a leak and why the `leak:libvulkan_lvp.so` pattern stopped matching it. A preloaded library is never unloaded, so that memory stays reachable and there is nothing to report. The loader's allocation was the one that took evidence to place — twenty-five lines of C with no engine code, no device and no layers (`vkCreateInstance`, `vkEnumeratePhysicalDevices`, `vkDestroyInstance`) reproduced it exactly — and that reproducer now reports nothing at all, which is the check that the fix is real rather than quiet. Destroying the instance is still what §6.1.7 of 06-Renderer.md requires; the engine changed nothing.

A pattern goes into that file only for a leak entirely inside a third-party module that the engine cannot prevent, and a leak is never answered by turning detection off (§1, rule 5).

**Caches:** one cache of `build/_deps` per job family, keyed by OS and compiler plus the hash of `cmake/Dependencies.cmake`: `deps-linux-gcc-<hash>`, `deps-linux-clang-<hash>` (shared by `linux-clang-asan` and `linux-clang-tidy`), `deps-windows-<hash>`, `deps-macos-<hash>`.

Each build job also caches the **compiler cache**, `.ccache` in the workspace, under the key `ccache-<job>-<commit sha>` with the restore key `ccache-<job>-`: the same commit rebuilds from its own objects, and a changed commit is seeded from the most recent cache the job saved. Nothing in it is an input to a test, so a stale entry can only cost time, never correctness.

That cache is restored with `actions/cache/restore` before the build and saved with `actions/cache/save` in a step immediately after it, both under the same key — and **not** with the `actions/cache` composite action, whose post step saves only when the whole job succeeded. A compiler cache is worth most on a red run, which is precisely the run the composite action would save nothing from, so a job that fails to build would leave the cache empty for good and every later commit would start from nothing. The save step is `if: always()`. The `build/_deps` caches keep the composite action: they are inputs that do not change between commits, so a red run has nothing to add to one.

The setup step creates `.ccache` itself. The save step names that path unconditionally, and `hashFiles` is no use as a guard because it skips files `.gitignore` covers — and `.ccache/` is one.

- **Everything is set through the environment** — `CCACHE_DIR`, `CCACHE_BASEDIR`, `CCACHE_NOHASHDIR`, `CCACHE_MAXSIZE`, `CCACHE_COMPRESS` — and not through ccache's command line, whose option set moves between versions. `base_dir` plus `nohash_dir` are what make an object valid across runner images whose checkout path differs.
- **The launcher is an absolute path**, resolved in the setup step and handed to CMake as `CMAKE_CXX_COMPILER_LAUNCHER` and `CMAKE_C_COMPILER_LAUNCHER`. On Windows the toolchain only exists inside the developer-environment step, and a name that resolves in one step does not have to resolve in the next.
- **ccache is installed by the job, not baked into the CI image**: `apt-get` on the container jobs, `brew` on macOS, Chocolatey on Windows. A package added under `Tools/ci/**` rebuilds the image and republishes its tag, which would move the golden baseline (§13.8.1) without a regeneration.
- **A job that cannot get ccache builds without it** rather than failing: the cache is a speed-up and never a dependency. The launcher therefore reaches CMake as one variable holding both flags (`BS_LAUNCHER_ARGS`), expanded unquoted, so an absent cache expands to nothing at all.
- **No step here uses `set -o pipefail`.** A container job's steps run under the image's `/bin/sh`, which on Ubuntu is dash, and dash rejects the option before running anything.

**Parallelism.** CTest runs the `Unit` and `Editor` labels with `-j 4`. The `Gpu` label stays serial: its tests each create a Vulkan device and compare golden images, and two of them at a time on lavapipe measure the driver rather than the engine.

**Artifacts:** when a job fails, it uploads `build/<preset>/test-results/` (JUnit files, logs, kept temp directories, golden actual/diff images) as `test-output-<job>`, kept 14 days.

**Failure reports:** every job that runs tests also runs `Tools/ci/show_test_failures.py build/<preset>/test-results` as a failure-only step, before the upload. CTest's `--output-on-failure` shows nothing for a failing test here, because `doctest_discover_tests` runs each test with `--reporters=junit --out=<xml>`: the report — the assertion, its values and any captured message — goes to that XML and never to the console, so a red test is a name and nothing else. The script prints every report holding a `<failure` or `<error` element. It always exits 0: it reports, it does not judge, and a directory with no reports is not an error.

**Build errors:** a job whose build step fails says only "Process completed with exit code 1", and the log itself is behind the API's admin scope, so a red build on a platform nobody can log into is a name and nothing else. On `windows` and `macos` the configure/build and Dist steps therefore tee their output into `build-configure.log`, `build.log`, `dist-configure.log`, `dist-build.log` and `dist-symbols.log` in the workspace root (`set -o pipefail` on macOS, `$LASTEXITCODE` on PowerShell, because a pipeline's status is the last command's), and a failure-only step runs `Tools/ci/show_build_errors.py .`, which turns the first 40 error-shaped lines of each log — `error C2065:`, `fatal error`, `error:`, `CMake Error`, `FAILED:`, `undefined symbol`, `LNK####:` — into `::error file=…,line=…::` annotations. Like the test reporter it always exits 0: it reports, it does not judge.

**Vulkan SDK install scripts** (`Tools/ci/install_vulkan_sdk.sh` and `.ps1`):
1. read `VULKAN_SDK_VERSION` from `Tools/ci/versions.env`;
2. download the platform's LunarG SDK from `https://sdk.lunarg.com/sdk/download/<version>/<platform>/<file>`;
3. verify its SHA-256 against `Tools/ci/vulkan-sdk.sha256`, which has one line per platform and is committed together with the version pin;
4. install silently: on Windows and macOS through the installer's command-line mode `--accept-licenses --default-answer --confirm-command install`, on Linux by extracting the tarball;
5. locate the loader under the SDK root (searching for `vulkan-1.lib`, `libvulkan.1.dylib` or `libvulkan.so`, because that is the layout that moved) and export, through `$GITHUB_ENV` and `$GITHUB_PATH`, `VULKAN_SDK`, `CMAKE_PREFIX_PATH` (the SDK root **and** the loader's directory) and the SDK's `bin` directory on `PATH`. `VULKAN_SDK` alone is not enough (§13.8.1); exporting `Vulkan_LIBRARY` would not help either, because `find_library` reads the CMake cache and not the environment.

### 13.8.3 Dist symbol check (`Tools/check_dist_symbols.py`)

The rule is defined in [01-Architecture.md §1.5](01-Architecture.md).
- The Dist runtime is linked with a linker map, written next to the binary as `bin/BasaltRuntime.map`:
  - `/MAP` with MSVC;
  - `-Wl,-Map=<file>` with GNU ld or lld;
  - `-Wl,-map,<file>` with ld64.
- The script takes the map path. It exits 1, printing each matching line, if any line matches the case-sensitive regex `ImGui|Editor[A-Z]|Importer|RpcServer|httplib|ImGuizmo|nfd_`. Otherwise it exits 0.
- A line whose symbol is a string constant is not a match, in whichever form the platform's linker writes it: MSVC's string-constant COMDAT (`??_C@…`) and ld64's `literal string:` entry. The rule is about editor code and a string is not a link on the editor; those linkers otherwise put the text of `"Scripting.EditorTimeBudgetMs"` -- a manifest key the runtime parses and does not act on ([12-Export.md §12.4](12-Export.md)) -- into the symbol column, which turned the Windows and then the macOS job red over it. Code that really came from the editor is still caught by its own function symbol.
- It reads the map rather than the binary, because a stripped binary no longer contains the names.

### 13.8.4 `.github/workflows/nightly.yml`

**Triggers:** a daily schedule at 03:00 UTC, and manual dispatch.

Jobs:
1. **`gpu-windows`**, on a self-hosted runner labelled `[self-hosted, windows, gpu]`: builds `release`, then runs the `Gpu` suite of `BasaltTests` with `--golden-mode loose`, the `Editor` label, the FeatureTest script tests, and `Slow`.
2. **`gpu-macos-moltenvk`**, on `[self-hosted, macos, arm64, gpu]`: the same steps, with the MoltenVK ICD.
3. **`gpu-macos-kosmickrisp`**, on the same runner: the same steps with `VK_DRIVER_FILES` set to the KosmicKrisp ICD shipped in the Vulkan SDK. The job has `continue-on-error: true` until Open Question Q2 is decided.

**Why the `Gpu` suite is run directly and not through CTest.** `doctest_discover_tests` registers every case with no arguments, so CTest has no way to hand `BasaltTests` a flag, and `--golden-mode` is one of the test executables' own flags (§13.1.2) -- the editor does not declare it and refuses an unknown option with exit 2 (§3.13). The loose thresholds of §13.5.3 exist for exactly these runners: the committed goldens were generated on lavapipe, where the same build reproduces them pixel for pixel, and a real rasteriser is allowed to differ along every high-contrast edge. §13.5.4's `BasaltEditorTests -tc="FeatureTest: goldens"` names a case that does not exist -- the FeatureTest project has no golden image of its own -- so nothing there needs loosening either, and the FeatureTest step is the script tests, which compare no image.

A runner that is not the machine the job is for fails a step that says so before it builds anything: the KosmicKrisp job locates its ICD manifest under `$VULKAN_SDK` and fails when there is none, and the MoltenVK job fails when the SDK has no `libMoltenVK.dylib`. A GPU job that landed on the wrong machine and reported a wall of driver errors would name nothing.
4. **`perf-baseline`**, on both self-hosted GPU runners:
   - runs `BasaltEditor --headless --project Tests/Projects/FeatureTest/FeatureTest.bsproj --benchmark 600 --size 1920x1080 --benchmark-report perf.json`;
   - compares the result with the previous nightly's artifact using `Tools/ci/compare_perf.py`;
   - a regression of more than 10% in CPU frame time, or in any pass's GPU time, creates an issue labelled `perf-regression` via `gh issue create`.
5. **`fuzz`**, in the container: builds the `ci-linux-clang-fuzz` preset (libFuzzer + ASan) and runs `SceneFuzzer` and `JsonRpcFuzzer` for 10 minutes each, starting from the committed corpora. Crashing inputs are uploaded as artifacts and fail the job.
6. **`tsan`**, in the container (added in M16): the `ci-linux-clang-tsan` preset, building `BasaltTests`
   and `BasaltEditorTests` and then running every test that is not labelled `Gpu` or `Slow`
   (`ctest -LE "Gpu|Slow"`). A TSan run is five to fifteen times slower than a normal one, so the GPU
   suites do not fit a nightly and the races worth hunting nightly are the ones in code every
   platform shares. TSan switches address-space layout randomisation off for itself at start-up with
   the `personality()` syscall; a container or sandbox that refuses it makes every TSan binary abort
   inside the runtime, which reads exactly like a crash in the engine, so the job checks that the
   syscall is permitted first and fails with a message that says so.

**Merge rule:** all `ci.yml` jobs must be green.
- Branch protection on `main` requires `format`, `linux-gcc`, `linux-clang-asan`, `windows` and `macos`.
- `linux-clang-tidy` is required on pull requests.
- Nightly failures open issues but do not block merges.

## 13.9 Performance baseline (non-gating in 1.0, tracked)

**Scenario:** `AllFeatures.scene` at 1920×1080 with the Medium preset, on the nightly runners: 600 measured frames after a 120-frame warm-up.

**Recorded per run** in `perf.json`, written by `BasaltEditor --benchmark 600 --benchmark-report <path>` in the `PerfReport` format of [10-Editor.md §10.1.4](10-Editor.md):
- CPU frame time: mean, p95 and p99;
- mean GPU time per pass;
- draw calls, instances and triangles;
- GPU memory and Lua memory.

**Targets:** 60 fps (16.6 ms at p95) on a GTX 1660 / RX 5600-class GPU and on an Apple M1.
