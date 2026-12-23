# 02 — Repository Layout, CMake, Dependencies, Platforms

This chapter is the build contract. A developer who follows it exactly gets a tree that configures, builds and tests on all three platforms. Every version, option and target name below is fixed. Change one only through the dependency-upgrade procedure in §2.3.4.

## 2.1 Repository layout

```
/
├── AGENTS.md                  # Agent/developer guide (see 15-AgentsAndSkills.md)
├── CLAUDE.md                  # Exactly one line: @AGENTS.md
├── README.md                  # Short: what it is, quick build, links to AGENTS.md and DESIGN.md
├── DESIGN.md                  # This spec's index
├── LICENSE                    # MIT
├── CMakeLists.txt             # Top level (full text in §2.2.3)
├── CMakePresets.json          # Full text in §2.2.4
├── .clang-format  .clang-tidy  .editorconfig  .gitattributes  .gitignore
├── cmake/
│   ├── CompilerOptions.cmake  # bs_set_compiler_options() (full text in §2.2.5)
│   ├── Dependencies.cmake     # every FetchContent declaration + vendored lib targets (§2.3)
│   ├── Shaders.cmake          # ShaderMake invocation, shader blob install (§2.2.7)
│   ├── Platform.cmake         # per-OS settings, macOS bundle helpers (§2.4)
│   └── Testing.cmake          # doctest discovery, CTest labels (§2.2.8)
├── ThirdParty/                # Vendored libraries, each folder has VERSION.txt + LICENSE (§2.3.2)
│   ├── stb/  cgltf/  miniaudio/  mikktspace/  tinyexr/  doctest/  xxhash/  imgui-cmake/  imguizmo-cmake/
├── Basalt/
│   ├── CMakeLists.txt
│   ├── Source/
│   │   ├── bspch.h  bspch.cpp
│   │   └── Basalt/
│   │       ├── Core/          # Application, Layer, LayerStack, Log, Assert, Base, UUID, Result,
│   │       │                  # Timestep, Timer, ThreadPool, Events/, Input, Window, CommandLine,
│   │       │                  # LinearAllocator, Math
│   │       ├── Platform/      # GlfwWindow, HeadlessWindow, FileWatcher, PlatformUtils, CrashHandler
│   │       ├── FileSystem/    # FileSystem, VirtualFileSystem, PakArchive, PakWriter
│   │       ├── Reflection/    # FieldDescriptor, ComponentDescriptor, ComponentRegistry, ReflectionMacros
│   │       ├── Serialization/ # JsonUtils, JsonMigrations, BinaryStream, SceneSerializer
│   │       ├── Asset/         # AssetHandle, AssetMetadata, AssetManagerBase, RuntimeAssetManager,
│   │       │                  # BuiltinAssets, asset types (Mesh, Texture2D, Material, EnvironmentMap,
│   │       │                  # AudioClip, Font, ScriptAsset, Prefab, SceneAsset)
│   │       ├── Scene/         # Scene, Entity, Components, Prefab, SceneCamera, TransformSystem
│   │       ├── Renderer/      # GraphicsDevice, ShaderLibrary, PipelineCache, SceneRenderer,
│   │       │                  # Passes/, RenderScene, DebugRenderer, OverlayRenderer
│   │       ├── Physics/       # PhysicsSystem, JoltLayers, ShapeFactory, ContactListener
│   │       ├── Audio/         # AudioEngine, AudioSourceInstance
│   │       ├── Scripting/     # ScriptEngine, ScriptInstance, ScriptApiRegistry, Bindings/
│   │       └── Project/       # Project, ProjectSettings
│   ├── Shaders/               # HLSL sources + Shaders.cfg (ShaderMake config)
│   └── Resources/             # Engine assets: Fonts/, HDRIs/, Icons/, Branding/DefaultIcon.png, Windows/app.manifest
│                              # (primitive meshes and the BRDF LUT are generated in code)
├── Editor/
│   ├── CMakeLists.txt
│   ├── Shaders/               # editor-only HLSL + Shaders.cfg (grid, outline, icons, entity IDs, ImGui) (§2.2.7)
│   └── Source/
│       ├── EditorApp.cpp      # main() for BasaltEditor
│       └── Editor/
│           ├── EditorLayer.*, EditorContext.*, Selection.*, EditorCamera.*
│           ├── ImGui/         # ImGuiLayer, ImGuiRendererNvrhi, Theme, Widgets
│           ├── Panels/        # One class per panel listed in 10-Editor.md §10.3
│           ├── Commands/      # EditorCommand types, UndoStack
│           ├── Rpc/           # RpcServer, CommandRegistry, Handlers/ (one file per namespace)
│           ├── AssetPipeline/ # EditorAssetManager, Importers/, Cooker, DerivedDataCache
│           ├── Gizmos/        # ImGuizmo integration, picking pass, outline pass
│           ├── Testing/       # Lua test runner, coverage tracking
│           └── Export/        # Exporter, platform packagers
├── Runtime/
│   ├── CMakeLists.txt
│   ├── Resources/             # Runtime.rc, DefaultIcon.ico (Windows resources)
│   └── Source/RuntimeApp.cpp, RuntimeLayer.h, RuntimeLayer.cpp
├── Tools/
│   ├── basaltctl/             # Agent CLI + MCP stdio server (CMakeLists.txt, Source/)
│   ├── run_all_tests.sh       # Every test layer in CI order (macOS/Linux)
│   ├── run_all_tests.ps1      # Same for Windows (PowerShell 7)
│   ├── update_goldens.sh      # Regenerates golden images in the pinned-lavapipe container
│   ├── check_dist_symbols.py  # Fails if the Dist runtime's linker map contains editor symbols (01 §1.5)
│   ├── check_shader_permutations.py # Fails if Shaders.cfg defines and 06 §6.3.3 disagree (§2.2.7)
│   ├── check_test_list.py     # Fails if a required test name of 13 is missing from the test binaries
│   ├── generate_test_data.py  # Regenerates the generated files in Tests/Data/ (13 §13.3.1)
│   ├── generate_fuzz_corpus.py # Regenerates Tests/Data/Fuzz/ (seed 1234)
│   ├── check_includes.py      # Enforces the Basalt/ ↛ Editor/ include boundary (Python 3.10+)
│   └── ci/                    # CI support (13 §13.8)
│       ├── Dockerfile         # The Linux CI container image
│       ├── IMAGE_VERSION      # Tag of that image
│       ├── versions.env       # Pinned tool versions shared by the workflows
│       ├── vulkan-sdk.sha256  # Checksums of the Vulkan SDK installers
│       ├── install_vulkan_sdk.sh   # SDK install for macOS/Linux
│       ├── install_vulkan_sdk.ps1  # SDK install for Windows
│       ├── show_test_failures.py   # Prints the JUnit report of a failing test (13 §13.8)
│       ├── show_build_errors.py    # Annotates a failed build's log lines on the run (13 §13.8)
│       └── compare_perf.py    # Nightly performance comparison
├── Tests/
│   ├── Common/                # Shared test helpers: TestEnvironment, GpuTestContext, ImageCompare, TestUtils, FakeClock
│   ├── Basalt/                # BasaltTests sources, one folder per subsystem; TestMain.cpp
│   ├── Editor/                # BasaltEditorTests (headless editor + RPC); TestMain.cpp
│   │   └── Common/            # Editor test helpers: HeadlessEditorFixture, RpcTestClient
│   ├── Fuzz/                  # SceneFuzzer.cpp, JsonRpcFuzzer.cpp (built only with BS_BUILD_FUZZERS)
│   ├── Data/                  # Test inputs (13 §13.3.1)
│   │   ├── glTF/              # Khronos sample models + expected.json
│   │   ├── HDRI/              # 1K HDRIs, Constant_Grey_64.hdr, SOURCES.md
│   │   ├── Textures/          # generated PNGs
│   │   ├── Audio/             # generated WAV/OGG/MP3/FLAC
│   │   ├── Fonts/             # TestFont.ttf, LICENSE.txt
│   │   ├── Scenes/Valid/      # serializer fixtures
│   │   ├── Scenes/Migrations/V1/ # migration fixtures
│   │   ├── Fuzz/Scenes/       # 200-file scene corpus
│   │   ├── Fuzz/Rpc/          # JSON-RPC request corpus
│   │   └── Lua/               # scripting fixtures
│   ├── Projects/FeatureTest/  # The "every feature" project (see 13-Testing.md)
│   ├── Projects/Samples/      # Small sample games used as integration tests
│   └── Goldens/               # Reference images (PNG) for render tests + manifest.json
├── Docs/
│   ├── design/                # This specification (moved here from the old lower-case docs/ in M0)
│   ├── ThirdParty.md          # One section per dependency: version, license, why (§2.3.4)
│   ├── ScriptingAPI.md        # Generated from the binding registry
│   ├── AgentCommands.md       # Generated from the RPC command registry
│   └── AgentGuide.md          # How an agent builds a game end to end
├── .claude/skills/            # Dev skills (see 15-AgentsAndSkills.md)
└── .github/workflows/         # ci.yml, nightly.yml
```

The spec used to live in the lower-case `docs/design/` folder. macOS and Windows file systems are case-insensitive, so the move to `Docs/design/` in M0 was done in two steps: `git mv docs Docs_tmp && git mv Docs_tmp Docs`. **Done.**

### 2.1.1 File and folder rules

- One primary class per `.h`/`.cpp` pair. The file is named after the class in PascalCase (`SceneRenderer.h`).
- Headers that only declare data (for example `Components.h`, `KeyCodes.h`) may hold several types.
- Includes use the path from the target's `Source/` folder, for example `#include "Basalt/Renderer/SceneRenderer.h"` and `#include "Editor/Panels/InspectorPanel.h"`.
- First-party source files are UTF-8 without BOM, LF line endings, with a final newline (`.editorconfig` + `.gitattributes`: `* text=auto eol=lf`, and `*.png *.hdr *.exr *.glb *.ttf *.otf *.wav *.ogg *.mp3 *.flac binary`).
- Every `CMakeLists.txt` lists its sources explicitly. `file(GLOB)` is forbidden: globbing misses new files until reconfigure and hides deleted ones.

### 2.1.2 `.gitignore` (complete)

The root `.gitignore` holds exactly these patterns, in this order:

| Pattern | Why |
|---|---|
| `/build/`, `/out/` | build directories (one per preset, §2.2.2) and IDE output |
| `/.vs/`, `/.vscode/`, `/.idea/`, `*.user` | IDE state |
| `/CMakeUserPresets.json` | per-developer preset overrides (§2.2.4) |
| `.DS_Store` | macOS Finder metadata |
| `**/Cache/`, `**/Build/`, `**/.basalt/` | game-project state. A comment line above them says they are also generated into every new project's `.gitignore` |

## 2.2 CMake structure

### 2.2.1 Tool versions

| Tool | Minimum | CI uses | Why the minimum |
|---|---|---|---|
| CMake | **3.30.0** | 3.31.6 (`pip install cmake==3.31.6`) | ShaderMake requires 3.30; FetchContent `SYSTEM` (3.25) and `EXCLUDE_FROM_ALL` (3.28) |
| Ninja | 1.11.0 | 1.13.2 (`pip install ninja==1.13.2`; the PyPI package has no 1.12 release) | Generator for every preset |
| Python | 3.10 | 3.12 | `Tools/check_includes.py`, `Tools/check_dist_symbols.py`, `Tools/check_shader_permutations.py`, `Tools/update_goldens.sh` helpers (standard library only, no pip packages) |
| Git | 2.30 | runner default | FetchContent |
| Vulkan SDK | **1.4.363.1** (exact; see §2.3.1) | 1.4.363.1 | DXC, validation layers, MoltenVK, loader |

### 2.2.2 Language and global settings

- C++20, `CMAKE_CXX_STANDARD 20`, `CMAKE_CXX_STANDARD_REQUIRED ON`, `CMAKE_CXX_EXTENSIONS OFF`. C code (Lua is compiled as C++, see §2.3.3; stb, miniaudio, mikktspace and cgltf as C) uses C11.
- Build type names: `Debug`, `Release`, `Dist`. **One build directory per preset, single-config Ninja generator.** Multi-config generators are not used: Jolt, ASan and Dist need options that differ per configuration at configure time.
- `CMAKE_POLICY_DEFAULT_CMP0077 NEW` is set before any dependency is added. Our plain `set(OPTION value)` calls then override `option()` defaults in subprojects whose own `cmake_minimum_required` predates policy CMP0077 (NVRHI declares 3.11).
- `CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL"` (dynamic CRT, `/MD` and `/MDd`) for every target, third-party included. Mixing CRTs is a link error by design.
- `CMAKE_POSITION_INDEPENDENT_CODE ON` (Linux/macOS), so that `-static-libstdc++` linking and sanitizers work uniformly.
- Output folders: `CMAKE_RUNTIME_OUTPUT_DIRECTORY = ${CMAKE_BINARY_DIR}/bin`, `CMAKE_LIBRARY_OUTPUT_DIRECTORY` and `CMAKE_ARCHIVE_OUTPUT_DIRECTORY = ${CMAKE_BINARY_DIR}/lib`.
- **Dist configuration:** its flags are copied from Release at configure time (§2.2.3). `CMAKE_INTERPROCEDURAL_OPTIMIZATION_DIST ON` (LTO). `CMAKE_MAP_IMPORTED_CONFIG_DIST "Release;RelWithDebInfo;"`, so imported targets such as `Vulkan::Vulkan` resolve.

### 2.2.3 Top-level `CMakeLists.txt`

The root `CMakeLists.txt` does the following, **in this order**. The order matters: steps 2–3 must run before `project()`, and step 8 before any target exists.

1. Require CMake **3.30**.
2. Set `CMAKE_POLICY_DEFAULT_CMP0077` to `NEW` (§2.2.2).
3. On an Apple host only, set two cache variables: `CMAKE_OSX_DEPLOYMENT_TARGET = "13.3"` and `CMAKE_OSX_ARCHITECTURES = "arm64"` (arm64 only in 1.0).
4. `project(Basalt)` with version **0.1.0**, description `"Basalt - 3D game engine"`, languages C and CXX — plus **OBJC on Apple hosts**: nfd (`nfd_cocoa.m`) and GLFW (`cocoa_*.m`) ship Objective-C sources and neither enables the language project-wide, so without OBJC in `project()` the generate step fails with `Missing variable is: CMAKE_OBJC_COMPILE_OBJECT` (seen on the first macOS configure).
5. Check the build type:
   - top-level project with no `CMAKE_BUILD_TYPE` → fatal error `Use a preset: cmake --preset debug | release | dist | asan (see CMakePresets.json)`;
   - a build type other than `Debug`, `Release` or `Dist` → fatal error `CMAKE_BUILD_TYPE must be one of: Debug;Release;Dist`.
6. Declare the options in the table below. Then, if the build type is `Dist` and `BS_BUILD_EDITOR` or `BS_BUILD_TESTS` is on → fatal error `Dist builds only BasaltRuntime: configure with -DBS_BUILD_EDITOR=OFF -DBS_BUILD_TESTS=OFF (the 'dist' preset does this)`.
7. Global settings: C++20 required with extensions off; C11 required; the MSVC runtime, position-independent code and output folders exactly as in §2.2.2; `CMAKE_EXPORT_COMPILE_COMMANDS ON` (clang-tidy and IDEs read it).
8. Define the **Dist** configuration:
   - copy `CMAKE_<LANG>_FLAGS_RELEASE` into `CMAKE_<LANG>_FLAGS_DIST` for C and CXX;
   - copy `CMAKE_<KIND>_LINKER_FLAGS_RELEASE` into `CMAKE_<KIND>_LINKER_FLAGS_DIST` for EXE, SHARED, MODULE and STATIC;
   - all of these are written as forced cache strings;
   - turn on `CMAKE_INTERPROCEDURAL_OPTIMIZATION_DIST`;
   - set `CMAKE_MAP_IMPORTED_CONFIG_DIST` to `Release;RelWithDebInfo;` (empty last entry = fall back to the imported target's untyped location).
9. If `BS_ENABLE_SANITIZERS` is on:
   - it requires a non-MSVC compiler and the `Debug` build type, otherwise fatal error `BS_ENABLE_SANITIZERS requires Linux/macOS and CMAKE_BUILD_TYPE=Debug`;
   - global compile options: `-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined`;
   - global link options: `-fsanitize=address,undefined`.
10. Append `<repo>/cmake` to `CMAKE_MODULE_PATH` and include, in order: `CompilerOptions` (§2.2.5), `Platform` (§2.4), `Dependencies` (§2.3.3), `Shaders` (§2.2.7).
11. Add the subdirectories:
    - always `Basalt` and `Runtime`;
    - if `BS_BUILD_EDITOR`: `Editor` and `Tools/basaltctl`;
    - if `BS_BUILD_TESTS`: call `enable_testing()`, include `Testing` (§2.2.8), then add `Tests`.

**Options** (all `BOOL`):

| Option | Default | Effect |
|---|---|---|
| `BS_BUILD_EDITOR` | `ON` | builds `BasaltEditor`, `BasaltEditorLib`, `basaltctl`, the editor shaders and editor tests |
| `BS_BUILD_TESTS` | `ON` | builds `BasaltTests` and `BasaltEditorTests` and registers them with CTest |
| `BS_ENABLE_PROFILING` | `OFF` | fetches Tracy, links `Tracy::TracyClient` and defines `BS_ENABLE_PROFILING=1` |
| `BS_WARNINGS_AS_ERRORS` | `ON` | adds `/WX` or `-Werror` to first-party targets |
| `BS_ENABLE_SANITIZERS` | `OFF` | ASan + UBSan on every target (Linux/macOS, Debug only; step 9) |
| `BS_ENABLE_TSAN` | `OFF` | ThreadSanitizer on every target: global compile option `-fsanitize=thread -fno-omit-frame-pointer`, link option `-fsanitize=thread`. Clang on Linux, Debug only; fatal error if combined with `BS_ENABLE_SANITIZERS` |
| `BS_BUILD_FUZZERS` | `OFF` | builds the libFuzzer targets `SceneFuzzer` and `JsonRpcFuzzer` (§2.2.8). Requires Clang, `BS_ENABLE_SANITIZERS` and `BS_BUILD_EDITOR`; adds the global compile option `-fsanitize=fuzzer-no-link` |
| `BS_TEST_SELF_TEST_PROBES` | `ON` | compiles the probe tests used by `Testing: expected log errors are enforced` into `BasaltTests` (§2.2.8) |

### 2.2.4 `CMakePresets.json`

Every preset uses Ninja. Windows presets must be run from a "x64 Native Tools Command Prompt for VS 2022" or a shell where `vcvars64.bat` has run; CI uses `ilammy/msvc-dev-cmd@v1`.

File-level settings: presets schema `"version": 6`, `cmakeMinimumRequired` 3.30.0.

All configure presets inherit a hidden preset `base`, which sets:
- generator `Ninja`;
- `binaryDir` = `${sourceDir}/build/${presetName}`;
- cache variable `FETCHCONTENT_BASE_DIR` = `${sourceDir}/build/_deps`, so all presets share one download of the dependencies.

**Configure presets** (each has a build preset of the same name):

| Name | Display name | Host condition | Cache variables |
|---|---|---|---|
| `debug` | Debug | any | `CMAKE_BUILD_TYPE=Debug` |
| `release` | Release | any | `CMAKE_BUILD_TYPE=Release` |
| `dist` | Dist (runtime only) | any | `CMAKE_BUILD_TYPE=Dist`, `BS_BUILD_EDITOR=OFF`, `BS_BUILD_TESTS=OFF` |
| `asan` | Debug + ASan/UBSan (Linux/macOS) | `${hostSystemName}` ≠ `Windows` | `CMAKE_BUILD_TYPE=Debug`, `BS_ENABLE_SANITIZERS=ON` |
| `ci-linux-gcc` | — | `Linux` | `CMAKE_BUILD_TYPE=Release`, `CMAKE_C_COMPILER=gcc-13`, `CMAKE_CXX_COMPILER=g++-13` |
| `ci-linux-clang` | — | `Linux` | `CMAKE_BUILD_TYPE=Debug`, `CMAKE_C_COMPILER=clang-18`, `CMAKE_CXX_COMPILER=clang++-18`, `BS_ENABLE_SANITIZERS=ON` |
| `ci-windows` | — | `Windows` | `CMAKE_BUILD_TYPE=Release`, `CMAKE_C_COMPILER=cl`, `CMAKE_CXX_COMPILER=cl` |
| `ci-macos` | — | `Darwin` | `CMAKE_BUILD_TYPE=Release` |
| `ci-linux-clang-fuzz` | — | `Linux` | `CMAKE_BUILD_TYPE=Debug`, `CMAKE_C_COMPILER=clang-18`, `CMAKE_CXX_COMPILER=clang++-18`, `BS_ENABLE_SANITIZERS=ON`, `BS_BUILD_FUZZERS=ON` (nightly; libFuzzer + ASan) |
| `ci-linux-clang-tsan` | — | `Linux` | `CMAKE_BUILD_TYPE=Debug`, `CMAKE_C_COMPILER=clang-18`, `CMAKE_CXX_COMPILER=clang++-18`, `BS_ENABLE_TSAN=ON` (nightly) |

The `dist` preset's runtime writes a linker map (§2.2.6).

**Test presets:** `debug`, `release` and `asan`, each bound to the configure preset of the same name, with `output.outputOnFailure = true`.

Typical use: `cmake --preset debug`, `cmake --build --preset debug`, `ctest --preset debug`.

Developers put machine-specific overrides (for example a different `FETCHCONTENT_BASE_DIR`) in an untracked `CMakeUserPresets.json`.

### 2.2.5 `cmake/CompilerOptions.cmake`

The file defines one function, `bs_set_compiler_options(<target>)`. Every **first-party** target calls it right after `add_library`/`add_executable`. Third-party targets never get these flags.

The function does three things:
1. requires the `cxx_std_20` compile feature (PUBLIC);
2. adds the PUBLIC compile definitions below;
3. adds the PRIVATE compile and link flags below.

**Compile definitions** (PUBLIC, so every dependent target sees them):

| Definition | When |
|---|---|
| `BS_DEBUG=1` | Debug |
| `BS_RELEASE=1` | Release |
| `BS_DIST=1` | Dist |
| `BS_ENABLE_ASSERTS=1` | Debug and Release (not Dist) |
| `BS_PLATFORM_WINDOWS=1`, `NOMINMAX`, `WIN32_LEAN_AND_MEAN`, `_CRT_SECURE_NO_WARNINGS` | Windows |
| `BS_PLATFORM_MACOS=1` | macOS |
| `BS_PLATFORM_LINUX=1` | Linux |
| `BS_ENABLE_PROFILING=1` | option `BS_ENABLE_PROFILING` is on |

NOTE: in Dist the `*_TRACE` and `*_TRACE_TAG` logging macros expand to nothing ([03-CoreSystems.md §3.2.2](03-CoreSystems.md)), so a local a statement only mentions inside one of them is unused, and `-Werror` — plus `/W4 /WX` on MSVC, which reports the same shape as C4189 — stops the build. That only shows up in the Dist preset, which no Linux job builds, so the variable takes `[[maybe_unused]]`. The Dist job of §13.8.2 is the only place the preset is built on all three OSes.

**Compiler and linker flags** (PRIVATE):

| | MSVC | GCC / Clang / AppleClang |
|---|---|---|
| Always | `/W4 /permissive- /Zc:__cplusplus /Zc:preprocessor /utf-8 /MP /EHsc /wd4100 /wd4201` | `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion -Wnon-virtual-dtor -Wold-style-cast -Woverloaded-virtual -Wnull-dereference -Wno-unused-parameter` |
| `BS_WARNINGS_AS_ERRORS` on | `/WX` | `-Werror` |
| Release and Dist, compile | `/Zi /O2` | `-g -O2` |
| Release and Dist, link | `/DEBUG /OPT:REF /OPT:ICF` | — |
| Debug | CMake default (`/Od /Zi`) | CMake default (`-O0 -g`) |

Notes:
- `-Wno-unused-parameter` and `/wd4100` (unreferenced parameter) exist because virtual interfaces with empty default bodies (`virtual void OnUpdate(Timestep ts) {}`) are the Hazel layer pattern.
- `/wd4201` silences "nameless struct/union", which glm's headers trigger.
- Release and Dist keep debug information (`/Zi` + `/DEBUG`, `-g`), so crash dumps and stack traces symbolicate.
- `-Wold-style-cast` enforces the "no C-style casts" style rule ([14-CodeStyle.md §14.3](14-CodeStyle.md)).

Notes:
- `-Wno-unused-parameter` and `/wd4100` exist because virtual interfaces with empty default bodies (`virtual void OnUpdate(Timestep ts) {}`) are the Hazel layer pattern.
- `-Wold-style-cast` enforces the "no C-style casts" style rule ([14-CodeStyle.md §14.3](14-CodeStyle.md)).
- Debug keeps the CMake default `-O0 -g` / `/Od /Zi`.

### 2.2.6 Target definitions

Every first-party library and executable is defined the same way: `add_library`/`add_executable` with an **explicit** source list (it grows per milestone), then `bs_set_compiler_options`, include directories, an optional precompiled header, links and dependencies.

**`Basalt`** (`Basalt/CMakeLists.txt`):

| Property | Value |
|---|---|
| Type | static library |
| Sources | every `.cpp` under `Basalt/Source/`, listed explicitly, plus `Source/bspch.cpp` |
| Include directories | PUBLIC `Basalt/Source` |
| Precompiled header | PRIVATE `Source/bspch.h` |
| PUBLIC links | `glm::glm`, `EnTT::EnTT`, `spdlog::spdlog`, `nlohmann_json::nlohmann_json`, `nvrhi`, `nvrhi_vk`, `Vulkan::Headers` |
| PRIVATE links | `glfw`, `Vulkan::Vulkan`, `Jolt`, `lua_static`, `sol2`, `miniaudio`, `zstd_static`, `stb`, `xxhash`, `ShaderMakeBlob`; `Tracy::TracyClient` only when `BS_ENABLE_PROFILING` is on |
| Windows only | PRIVATE link `delayimp.lib`; INTERFACE link option `/DELAYLOAD:vulkan-1.dll` |
| Build dependency | `BasaltShaders` (§2.2.7) |
| PRIVATE definitions | `BS_VK_BINDING_SHIFT_T/S/B/U` with the values of §2.2.7 |

- `ShaderMakeBlob` is the small static library ShaderMake's top-level CMake always defines (`ShaderMake/ShaderBlob.{h,cpp}`, include root `${shadermake_SOURCE_DIR}`). It is built with our compiler and CRT, independently of `SHADERMAKE_TOOL`.
- **Delay-loading the Vulkan loader** means a machine without it gets the engine's own "Vulkan is not installed" message box (06 §6.2) instead of a Windows "DLL not found" dialog before `main()`. `/DELAYLOAD` is a linker option of the final executable, so it is an INTERFACE link option: it propagates from the static `Basalt` library to `BasaltEditor`, `BasaltRuntime` and the test executables. `GraphicsDevice::Create` calls `LoadLibraryW(L"vulkan-1.dll")` before the first Vulkan call (06 §6.2).

**PUBLIC versus PRIVATE:**
- A dependency is PUBLIC when an Basalt **public header** includes it:
  - glm (math types in signatures);
  - EnTT (`Entity` holds `entt::entity`);
  - spdlog (the logging macros expand to spdlog calls);
  - nlohmann/json (`Result`-returning serialization APIs take `nlohmann::ordered_json`);
  - NVRHI (renderer headers use `nvrhi::` handles; the editor's ImGui backend needs them).
- Everything else is PRIVATE.
- Jolt, Lua/sol2 and miniaudio types never appear in public Engine headers. They are hidden behind `Scope<Impl>` members or forward declarations, so Editor and Runtime do not inherit their compile cost.

| Target | Type | Links (PUBLIC unless marked) |
|---|---|---|
| `Basalt` | static lib | as in the table above |
| `BasaltEditorLib` | static lib | `Basalt`; PRIVATE: `imgui`, `imguizmo`, `nfd`, `httplib::httplib`, `meshoptimizer`, `tinyexr_impl`, `cgltf_impl`, `mikktspace` |
| `BasaltEditor` | executable | PRIVATE `BasaltEditorLib` |
| `BasaltRuntime` | executable | PRIVATE `Basalt`; `WIN32_EXECUTABLE` in Dist; in Dist, a linker map at `<build>/bin/BasaltRuntime.map`: MSVC `/MAP:<path>`, GNU ld and lld `-Wl,-Map=<path>`, Apple ld64 `-Wl,-map,<path>` (read by `Tools/check_dist_symbols.py`, 01 §1.5) |
| `basaltctl` | executable | PRIVATE `nlohmann_json::nlohmann_json`, `httplib::httplib` (no Basalt) |
| `BasaltTests` | executable | PRIVATE `Basalt`, `doctest`; PRIVATE definition `BS_TEST_DATA_DIR="<repo>/Tests/Data"` (absolute, forward slashes) |
| `BasaltEditorTests` | executable | PRIVATE `BasaltEditorLib`, `doctest`; PRIVATE definition `BS_TEST_DATA_DIR` as above |
| `SceneFuzzer` | executable, only with `BS_BUILD_FUZZERS` | PRIVATE `Basalt`; link option `-fsanitize=fuzzer` |
| `JsonRpcFuzzer` | executable, only with `BS_BUILD_FUZZERS` | PRIVATE `BasaltEditorLib`; link option `-fsanitize=fuzzer` |

**Runtime templates for export.** Configurations `release` and `dist` add a post-build step to `BasaltRuntime` (function `bs_stage_runtime_template()` in `Runtime/CMakeLists.txt`). It copies the runtime into `<repo>/build/Runtimes/<Platform>-<Config>/`, where `<Platform>` is `Windows`, `macOS` or `Linux` and `<Config>` is `Release` or `Dist`, together with:
- `runtime.json`: `{ "EngineVersion": "<project version>", "Platform": "<Platform>", "Config": "<Config>", "PakFormatVersion": 1 }`, written with `file(GENERATE)`;
- the platform libraries:
  - Windows: `vcruntime140.dll`, `vcruntime140_1.dll`, `msvcp140.dll` from `%VCToolsRedistDir%x64\Microsoft.VC143.CRT\`;
  - macOS: `libvulkan.1.dylib` and `libMoltenVK.dylib` from the SDK's loader directory -- `$VULKAN_SDK/lib` on older SDKs, `$VULKAN_SDK/lib/VulkanLoader/lib` on 1.3.28x and later, which is where the loader moved -- and `MoltenVK_icd.json` from `$VULKAN_SDK/share/vulkan/icd.d`;
  - Linux: none.

`BasaltEditorLib` gets `target_compile_definitions(BasaltEditorLib PRIVATE BS_RUNTIMES_DIR="${CMAKE_SOURCE_DIR}/build/Runtimes")`. That is how a source-built editor finds runtimes to export with ([12-Export.md](12-Export.md)). The developer builds the `dist` preset once before exporting Dist games from a source checkout.

**Windows resources.** `BasaltRuntime` compiles `Runtime/Resources/Runtime.rc`, which holds:
- `RT_GROUP_ICON` id `101` from `Runtime/Resources/DefaultIcon.ico` (7 images: 16, 24, 32, 48, 64, 128, 256 px);
- `RT_VERSION` id `1`;
- the app manifest.

The exporter rewrites these per game ([12-Export.md](12-Export.md)). The source image is `Basalt/Resources/Branding/DefaultIcon.png` (1024×1024, RGBA). The `.ico` is generated from it once and committed.

Runtime file copies (`Basalt/CMakeLists.txt` defines the function `bs_copy_runtime_files(<exe target>)`, which every executable target except `basaltctl` calls). The copy is one shared stamped custom command (target `BasaltRuntimeFiles`), not a POST_BUILD step: a shader-only change re-runs `BasaltShaders` without relinking the executables, and every executable links into the same `bin` directory, so one copy serves all of them.
- copy `Basalt/Resources/` to `bin/Resources/` and `${CMAKE_BINARY_DIR}/Shaders/` to `bin/Shaders/` with `cmake -E copy_directory`; the copies never delete, so a file removed from the source stays in place until a clean build;
- `BasaltEditor` and `BasaltEditorTests` only (`bs_copy_editor_files(<exe target>)` in `Basalt/CMakeLists.txt`): a second stamped command (target `BasaltEditorFiles`, serialized after the runtime copy because both write into the same `Shaders` tree) copies `${CMAKE_BINARY_DIR}/EditorShaders/` to `bin/Shaders/Editor/` (§2.2.7) and `Editor/Resources/` to `bin/Resources/Editor/`, plus `Docs/AgentGuide.md` to `bin/Resources/Editor/Docs/` so that `engine.docs` (11-AgentControl.md §11.4.1) can serve the agent guide from beside the editor it is answering for.

At startup the engine finds both folders relative to the executable path (`PlatformUtils::GetExecutableDirectory()`), which is what makes `engine://` the same tree in the editor, the runtime and the tests.

### 2.2.7 Shaders (`cmake/Shaders.cmake`)

**Binding-shift variables** (CMake variables, also passed to `Basalt` as compile definitions of the same name):

| Variable | Value | Must equal |
|---|---|---|
| `BS_VK_BINDING_SHIFT_T` | 0 | `nvrhi::VulkanBindingOffsets::shaderResource` |
| `BS_VK_BINDING_SHIFT_S` | 128 | `::sampler` |
| `BS_VK_BINDING_SHIFT_B` | 256 | `::constantBuffer` |
| `BS_VK_BINDING_SHIFT_U` | 384 | `::unorderedAccess` |

**Shader targets.** Both are custom targets that run `${SHADERMAKE_PATH}` and depend on the `ShaderMake` target:

| Target | Built when | `--config` | `--out` | Extra `--include` (searched first) |
|---|---|---|---|---|
| `BasaltShaders` | always | `Basalt/Shaders/Shaders.cfg` | `${CMAKE_BINARY_DIR}/Shaders` | — |
| `EditorShaders` | `BS_BUILD_EDITOR` on | `Editor/Shaders/Shaders.cfg` | `${CMAKE_BINARY_DIR}/EditorShaders` | `Editor/Shaders` |

**ShaderMake arguments common to both targets** (06 §6.3.1 says why each is required):

| Argument | Value |
|---|---|
| `--platform` | `SPIRV` |
| `--binaryBlob` | (flag) |
| `--compiler` | `${SHADERMAKE_DXC_VK_PATH}` |
| `--vulkanVersion` | `1.3` |
| `--vulkanMemoryLayout` | `dx` |
| `--tRegShift`, `--sRegShift`, `--bRegShift`, `--uRegShift` | the four binding-shift variables above |
| `--shaderModel` | `6_0` |
| `--WX` | (flag) |
| `--matrixRowMajor` | (flag) |
| `--include` | `Basalt/Shaders` |
| `--optimization` | `0` in Debug, `3` otherwise |
| `--embedPDB` | Debug only |

- **`--binaryBlob`** writes one file per entry point, `<File>_<Entry>.spirv`, holding every permutation of that entry point. The engine extracts a permutation with `ShaderMake::FindPermutationInBlob` from the `ShaderMakeBlob` library, which `Basalt` links (§2.2.6) ([06-Renderer.md §6.3.1](06-Renderer.md)).
- **`--vulkanMemoryLayout dx`** passes `-fvk-use-dx-layout` to DXC, so buffer layouts follow D3D rules (06 §6.3.1).
- **`--matrixRowMajor`** maps to DXC `-Zpr` ("pack matrices in row-major order"). Verified with standalone `dxc` at the pinned SDK: for the engine's shader syntax it changes neither the emitted instructions nor the `ColMajor` decorations — the glm-compatible column-major layout comes from `--vulkanMemoryLayout dx` (`-fvk-use-dx-layout`), and keeping products correct is `mul(vector, matrix)` everywhere (06 §6.3.1).
- **Rebuild tracking:** ShaderMake's per-permutation `.deps` files record only the top-level source file for DXC (pinned commit d7550f0 reads compiler-reported dependencies for Slang and Metal only; DXC has none), so a shared `.hlsli` change would never recompile the permutations that include it. Both targets therefore list every source and shared include as a CMake dependency (ninja re-runs ShaderMake on any of them) and run `cmake/invalidate_shader_deps.cmake` first: it hashes the inputs with `cmake -E md5sum` and deletes ShaderMake's `.deps` files when the hash changed since the previous run, forcing one full recompile. Top-level source edits stay per-permutation incremental (16 §M2.4).
- **Two runs, two output folders:**
  - `BasaltShaders` writes to `${CMAKE_BINARY_DIR}/Shaders/`. `Basalt` depends on it (`add_dependencies(Basalt BasaltShaders)`).
  - `EditorShaders` writes to `${CMAKE_BINARY_DIR}/EditorShaders/`. `BasaltEditorLib` depends on it (`add_dependencies(BasaltEditorLib EditorShaders)`).
  - The runtime-file copy (§2.2.6) puts the engine set in `<exe dir>/Shaders/` for every executable, and the editor set in `<exe dir>/Shaders/Editor/` for `BasaltEditor` and `BasaltEditorTests` only. Editor shaders are therefore `engine://Shaders/Editor/<File>_<Entry>.spirv`, which `ShaderLibrary::Get("Editor/Grid", "GridPS", ...)` loads. They never exist next to a runtime.
- Editor shader sources may `#include` the engine's `Common/*.hlsli`, because both include directories are passed. Editor includes are searched first.
- **Permutation check:** `Tools/check_shader_permutations.py` runs in CI (13). It parses both `Shaders.cfg` files and the define table in 06 §6.3.3, and fails if a `-D` name used in a `Shaders.cfg` file is not a row in the table, or a table row names no `Shaders.cfg` entry. Exit code 0 = consistent, 1 = mismatch (one line per problem on stderr), 2 = a file could not be read or parsed.

- The four shift values are NVRHI's `VulkanBindingOffsets` defaults (verified in `nvrhi.h` at the pinned commit: 0/128/256/384).
- `GraphicsDevice` creates binding layouts with those defaults and a `static_assert` in `Renderer/BindingOffsets.h` mirrors the CMake values through generated defines (`target_compile_definitions(Basalt PRIVATE BS_VK_BINDING_SHIFT_T=${BS_VK_BINDING_SHIFT_T} ...)`), so the two sides cannot drift.
- `SHADERMAKE_DXC_VK_PATH` is set by ShaderMake's CMake (`SHADERMAKE_FIND_DXC_VK=ON`, which finds `dxc` in the Vulkan SDK). If it is empty, configuration fails with: `DXC not found: install Vulkan SDK 1.4.363.1 and set VULKAN_SDK`.

### 2.2.8 Tests (`cmake/Testing.cmake`)

The file includes `ThirdParty/doctest/doctest.cmake`, the vendored copy of doctest's `scripts/cmake/doctest.cmake`. It defines one function, `bs_add_test_executable(<target>)`, which every test executable calls. The function:
1. calls `bs_set_compiler_options(<target>)`;
2. calls `doctest_discover_tests(<target> ADD_LABELS 1 JUNIT_OUTPUT_DIR ${CMAKE_BINARY_DIR}/test-results)`:
   - `ADD_LABELS 1` turns doctest test-suite names into CTest labels (`Unit`, `Gpu`, `Editor`, `Slow`);
   - `JUNIT_OUTPUT_DIR` makes CTest write one JUnit XML file per test into `<build>/test-results/`.

**Test data path.** Both test executables get the PRIVATE compile definition `BS_TEST_DATA_DIR`, the absolute path of `Tests/Data` with forward slashes. Tests find their inputs through it and never depend on the working directory.

**Self-test probes.** With `BS_TEST_SELF_TEST_PROBES` on (the default), `BasaltTests` also compiles `Tests/Basalt/Testing/SelfTestProbes.cpp` and gets the definition `BS_TEST_SELF_TEST_PROBES=1`. That file holds the two probe test cases of `Testing: expected log errors are enforced` ([13-Testing.md §13.3.2](13-Testing.md)), in the doctest suite `SelfTestProbe`. They are marked skipped, so a normal run never executes them; the enforcing test runs them in a nested doctest run. With the option off, neither the probes nor the enforcing test are compiled.

**Fuzz targets** (only with `BS_BUILD_FUZZERS`; run by the nightly `fuzz` job, 13 §13.8.4). Neither is registered with CTest.

| Target | Source | Input | Corpus |
|---|---|---|---|
| `SceneFuzzer` | `Tests/Fuzz/SceneFuzzer.cpp` | the bytes are parsed as a scene file and deserialized into a fresh `Scene` | `Tests/Data/Fuzz/Scenes/` |
| `JsonRpcFuzzer` | `Tests/Fuzz/JsonRpcFuzzer.cpp` | the bytes are handed to the RPC request parser and dispatcher of a headless, null-GPU editor, exactly as an HTTP body would be | `Tests/Data/Fuzz/Rpc/` |

Both corpora are generated by `Tools/generate_fuzz_corpus.py` (seed 1234) and committed. A fuzz target passes when no input crashes it or triggers a sanitizer report; error results are expected.

doctest is vendored (§2.3.2). Its `scripts/cmake/doctest.cmake` and `doctestAddTests.cmake` are copied unchanged from the pinned commit into `ThirdParty/doctest/`.

## 2.3 Third-party dependencies

### 2.3.1 Pinned versions (complete list)

All versions were resolved on 2026-12-12 with `git ls-remote` against the upstream repositories. "HEAD" means the library has no release tags (or none newer than years old), so the default-branch commit at that date is pinned.

**The SHA column is always the commit SHA.** For annotated tags that is the *peeled* value (`git ls-remote <url> "refs/tags/<tag>^{}"`), never the tag-object SHA, because raw-file URLs and shallow fetches need the commit. When upgrading, resolve it with that command.

| # | Library | Version / tag | Commit SHA (full) | License | Method |
|---|---|---|---|---|---|
| 1 | Vulkan SDK (LunarG) | **1.4.363.1** | — (installer) | Apache-2.0 / MIT components | system install |
| 2 | NVRHI | HEAD of `main` (no tags) | `648f745142a929a1a61c91799a3be1f6969bbcf8` | MIT | FetchContent |
| 3 | ShaderMake | HEAD of `main` (no tags) | `d7550f0fc69e724461eafbb0462467f2bec1b708` | MIT | FetchContent (host tool) |
| 4 | GLFW | `3.5.1` | `d9d6f0f1f967807ffade6598ea9a631ebaf37a56` | zlib | FetchContent |
| 5 | glm | `1.0.3` | `8d1fd52e5ab5590e2c81768ace50c72bae28f2ed` | MIT | FetchContent |
| 6 | EnTT | `v3.16.0` | `b4e58bdd364ad72246c123a0c28538eab3252672` | MIT | FetchContent |
| 7 | Jolt Physics | `v5.7.0` | `cf16769bb0ede9c45d57d06068ff0689e9702f5c` | MIT | FetchContent (`SOURCE_SUBDIR Build`) |
| 8 | Lua | `v5.4.9` (github.com/lua/lua mirror) | `312b9efaa1061c2c4cad08554dbc1351c3270eef` | MIT | FetchContent (sources only) + our CMake |
| 9 | sol2 | `v3.5.0` | `9190880c593dfb018ccf5cc9729ab87739709862` | MIT | FetchContent (header-only) |
| 10 | miniaudio | `0.11.26` | `877ea4a7c2601c7b0f2a44e83dfac42e6470fea6` | Public domain or MIT-0 | vendored (`miniaudio.h`, `miniaudio.c`) |
| 11 | spdlog (bundled fmt) | `v1.17.0` | `79524ddd08a4ec981b7fea76afd08ee05f83755d` | MIT | FetchContent |
| 12 | nlohmann/json | `v3.12.0` | `55f93686c01528224f448c19128836e7df245f72` | MIT | FetchContent |
| 13 | cgltf | `v1.15` | `360db1a95480fe102ae9c69b27c5d101167ff5ba` | MIT | vendored (`cgltf.h`) |
| 14 | stb (`stb_image.h` 2.34, `stb_image_write.h` 1.19, `stb_truetype.h` 1.28, `stb_vorbis.c` 1.25) | HEAD of `master` | `21866938dc8288aec83f31bb02e655a0d3847cd7` | Public domain or MIT | vendored |
| 14b | stb_image_resize2 (`stb_image_resize2.h` v2.51; moved out of the stb repo, whose copy under `deprecated/` is outdated) | HEAD of `master` of `github.com/nothings/stb_image_resize` | `a4f303e34a92d1410d510cbe85a1781ce4b8c9fd` | Public domain or MIT | vendored into `ThirdParty/stb/` |
| 15 | tinyexr | `v1.0.13` | `4946b5d92e13bcc8102ac2c8efd129596a90bf75` | BSD-3-Clause | vendored (`tinyexr.h`, `exr_reader.hh`, `streamreader.hh` — the header's `TINYEXR_IMPLEMENTATION` section includes the two helpers) |
| 16 | MikkTSpace | HEAD of `master` | `3e895b49d05ea07e4c2133156cfa94369e19e409` | zlib-style (MikkTSpace license) | vendored (`mikktspace.c/.h`) |
| 17 | meshoptimizer | `v1.3` | `9e1f07b159d3cb777f1c67ed31fc11fd117986f4` | MIT | FetchContent |
| 18 | zstd | `v1.6.0` | `916e8e70b33317d469a41ee837e47317807815c8` | BSD-3-Clause (dual GPLv2; we use BSD) | FetchContent (`SOURCE_SUBDIR build/cmake`) |
| 19 | xxHash | `v0.8.4` | `c87183a77d67f7d37e3d2d1b7eaac5e7c695e4f0` | BSD-2-Clause | vendored (`xxhash.h`) |
| 20 | Dear ImGui | `v1.93.1-docking` | `144727fad6ded3055d388dadc4072c9c25ee1891` | MIT | FetchContent (sources) + our CMake |
| 21 | ImGuizmo | HEAD of `master` | `5b473bc30438dc128520b90b688745bca85c4a91` | MIT | FetchContent (sources) + our CMake |
| 22 | nativefiledialog-extended | `v1.4.1` | `65b2f070a0fcfee0d453a64e770a217ab0b6ff4f` | zlib | FetchContent |
| 23 | cpp-httplib | `v0.70.0` | `1f59c57662156cc07bd7638b68534d90b430dff1` | MIT | FetchContent (header-only) |
| 24 | doctest | `v2.5.3` | `2d0a9359a60c51affe2a9bebb1be1dca47868151` | MIT | vendored (`doctest.h`, `doctest.cmake`) |
| 25 | Tracy | `v0.15.0` | `f2a4f2529e7e71844c9e434b877770a21ecf7587` | BSD-3-Clause | FetchContent (only when `BS_ENABLE_PROFILING=ON`) |

**Version choices that are not simply "latest tag":**
- **Lua 5.4.9, not 5.5.1.** Lua 5.5 changes language semantics (global declarations, among others), and sol2 3.5.0 targets 5.4. The scripting API, the sandbox and the agent-facing docs are specified against 5.4. Moving to 5.5 is a deliberate future upgrade, not a pin bump.
- **EnTT v3.16.0, not v4.0.0.** v4.0.0 is a brand-new major release with API breaks and no patch releases yet. v3.16.0 is the mature end of the 3.x line, and its documentation and wiki match it. EnTT is used only behind `Scene`/`Entity` ([05-ECS-Scene.md §5.1](05-ECS-Scene.md)), so the upgrade to 4.x later touches only `Scene/`.
- **tinyexr v1.0.13, not v3.5.0.** tinyexr 3.x is a multi-file C11 rewrite with no CMake build. v1.0.13 compiles from `tinyexr.h` alone in `TINYEXR_IMPLEMENTATION` mode (it includes the two small helper headers `exr_reader.hh` and `streamreader.hh`, which are vendored with it), and it is all we need: load a float RGB(A) EXR.
- **ImGuizmo HEAD:** the last ImGuizmo tag (1.83) predates current ImGui. The pinned HEAD is the one compiled in CI against the pinned ImGui. If a future ImGui bump breaks it, the upgrade PR pins the newest ImGuizmo commit that compiles. Bumping one never happens without the other.

### 2.3.2 Vendored libraries (`ThirdParty/`)

Each folder contains the upstream file(s) copied byte-for-byte from the pinned commit, the upstream `LICENSE`, and a plain-text `VERSION.txt` file. It is named `.txt` because these folders are compiler include directories and a bare `VERSION` shadows the C++20 `<version>` standard header on case-insensitive file systems (macOS, Windows), breaking any translation unit that includes it. `VERSION.txt` has six `Key: value` lines, in this order:

| Key | Meaning | miniaudio example |
|---|---|---|
| `Library` | library name | `miniaudio` |
| `Upstream` | repository URL | `https://github.com/mackron/miniaudio` |
| `Tag` | tag, or `HEAD` | `0.11.26` |
| `Commit` | full commit SHA (§2.3.1) | `877ea4a7c2601c7b0f2a44e83dfac42e6470fea6` |
| `Files` | copied files, comma-separated | `miniaudio.h, miniaudio.c` |
| `Local modifications` | always `none` | `none` |

**Local modifications are forbidden.** If a fix is needed, upgrade the pin.

Vendored libraries are compiled exactly once each, in an implementation file we own (`ThirdParty/<lib>/<lib>_impl.c[pp]`). That file is compiled into a small static library, so no first-party file ever defines `*_IMPLEMENTATION`. Its warnings are suppressed with `-w` / `/w`.

| Target | Sources | Definitions / notes |
|---|---|---|
| `stb` (static, C) | `stb_impl.c`: `#define STB_IMAGE_IMPLEMENTATION`, `STB_IMAGE_WRITE_IMPLEMENTATION`, `STB_TRUETYPE_IMPLEMENTATION`, `STB_IMAGE_RESIZE_IMPLEMENTATION` then the four includes (`stb_image.h`, `stb_image_write.h`, `stb_truetype.h`, `stb_image_resize2.h`) | PUBLIC include dir `ThirdParty/stb`. `STBI_NO_GIF`, `STBI_NO_PIC`, `STBI_NO_PNM`, `STBI_NO_PSD` (formats we do not import; smaller attack surface). |
| `miniaudio` (static, C) | `miniaudio_impl.c`: `#define STB_VORBIS_HEADER_ONLY`, `#include "../stb/stb_vorbis.c"`, `#include "miniaudio.c"`, `#undef STB_VORBIS_HEADER_ONLY`, `#include "../stb/stb_vorbis.c"` | This is miniaudio's documented way to enable Ogg Vorbis. PUBLIC defs: `MA_NO_ENCODING` (we never encode), `MA_NO_GENERATION`. Linux: links `${CMAKE_DL_LIBS}`, `Threads::Threads`, `m`. macOS: links `-framework CoreFoundation -framework CoreAudio -framework AudioToolbox`. |
| `cgltf_impl` (static, C) | `cgltf_impl.c`: `#define CGLTF_IMPLEMENTATION` + include | Editor only (glTF importer). Built-in primitive meshes are generated in code ([04-AssetSystem.md](04-AssetSystem.md)), so the runtime never parses glTF. |
| `mikktspace` (static, C) | `mikktspace.c` | Editor only (tangent generation at import). |
| `tinyexr_impl` (static, C++) | `tinyexr_impl.cpp`: `#define TINYEXR_USE_MINIZ 0`, `#define TINYEXR_USE_STB_ZLIB 1`, `#define TINYEXR_IMPLEMENTATION`, includes `stb_image.h`, `stb_image_write.h` (declarations only), `tinyexr.h` | Uses stb's zlib instead of bundling miniz. Links `stb`. Editor only. |
| `xxhash` (INTERFACE) | header-only | INTERFACE defs `XXH_INLINE_ALL` (every user gets inlined XXH3, no separate TU) |
| `doctest` (INTERFACE) | header-only | One test TU per test executable defines `DOCTEST_CONFIG_IMPLEMENT` and supplies a `main()` that installs the `TestEnvironment` listener ([13-Testing.md §13.1](13-Testing.md)). |

### 2.3.3 FetchContent libraries: exact build settings

`cmake/Dependencies.cmake` first:
1. includes `FetchContent` and sets `FETCHCONTENT_QUIET OFF`;
2. runs `find_package(Vulkan 1.4 REQUIRED)`, which provides `Vulkan::Vulkan` and `Vulkan::Headers`;
3. runs `find_package(Threads REQUIRED)`.

**Every FetchContent dependency is declared the same way:**
- its options are set as plain variables immediately before its declaration;
- `GIT_REPOSITORY` is the upstream URL from §2.3.1;
- `GIT_TAG` is the full commit SHA from §2.3.1, with the tag name in a trailing comment;
- `GIT_SHALLOW FALSE`, because a shallow fetch cannot check out an arbitrary SHA;
- `SYSTEM`, so its headers produce no warnings in our code;
- `EXCLUDE_FROM_ALL`, so only targets we link get built;
- then `FetchContent_MakeAvailable(<name>)`.

**Jolt Physics v5.7.0** is declared as `JoltPhysics` with `SOURCE_SUBDIR Build` and `GIT_SUBMODULES ""`. It produces the target `Jolt`. Its `JPH_*` compile definitions are PUBLIC on that target and must never be redefined by us. Options:

| Option | Value | Why |
|---|---|---|
| `USE_STATIC_MSVC_RUNTIME_LIBRARY` | `OFF` | Jolt defaults to `/MT`; we use `/MD` everywhere |
| `OVERRIDE_CXX_FLAGS` | `OFF` | Jolt must not rewrite `CMAKE_CXX_FLAGS_*` |
| `INTERPROCEDURAL_OPTIMIZATION` | `ON` in Dist, `OFF` otherwise | matches the engine's Dist LTO |
| `ENABLE_ALL_WARNINGS` | `OFF` | Jolt's `-Werror` must not break our builds |
| `ENABLE_INSTALL` | `OFF` | |
| `ENABLE_OBJECT_STREAM` | `OFF` | we never use Jolt serialization |
| `OBJECT_LAYER_BITS` | `16` | [07-Physics.md §7.2.3](07-Physics.md) encodes layers in 16 bits |
| `CPP_RTTI_ENABLED` | `ON` | the engine compiles with RTTI (sol2 needs it) |
| `CPP_EXCEPTIONS_ENABLED` | `OFF` | |
| `FLOATING_POINT_EXCEPTIONS_ENABLED` | `OFF` | our code and Lua may produce NaN/Inf; trapping would crash |
| `DOUBLE_PRECISION` | `OFF` | |
| `CROSS_PLATFORM_DETERMINISTIC` | `OFF` | [07-Physics.md §7.2](07-Physics.md) |
| `GENERATE_DEBUG_SYMBOLS` | `ON` | |
| `JPH_BUILD_SHARED_LIBS` | `OFF` | |
| `JPH_USE_DX12`, `JPH_USE_VK`, `JPH_USE_MTL`, `JPH_USE_CPU_COMPUTE` | `OFF` | no Jolt GPU compute |
| `DEBUG_RENDERER_IN_DEBUG_AND_RELEASE` | `OFF` | we draw colliders ourselves ([07-Physics.md §7.8](07-Physics.md)) |
| `PROFILER_IN_DEBUG_AND_RELEASE` | `OFF` | |
| `USE_AVX`, `USE_AVX2`, `USE_AVX512`, `USE_LZCNT`, `USE_TZCNT`, `USE_F16C`, `USE_FMADD` | `OFF` | x86-64 baseline is SSE4.2, so exported games run on any 2011+ CPU; arm64 ignores these |
| `USE_ASSERTS` | `ON` in Debug, `OFF` otherwise | |

The *why* of each physics-relevant Jolt option is in [07-Physics.md §7.1](07-Physics.md). This table is its exact build form, and the two must agree.

**Per-library settings** (the options are set exactly as listed, before `FetchContent_MakeAvailable`):

| Library | Options set | Targets we link | Extra definitions / notes |
|---|---|---|---|
| NVRHI | `NVRHI_WITH_VULKAN ON`, `NVRHI_WITH_DX12 OFF`, `NVRHI_WITH_VALIDATION ON`, `NVRHI_WITH_RTXMU OFF`, `NVRHI_WITH_AFTERMATH OFF`, `NVRHI_WITH_NVAPI OFF`, `NVRHI_BUILD_SHARED OFF`, `NVRHI_INSTALL OFF`, `NVRHI_BUILD_TESTS OFF`, `NVRHI_FETCH_VULKAN_HEADERS OFF` | `nvrhi` (interface + utils + validation layer), `nvrhi_vk` | `find_package(Vulkan)` runs first, so NVRHI picks up the SDK's `Vulkan::Headers` instead of fetching its own. `GIT_SUBMODULES ""` (RTXMU not needed). |
| ShaderMake | `SHADERMAKE_FIND_COMPILERS ON`, `SHADERMAKE_FIND_DXC_VK ON`, `SHADERMAKE_FIND_DXC OFF`, `SHADERMAKE_FIND_FXC OFF`, `SHADERMAKE_FIND_SLANG OFF`, `SHADERMAKE_TOOL ON` | executable `ShaderMake` (host tool) | `SHADERMAKE_TOOL ON` builds it once in Release, so switching configurations does not recompile shaders. We always use the SDK's DXC (one compiler version on all OSes). |
| GLFW | `GLFW_BUILD_EXAMPLES OFF`, `GLFW_BUILD_TESTS OFF`, `GLFW_BUILD_DOCS OFF`, `GLFW_INSTALL OFF`, `GLFW_BUILD_X11 ON`, `GLFW_BUILD_WAYLAND ON` (Linux; both backends are compiled and GLFW picks at runtime), `BUILD_SHARED_LIBS OFF` | `glfw` | Engine defines `GLFW_INCLUDE_NONE` and `GLFW_INCLUDE_VULKAN` only in `GlfwWindow.cpp` and `GraphicsDevice.cpp`. |
| glm | `GLM_BUILD_LIBRARY OFF` (otherwise glm 1.0.3 compiles a static library), `GLM_BUILD_TESTS OFF`, `GLM_BUILD_INSTALL OFF` | `glm::glm` (alias of the INTERFACE target `glm`) | Definitions added after `FetchContent_MakeAvailable`: `target_compile_definitions(glm INTERFACE GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_ENABLE_EXPERIMENTAL GLM_FORCE_SILENT_WARNINGS)`, so every user gets them. `GLM_FORCE_INTRINSICS` is **not** set (keeps glm types layout-identical across x64/arm64 for binary serialization). |
| EnTT | `ENTT_INCLUDE_HEADERS OFF`, `ENTT_INSTALL OFF`, `ENTT_BUILD_TESTING OFF` | `EnTT::EnTT` | Header-only. No `ENTT_*` config macros are defined. |
| Lua | — (no upstream CMake) | `lua_static` (our target, below) | Compiled **as C++** (see below). |
| sol2 | none: declared with `SOURCE_SUBDIR _no_cmake` so `FetchContent_MakeAvailable` downloads it but does **not** run sol2's own CMake (which would try to find or build its own Lua) | `sol2` (INTERFACE, ours, wraps `${sol2_SOURCE_DIR}/include`) | INTERFACE (i.e. public to every user) defs: `SOL_USING_CXX_LUA=1`, `SOL_ALL_SAFETIES_ON=$<IF:$<CONFIG:Dist>,0,1>`, `SOL_SAFE_NUMERICS=1`, `SOL_PRINT_ERRORS=0`. `SOL_EXCEPTIONS_SAFE_PROPAGATION` and `SOL_PROPAGATE_EXCEPTIONS` are deliberately **left undefined**: sol2 then catches every C++ exception thrown in a binding (`ScriptException`, [03-CoreSystems.md §3.1.3](03-CoreSystems.md)) and turns it into a Lua error, instead of letting it unwind through Lua frames. Links `lua_static`. We define our own INTERFACE target instead of using sol2's CMake, to avoid its Lua discovery. |
| spdlog | `SPDLOG_BUILD_SHARED OFF`, `SPDLOG_BUILD_EXAMPLE OFF`, `SPDLOG_BUILD_TESTS OFF`, `SPDLOG_BUILD_BENCH OFF`, `SPDLOG_INSTALL OFF`, `SPDLOG_FMT_EXTERNAL OFF` | `spdlog::spdlog` (compiled static lib, bundled fmt) | — |
| nlohmann/json | `JSON_BuildTests OFF`, `JSON_Install OFF`, `JSON_MultipleHeaders OFF`, `JSON_ImplicitConversions OFF`, `JSON_GlobalUDLs OFF` | `nlohmann_json::nlohmann_json` | Implicit conversions are off so every JSON read is an explicit `get<T>()` (fewer silent type bugs). |
| meshoptimizer | `MESHOPT_BUILD_DEMO OFF`, `MESHOPT_BUILD_GLTFPACK OFF`, `MESHOPT_BUILD_SHARED_LIBS OFF`, `MESHOPT_INSTALL OFF` | `meshoptimizer` | Editor only. |
| zstd | `ZSTD_BUILD_PROGRAMS OFF`, `ZSTD_BUILD_TESTS OFF`, `ZSTD_BUILD_CONTRIB OFF`, `ZSTD_USE_STATIC_RUNTIME OFF`, `ZSTD_BUILD_SHARED OFF`, `ZSTD_BUILD_STATIC ON`, `ZSTD_BUILD_DICTBUILDER OFF`, `ZSTD_BUILD_DEPRECATED OFF`, `ZSTD_LEGACY_SUPPORT OFF`, `ZSTD_MULTITHREAD_SUPPORT OFF` | `libzstd_static` (we alias it as `zstd_static` and add `${zstd_SOURCE_DIR}/lib` as its INTERFACE include dir) | `SOURCE_SUBDIR build/cmake`. Compression level 19 is used by the exporter (single-threaded, deterministic output). |
| Dear ImGui | — (no upstream CMake) | `imgui` (our static lib) | Sources: `imgui.cpp imgui_draw.cpp imgui_tables.cpp imgui_widgets.cpp imgui_demo.cpp backends/imgui_impl_glfw.cpp`. PUBLIC defs `IMGUI_DISABLE_OBSOLETE_FUNCTIONS`, `IMGUI_DEFINE_MATH_OPERATORS`. Links `glfw`. The renderer backend is our own (`ImGuiRendererNvrhi`), so no `imgui_impl_vulkan`. Our CMake for it lives in `ThirdParty/imgui-cmake/CMakeLists.txt`. |
| ImGuizmo | none: `SOURCE_SUBDIR _no_cmake`. Upstream's own CMake builds six widget files and doesn't link ImGui, so we don't use it. | `imguizmo` (our static lib) | Sources `${imguizmo_SOURCE_DIR}/src/ImGuizmo.cpp` only. PUBLIC include dir `${imguizmo_SOURCE_DIR}/src`. Links `imgui`. CMake in `ThirdParty/imguizmo-cmake/`. |
| nativefiledialog-extended | `NFD_BUILD_TESTS OFF`, `NFD_INSTALL OFF`, `NFD_PORTAL ON` (Linux: xdg-desktop-portal via D-Bus, so no GTK dependency) | `nfd` | Editor only. |
| cpp-httplib | `HTTPLIB_USE_OPENSSL_IF_AVAILABLE OFF`, `HTTPLIB_USE_ZLIB_IF_AVAILABLE OFF`, `HTTPLIB_USE_BROTLI_IF_AVAILABLE OFF`, `HTTPLIB_REQUIRE_OPENSSL OFF`, `HTTPLIB_COMPILE OFF`, `HTTPLIB_INSTALL OFF`, `HTTPLIB_TEST OFF` | `httplib::httplib` | Plain HTTP on 127.0.0.1 only ([11-AgentControl.md §11.2](11-AgentControl.md)). Windows: links `ws2_32` through the target. |
| Tracy | `TRACY_ENABLE ON`, `TRACY_ON_DEMAND ON`, `TRACY_ONLY_LOCALHOST ON`, `TRACY_NO_BROADCAST ON`, `TRACY_STATIC ON` | `Tracy::TracyClient` | Only fetched when `BS_ENABLE_PROFILING=ON`. `BS_PROFILE_*` macros expand to `ZoneScoped`/`FrameMark` then, and to nothing otherwise. |

**Lua static library** (`lua_static`, defined in `cmake/Dependencies.cmake`):
- Lua is fetched as `lua` from `https://github.com/lua/lua.git` at the pinned SHA. The repository has no `CMakeLists.txt`, so `FetchContent_MakeAvailable` only downloads it.

| Property | Value |
|---|---|
| Type | static library |
| Sources (32 files in `${lua_SOURCE_DIR}`) | `lapi.c lauxlib.c lbaselib.c lcode.c lcorolib.c lctype.c ldblib.c ldebug.c ldo.c ldump.c lfunc.c lgc.c linit.c liolib.c llex.c lmathlib.c lmem.c loadlib.c lobject.c lopcodes.c loslib.c lparser.c lstate.c lstring.c lstrlib.c ltable.c ltablib.c ltm.c lundump.c lutf8lib.c lvm.c lzio.c` |
| Not compiled | `lua.c` (standalone interpreter), `onelua.c` (amalgamation), `ltests.c` (internal tests) |
| Language | every source has the `LANGUAGE CXX` source property; extra flag `/TP` (MSVC) or `-x c++` (others) |
| Include directory | `${lua_SOURCE_DIR}`, PUBLIC and SYSTEM |
| PUBLIC definitions | `LUA_USE_POSIX` (all platforms except Windows); `LUA_USE_APICHECK` (Debug) |
| Warnings | suppressed (`/w`, `-w`) |

**Why compile Lua as C++:** when compiled as C, `lua_error` uses `longjmp`, which skips C++ destructors in any sol2/engine frame between the error and the `pcall`. Compiled as C++, Lua raises errors with a C++ exception (`LUAI_THROW`), so destructors run. sol2 is told with `SOL_USING_CXX_LUA=1`. Consequence: the engine headers that include `lua.h` must **not** wrap it in `extern "C"`. sol2 handles this when `SOL_USING_CXX_LUA` is defined.

`loslib.c` and `liolib.c` are compiled but never opened by the sandbox ([09-Scripting.md §9.3](09-Scripting.md)). `os.clock`, `os.time` and `os.date` are re-exposed individually.

### 2.3.5 API verification record

Every third-party function, type, enum, macro, CMake option and target name used in this specification was checked against the library's public source at the pinned commit. The upstream files were read from `raw.githubusercontent.com` at that SHA. Each chapter verifies the libraries it uses most; this table says where. A name a chapter could not verify is marked "(unverified)" in that chapter's text.

| Library | API verified against | Verified in | What was checked (this chapter) |
|---|---|---|---|
| Vulkan headers / loader | Vulkan-Headers `v1.4.363` (the SDK 1.4.363.1 headers); Vulkan-Loader `docs/LoaderInterfaceArchitecture.md` (main) | 01–03, 06 | `VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME`, `VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR`, `VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME` (in `vulkan_beta.h`), `vkEnumeratePhysicalDevices`, `VkDebugUtilsMessengerCallbackDataEXT::pMessage`, env var `VK_DRIVER_FILES` |
| NVRHI | `648f745` | 06: all NVRHI API names, verified by the renderer chapter. 01–03 checked the names they use. | CMake options and the targets `nvrhi`/`nvrhi_vk`; `NVRHI_FETCH_VULKAN_HEADERS`; `Vulkan::Headers` pickup; `VulkanBindingOffsets` defaults 0/128/256/384; `IDevice::runGarbageCollection`, `IDevice::waitForIdle` |
| ShaderMake | `d7550f0` | 06: blob API and required flags, verified by the renderer chapter. 02 checked the build integration. | options `SHADERMAKE_FIND_*`, `SHADERMAKE_TOOL`; `SHADERMAKE_PATH`, `SHADERMAKE_DXC_VK_PATH`; ExternalProject target `ShaderMake`; library `ShaderMakeBlob` (`ShaderMake/ShaderBlob.h`: `FindPermutationInBlob`, `FormatShaderNotFoundMessage`); CLI `--config --out --platform SPIRV --binaryBlob --vulkanMemoryLayout dx --compiler --vulkanVersion --tRegShift --sRegShift --bRegShift --uRegShift --shaderModel 6_0 --WX --matrixRowMajor --include --optimization --embedPDB` |
| DXC | Vulkan SDK 1.4.363.1 | 06 | — |
| GLFW | `3.5.1` (`d9d6f0f`) | 01–03 | every `glfw*` function and `GLFW_*` constant in §3.6 (incl. `GLFW_SCALE_FRAMEBUFFER`, `GLFW_RAW_MOUSE_MOTION`, `GLFW_MOD_CAPS_LOCK/NUM_LOCK`); all key, mouse and gamepad values in §3.6.2 match `glfw3.h`; CMake options `GLFW_BUILD_*`, `GLFW_INSTALL`; target `glfw` |
| glm | `1.0.3` (`8d1fd52`) | 01–03 | `GLM_FORCE_DEPTH_ZERO_TO_ONE`, `GLM_ENABLE_EXPERIMENTAL`, `GLM_FORCE_SILENT_WARNINGS`, `GLM_FORCE_INTRINSICS`; `glm::quat_cast`, `glm::mat3_cast`, `glm::angleAxis`; options `GLM_BUILD_LIBRARY/TESTS/INSTALL`; target `glm::glm` |
| EnTT | `v3.16.0` (`b4e58bd`) | 05 (02: CMake) | options `ENTT_*`; target `EnTT::EnTT` |
| Jolt Physics | `v5.7.0` (`cf16769`) | 07: all Jolt API names, verified by the physics chapter. 02 checked CMake. | every option in the §2.3.3 Jolt block exists in `Build/CMakeLists.txt` (`OBJECT_LAYER_BITS` is a cache variable, default 16); target `Jolt`. Note: `USE_STD_VECTOR` does **not** exist at this version and is not set. |
| Lua | `v5.4.9` (`312b9ef`) | 09: C API names, verified by the scripting chapter. 02 checked the build. | the source file list; `LUA_USE_POSIX`, `LUA_USE_APICHECK` (`luaconf.h`); `LUAI_THROW` uses `throw` when compiled as C++ (`ldo.c`) |
| sol2 | `v3.5.0` (`9190880`) | 09: all binding names, verified by the scripting chapter. 02 checked the defines. | `SOL_USING_CXX_LUA`, `SOL_ALL_SAFETIES_ON`, `SOL_SAFE_NUMERICS`, `SOL_PRINT_ERRORS` (`sol/version.hpp`). `SOL_EXCEPTIONS_SAFE_PROPAGATION` exists (`sol/compatibility/lua_version.hpp`) but is intentionally not defined (§2.3.3). |
| miniaudio | `0.11.26` (`877ea4a`) | 08: all `ma_*` API names, verified by the audio chapter. 02 checked the build. | `miniaudio.c` exists (it defines `MINIAUDIO_IMPLEMENTATION` and includes the header); `MA_NO_ENCODING`, `MA_NO_GENERATION`; Vorbis is enabled when `STB_VORBIS_INCLUDE_STB_VORBIS_H` is defined, which `stb_vorbis.c` does when included with `STB_VORBIS_HEADER_ONLY`; `ma_engine_read_pcm_frames` |
| spdlog (+ bundled fmt) | `v1.17.0` (`79524dd`) | 01–03 | `stdout_color_sink_mt`, `rotating_file_sink_mt`, `flush_on`, `spdlog::flush_every`, pattern flags `%Y %m %d %H %M %S %e %^ %$ %l %n %v`; `format_string_t` / `fmt::format_string`; options `SPDLOG_*`; target `spdlog::spdlog` |
| nlohmann/json | `v3.12.0` (`55f9368`) | 01–03 | `nlohmann::ordered_json`, `json::parse_error` (with `byte`), `get<T>()`; options `JSON_BuildTests`, `JSON_Install`, `JSON_MultipleHeaders`, `JSON_ImplicitConversions`, `JSON_GlobalUDLs`; target `nlohmann_json::nlohmann_json` |
| cgltf | `v1.15` (`360db1a`) | 04 | — |
| stb | `2186693` | 04 (02/03: build macros) | `STB_*_IMPLEMENTATION`; `STBI_NO_GIF/PIC/PNM/PSD`; `stbi_zlib_decode_buffer`, `stbi_zlib_compress` (used by tinyexr's STB_ZLIB mode); `STB_VORBIS_HEADER_ONLY` |
| stb_image_resize2 | `a4f303e` (repo `nothings/stb_image_resize`) | 04, 12 | `STB_IMAGE_RESIZE_IMPLEMENTATION`, `stbir_resize_uint8_srgb` |
| tinyexr | `v1.0.13` (`4946b5d`) | 04 (02: build macros) | `TINYEXR_USE_MINIZ`, `TINYEXR_USE_STB_ZLIB`, `TINYEXR_IMPLEMENTATION` |
| MikkTSpace | `3e895b4` | 04 | file `mikktspace.c` exists |
| meshoptimizer | `v1.3` (`9e1f07b`) | 04 (02: CMake) | options `MESHOPT_*`; target `meshoptimizer` |
| zstd | `v1.6.0` (`916e8e7`) | 04 (02/03: CMake, `ZSTD_decompress`) | options `ZSTD_BUILD_PROGRAMS/TESTS/CONTRIB/SHARED/STATIC/DICTBUILDER/DEPRECATED`, `ZSTD_LEGACY_SUPPORT`, `ZSTD_MULTITHREAD_SUPPORT`, `ZSTD_USE_STATIC_RUNTIME`; target `libzstd_static`; `ZSTD_decompress` |
| xxHash | `v0.8.4` (`c87183a`) | 01–03 | `XXH_INLINE_ALL`, `XXH3_64bits`, `XXH3_createState`, `XXH3_64bits_update` |
| Dear ImGui | `v1.93.1-docking` (`144727f`) | 10 (02: build) | source files `imgui.cpp imgui_draw.cpp imgui_tables.cpp imgui_widgets.cpp imgui_demo.cpp backends/imgui_impl_glfw.cpp`; `IMGUI_DISABLE_OBSOLETE_FUNCTIONS`, `IMGUI_DEFINE_MATH_OPERATORS` |
| ImGuizmo | `5b473bc` | 10 (02: build) | `src/ImGuizmo.cpp` location |
| nativefiledialog-extended | `v1.4.1` (`65b2f07`) | 10 (02: CMake) | options `NFD_BUILD_TESTS`, `NFD_INSTALL`, `NFD_PORTAL`; target `nfd` |
| cpp-httplib | `v0.70.0` (`1f59c57`) | 11 (02: CMake) | options `HTTPLIB_USE_*_IF_AVAILABLE`, `HTTPLIB_REQUIRE_OPENSSL`, `HTTPLIB_COMPILE`, `HTTPLIB_INSTALL`, `HTTPLIB_TEST`; target `httplib::httplib` |
| doctest | `v2.5.3` (`2d0a935`) | 13 (02: CMake) | `scripts/cmake/doctest.cmake` + `doctestAddTests.cmake`; `doctest_discover_tests` with `ADD_LABELS`, `JUNIT_OUTPUT_DIR`; `DOCTEST_CONFIG_IMPLEMENT` |
| Tracy | `v0.15.0` (`f2a4f25`) | 01–03 | `ZoneScoped`, `FrameMark`; options `TRACY_ENABLE`, `TRACY_ON_DEMAND`, `TRACY_ONLY_LOCALHOST`, `TRACY_NO_BROADCAST`, `TRACY_STATIC`; target `Tracy::TracyClient` |

**Unverified in 01–03 (inherent):**
- the gamepad Y-axis sign convention, i.e. that GLFW reports +Y = down on sticks, which §3.6.2 negates. It is a runtime behaviour, not a header name, and must be checked with a real controller during M1 **(unverified)**;
- `-static-libstdc++` behaviour with lld on Ubuntu (a linker flag, verified in M0 CI).

### 2.3.4 Dependency policy and upgrade procedure

1. Libraries with their own usable CMake build are pulled with `FetchContent`, **pinned to a full 40-character commit SHA**, with the tag in a trailing comment. Branch names or tags alone are rejected in review.
2. Single-file libraries, and libraries whose CMake we cannot use, are vendored (§2.3.2) or fetched as sources and given our own CMake target (Lua, sol2, ImGui, ImGuizmo). For a fetched repository whose root has a `CMakeLists.txt` we must not run, `FetchContent_Declare` gets `SOURCE_SUBDIR _no_cmake`. That directory does not exist, so `FetchContent_MakeAvailable` only downloads the sources. This replaces the deprecated `FetchContent_Populate` (policy CMP0169).
3. `FETCHCONTENT_BASE_DIR` is `build/_deps`, shared by all presets. CI caches `build/_deps` keyed on `hashFiles('cmake/Dependencies.cmake')`. Offline rebuild: `cmake --preset debug -DFETCHCONTENT_FULLY_DISCONNECTED=ON`.
4. Allowed licenses: MIT, MIT-0, BSD-2/3, zlib, Apache-2.0, public domain. Anything else (GPL, LGPL, MPL, CC-BY-SA, proprietary) is rejected. This list is about *libraries*. Content assets are governed by their own rule, in the "Content assets" section of `Docs/ThirdParty.md`: a font may be SIL OFL 1.1 because §4.9 and 10-Editor.md §10.1.5 name Inter, and an image may be CC0.
5. **Upgrade procedure:** one PR per library containing:
   1. the new SHA/tag in `Dependencies.cmake` or `VERSION.txt`;
   2. the updated row in §2.3.1 of this chapter;
   3. a `Docs/ThirdParty.md` entry;
   4. a full green CI run, including GPU and golden tests.

   ImGui and ImGuizmo are always upgraded together.
6. The Vulkan SDK is the only system dependency. Everything else is fetched or vendored.

## 2.4 Platform notes

### 2.4.1 Compiler minimums (enforced at configure time)

`cmake/Platform.cmake` fails configuration with a message naming the minimum when:
- MSVC `MSVC_VERSION < 1940` (Visual Studio 2022 17.10);
- `CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang" AND VERSION_LESS 15.0`;
- GCC `< 13.2`;
- Clang `< 18.1`.

### 2.4.2 Windows 10 (22H2) / 11, x64

- Toolchain: **Visual Studio 2022 17.10 or newer** with the "Desktop development with C++" workload (MSVC v143), plus Ninja, which ships with VS (or `winget install Ninja-build.Ninja`).
- **Install commands** (PowerShell):
  ```
  winget install Kitware.CMake --version 3.31.6
  winget install Git.Git
  winget install Python.Python.3.12
  # Vulkan SDK 1.4.363.1: run the installer from https://vulkan.lunarg.com/sdk/home#windows
  #   (VulkanSDK-1.4.363.1-Installer.exe); it sets VULKAN_SDK.
  ```
- The Vulkan loader `vulkan-1.dll` comes with the GPU driver. The SDK is needed only to build.
- CRT: dynamic (`/MD`). The exporter copies the VC++ redistributable DLLs app-locally (`vcruntime140.dll`, `vcruntime140_1.dll`, `msvcp140.dll`) from `%VCToolsRedistDir%x64\Microsoft.VC143.CRT\`. If that variable is unset at export time, the exporter runs `vswhere -latest -find VC\Redist\MSVC\*\x64\Microsoft.VC143.CRT` and fails with `ExportFailed: VC++ redistributable not found` if nothing is found.
- The Dist runtime uses the `WIN32` subsystem (no console). Logs go to `%LOCALAPPDATA%\<Company>\<Game>\Logs\`.
- High-DPI: an application manifest (`Basalt/Resources/Windows/app.manifest`, added to both executables) declares `PerMonitorV2` DPI awareness and UTF-8 active code page (`<activeCodePage>UTF-8</activeCodePage>`), so narrow-string file APIs accept UTF-8 paths.

### 2.4.3 macOS 13+ (Apple Silicon, arm64)

- Toolchain: **Xcode 15.0 or newer** (AppleClang 15) with command-line tools.
- `CMAKE_OSX_DEPLOYMENT_TARGET=13.3` and `CMAKE_OSX_ARCHITECTURES=arm64` are set as cache variables in the top-level `CMakeLists.txt` **before** `project()` (§2.2.3), as CMake requires. 13.3 is a floor, not a preference: Apple's libc++ has no floating-point `to_chars` before 13.3, so `std::format` on a float fails to compile below it. `Platform.cmake` then fails configuration if `CMAKE_OSX_ARCHITECTURES` is anything other than `arm64`.
- **Install commands:**
  ```
  xcode-select --install
  brew install cmake ninja python@3.12 git
  # Vulkan SDK 1.4.363.1: download vulkansdk-macos-1.4.363.1.zip from https://vulkan.lunarg.com/sdk/home#mac,
  # run the installer, choose "System Global Installation", then add to ~/.zprofile:
  #   source ~/VulkanSDK/1.4.363.1/setup-env.sh
  ```
- Vulkan goes through **MoltenVK** from the SDK. `GraphicsDevice` must:
  1. enable instance extension `VK_KHR_portability_enumeration` and set `VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR`;
  2. enable device extension `VK_KHR_portability_subset` whenever the device lists it (the specification requires it).
- **Feature constraints the renderer respects on every platform** (one code path everywhere):
  - no geometry or tessellation shaders;
  - no bindless/descriptor indexing (NVRHI binding sets per material);
  - no 64-bit atomics;
  - compute groups ≤ 1024 threads and ≤ 32 KB groupshared;
  - at most 16 sampled images and 8 storage images per shader stage per binding set (MoltenVK argument-buffer-free limits).
- The exported `.app` bundles `libvulkan.1.dylib` and `libMoltenVK.dylib` (in `Contents/Frameworks/`) and `MoltenVK_icd.json` (in `Contents/Resources/vulkan/icd.d/`), copied from the SDK's loader directory (see §2.2.6) and `$VULKAN_SDK/share/vulkan/icd.d`. Players need no SDK.
- Khronos has deprecated MoltenVK in favour of **KosmicKrisp** (a Vulkan-on-Metal driver in Mesa) for Apple Silicon. The engine only talks to the Vulkan loader, so the ICD is swappable without code changes. 1.0 ships MoltenVK; nightly CI also runs the GPU suite with `VK_DRIVER_FILES` pointing at KosmicKrisp's ICD JSON when the SDK provides it. See [17-OpenQuestions.md](17-OpenQuestions.md) Q2.
- Retina: framebuffer size ≠ window size. All render targets use `glfwGetFramebufferSize`. Mouse positions are reported in **framebuffer pixels** (the GLFW cursor position multiplied by the content scale) everywhere in the engine ([03-CoreSystems.md §3.6](03-CoreSystems.md)).
- Code signing/notarisation: out of scope for 1.0. Exported apps are ad-hoc signed (`codesign --force --deep -s -`).

### 2.4.4 Ubuntu 24.04+ x64

- Toolchains: **GCC 13.2+** (Ubuntu 24.04 default `g++-13`) and **Clang 18.1+** (`clang-18`). CI builds both.
- **Install commands:**
  ```
  sudo apt-get update
  sudo apt-get install -y build-essential g++-13 clang-18 lld-18 ninja-build git python3 python3-pip \
      libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libxext-dev \
      libwayland-dev libxkbcommon-dev wayland-protocols extra-cmake-modules \
      libdbus-1-dev pkg-config \
      libasound2-dev libpulse-dev \
      mesa-vulkan-drivers xvfb
  pip install --user cmake==3.31.6
  # Vulkan SDK 1.4.363.1 (tarball, includes DXC):
  wget https://sdk.lunarg.com/sdk/download/1.4.363.1/linux/vulkansdk-linux-x86_64-1.4.363.1.tar.xz
  mkdir -p ~/vulkan && tar -xf vulkansdk-linux-x86_64-1.4.363.1.tar.xz -C ~/vulkan
  echo 'source ~/vulkan/1.4.363.1/setup-env.sh' >> ~/.bashrc
  ```
  `libasound2-dev`/`libpulse-dev` are only needed so miniaudio's backend headers match. miniaudio loads ALSA, PulseAudio or PipeWire at runtime with `dlopen`, so there is no link-time audio dependency. `xvfb` is only for running the windowed editor in CI smoke checks; headless mode needs no display.
- GLFW 3.5.1 is built with both X11 and Wayland backends and picks one at runtime (Wayland if `WAYLAND_DISPLAY` is set, else X11).
- **Headless GPU on CI:** Mesa **lavapipe** (from `mesa-vulkan-drivers`) is a CPU Vulkan 1.3 device. All GPU tests and golden images run on it. CI does **not** name the ICD manifest: it lets the loader search its system directory, and the image build proves a device is enumerable with `vulkaninfo --summary`. Mesa renamed the manifests (`lvp_icd.x86_64.json` up to 24.x, `lvp_icd.json` from 25.x), so a pinned path breaks every GPU test on a Mesa upgrade; the loader skips the manifests whose hardware is absent, so on a runner with no GPU lavapipe is the only candidate. The Mesa version is pinned by the CI container image ([13-Testing.md §13.8.1](13-Testing.md)).
- The exported game is a folder: executable + `.pak` files + `<Game>.sh` launcher. The binary uses `RPATH=$ORIGIN` and `-static-libstdc++ -static-libgcc`, and links only glibc, `libvulkan.so.1`, `libdl` and `libpthread`. X11/Wayland libraries are loaded by GLFW at runtime.
