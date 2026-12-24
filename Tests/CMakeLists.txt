#Test executables, docs / design / 02 - RepoAndBuild.md sections 2.2.6 and 2.2.8.

#BasaltTests : Tests / Engine/** plus the shared Tests/Common helpers.
add_executable(BasaltTests
	Basalt/TestMain.cpp
	Basalt/Asset/AssetTests.cpp
	Basalt/Asset/FontBakerTests.cpp
	Basalt/Audio/AudioEngineTests.cpp
	Basalt/Build/DependencyLinkTests.cpp
	Basalt/Core/ApplicationTests.cpp
	Basalt/Core/CommandLineTests.cpp
	Basalt/Core/EventTests.cpp
	Basalt/Core/InputTests.cpp
	Basalt/Core/LinearAllocatorTests.cpp
	Basalt/Core/LogTests.cpp
	Basalt/Core/ResultTests.cpp
	Basalt/Core/ThreadPoolTests.cpp
	Basalt/Core/TimeTests.cpp
	Basalt/Core/UUIDTests.cpp
	Basalt/FileSystem/FileSystemTests.cpp
	Basalt/FileSystem/PakArchiveTests.cpp
	Basalt/Platform/FileWatcherTests.cpp
	Basalt/Platform/GlfwInputTests.cpp
	Basalt/Platform/PlatformUtilsTests.cpp
	Basalt/Platform/HeadlessWindowTests.cpp
	Basalt/Physics/PhysicsBodyTests.cpp
	Basalt/Physics/PhysicsCharacterTests.cpp
	Basalt/Physics/PhysicsColliderOutlineTests.cpp
	Basalt/Physics/PhysicsContactTests.cpp
	Basalt/Physics/PhysicsQueryTests.cpp
	Basalt/Physics/PhysicsSyncTests.cpp
	Basalt/Physics/PhysicsSystemTests.cpp
	Basalt/Reflection/ReflectionTests.cpp
	Basalt/Project/GameManifestTests.cpp
	Basalt/Project/InputActionsTests.cpp
	Basalt/Renderer/OverlayTests.cpp
	Basalt/Renderer/TextLayoutTests.cpp
	Basalt/Renderer/BloomTests.cpp
	Basalt/Renderer/ClusterTests.cpp
	Basalt/Renderer/CubeMapTests.cpp
	Basalt/Renderer/DebugRendererTests.cpp
	Basalt/Renderer/ExposureTests.cpp
	Basalt/Renderer/ForwardLightingTests.cpp
	Basalt/Renderer/GraphicsDeviceTests.cpp
	Basalt/Renderer/GpuResourceTests.cpp
	Basalt/Renderer/GtaoTests.cpp
	Basalt/Renderer/IblTests.cpp
	Basalt/Renderer/InstanceNormalTests.cpp
	Basalt/Renderer/OrientationTests.cpp
	Basalt/Renderer/PrepassTests.cpp
	Basalt/Renderer/ProjectionTests.cpp
	Basalt/Renderer/RenderSceneTests.cpp
	Basalt/Renderer/SHTests.cpp
	Basalt/Renderer/ShadowsTests.cpp
	Basalt/Renderer/ShaderInteropTests.cpp
	Basalt/Renderer/ShaderLibraryTests.cpp
	Basalt/Renderer/FxaaTests.cpp
	Basalt/Renderer/GoldenCoverageTests.cpp
	Basalt/Renderer/TonemapTests.cpp
	Basalt/Scene/PrefabTests.cpp
	Basalt/Scene/RuntimeSessionTests.cpp
	Basalt/Scene/RuntimeUpdateTests.cpp
	Basalt/Scene/SceneTests.cpp
	Basalt/Scripting/ScriptApiRegistryTests.cpp
	Basalt/Scripting/ScriptCoroutineTests.cpp
	Basalt/Scripting/ScriptEngineTests.cpp
	Basalt/Scripting/ScriptErrorConventionTests.cpp
	Basalt/Scripting/ScriptHotReloadTests.cpp
	Basalt/Scripting/ScriptMathTests.cpp
	Basalt/Scripting/ScriptInputTests.cpp
	Basalt/Scripting/ScriptTimeTests.cpp
	Basalt/Scripting/ScriptPropertiesTests.cpp
	Basalt/Scripting/ScriptLifecycleTests.cpp
	Basalt/Scripting/ScriptScratchTests.cpp
	Basalt/Scripting/ScriptProxyTests.cpp
	Basalt/Scripting/ScriptRequireTests.cpp
	Basalt/Scripting/ScriptAssetsTests.cpp
	Basalt/Scripting/ScriptSceneTests.cpp
	Basalt/Scripting/ScriptStorageTests.cpp
	Basalt/Scripting/ScriptTestTests.cpp
	Basalt/Scripting/ScriptTestRunnerTests.cpp
	Basalt/Scripting/ScriptValueTypeTests.cpp
	Basalt/Serialization/BinaryStreamTests.cpp
	Basalt/Serialization/JsonMigrationsTests.cpp
	Basalt/Serialization/JsonUtilsTests.cpp
	Basalt/Serialization/SceneSerializerTests.cpp
	Basalt/Testing/DeathTests.cpp
	Basalt/Testing/ImageCompareTests.cpp
	Basalt/Testing/ListGpusTests.cpp
	Common/ChildProcess.cpp
	Common/EngineTestArgs.cpp
	Common/FakeClock.cpp
	Common/GpuListing.cpp
	Common/GpuTestContext.cpp
	Common/ImageCompare.cpp
	Common/TestEnvironment.cpp
	Common/TestUtils.cpp)

# The absolute path of Tests/Data with forward slashes; tests never depend on
# the working directory (13 section 2.2.8).
target_compile_definitions(BasaltTests PRIVATE
	BS_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Data"
	# The engine log file of the test binaries lives here (13 section 13.1.2).
	BS_TEST_RESULTS_DIR="${CMAKE_BINARY_DIR}/test-results"
	# The path of this executable, for tests that spawn it as a child
	# process (13 section 13.1.2, --death-test).
	BS_TEST_EXECUTABLE="$<TARGET_FILE:BasaltTests>"
	# The committed golden images (13 section 13.5.1); --update-goldens and
	# Tools/update_goldens.sh rewrite them.
	BS_TEST_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Goldens"
	# The shader sources and the built blob directories the M2.4 tests read
	# (06-Renderer.md section 6.3, 13 section 13.3.2).
	BS_TEST_SHADER_CFG_PATH="${CMAKE_SOURCE_DIR}/Basalt/Shaders/Shaders.cfg"
	BS_TEST_ENGINE_SHADER_BLOB_DIR="${CMAKE_BINARY_DIR}/Shaders")

# The shader blobs must exist before the test binary runs.
add_dependencies(BasaltTests BasaltShaders)
if(BS_BUILD_EDITOR)
	target_compile_definitions(BasaltTests PRIVATE
		BS_TEST_EDITOR_SHADER_CFG_PATH="${CMAKE_SOURCE_DIR}/Editor/Shaders/Shaders.cfg"
		BS_TEST_EDITOR_SHADER_BLOB_DIR="${CMAKE_BINARY_DIR}/EditorShaders")
	add_dependencies(BasaltTests EditorShaders)
endif()

# The runtime file layout (02-RepoAndBuild.md section 2.2.6): Resources and
# the shader blobs next to the executable.
bs_copy_runtime_files(BasaltTests)

# Third-party headers the dependency-link test includes directly. Everything
# Basalt itself exposes publicly (glm, EnTT, spdlog, nlohmann/json, NVRHI)
# arrives through the Basalt link.
target_include_directories(BasaltTests PRIVATE
	"${CMAKE_CURRENT_SOURCE_DIR}"
	"${glfw_SOURCE_DIR}/include"
	"${joltphysics_SOURCE_DIR}"
	"${lua_SOURCE_DIR}"
	"${meshoptimizer_SOURCE_DIR}/src"
	"${zstd_SOURCE_DIR}/lib"
	"${CMAKE_SOURCE_DIR}/ThirdParty/miniaudio"
	"${CMAKE_SOURCE_DIR}/ThirdParty/cgltf"
	"${CMAKE_SOURCE_DIR}/ThirdParty/stb"
	"${CMAKE_SOURCE_DIR}/ThirdParty/tinyexr"
	"${CMAKE_SOURCE_DIR}/ThirdParty/mikktspace")

target_compile_definitions(BasaltTests PRIVATE GLFW_INCLUDE_NONE)

target_link_libraries(BasaltTests PRIVATE
	Basalt
	# sol2 provides the INTERFACE defines (SOL_USING_CXX_LUA and friends) and
	# include path for Lua, which is compiled as C++ (2.3.3).
	sol2
	# Jolt's PUBLIC compile definitions (JPH_OBJECT_LAYER_BITS and friends)
	# must match the library's; linking the target propagates them.
	Jolt
	doctest
	# Editor-only implementation libraries the dependency-link test calls
	# (13 section 13.3.2, Build): the test binary links every third-party
	# library it touches.
	cgltf_impl
	tinyexr_impl
	mikktspace
	meshoptimizer)

# The SelfTestProbe probes and the test that enforces them compile only when
# BS_TEST_SELF_TEST_PROBES is ON (02-RepoAndBuild.md section 2.2.8); with the
# option off neither the probes nor "Testing: expected log errors are enforced"
# are built. The definition lets the sources see the option at compile time.
if(BS_TEST_SELF_TEST_PROBES)
	target_sources(BasaltTests PRIVATE
		Basalt/Testing/ExpectedLogErrorTests.cpp
		Basalt/Testing/SelfTestProbes.cpp)
	target_compile_definitions(BasaltTests PRIVATE BS_TEST_SELF_TEST_PROBES=1)
endif()

bs_add_test_executable(BasaltTests)

# BasaltEditorTests: Tests/Editor/** plus the shared Tests/Common helpers.
add_executable(BasaltEditorTests
	Editor/TestMain.cpp
	Editor/AssetPipeline/EditorAssetPipelineTests.cpp
	Editor/ImGui/EditorDialogTests.cpp
	Editor/ImGui/FolderBrowserTests.cpp
	Editor/ImGui/EmptyStateTests.cpp
	Editor/ImGui/ImGuiErrorRoutingTests.cpp
	Editor/ImGui/EditorUiTokenTests.cpp
	Editor/ImGui/EditorTooltipTests.cpp
	Editor/ImGui/ToastStackTests.cpp
	Editor/ImGui/InteractionStateTests.cpp
	Editor/ImGui/LucideIconTests.cpp
	Editor/ImGui/ImGuiRendererTests.cpp
	Editor/Panels/FieldDefaultsTests.cpp
	Editor/Commands/ComponentClipboardTests.cpp
	Editor/ImGui/EditorLayoutFileTests.cpp
	Editor/ImGui/ImGuiThemeTests.cpp
	Common/ChildProcess.cpp
	Common/EngineTestArgs.cpp
	Common/GpuListing.cpp
	Common/TestUtils.cpp
	Common/GpuTestContext.cpp
	Common/ImageCompare.cpp
	Editor/Commands/CompositeCommandTests.cpp
	Editor/Commands/EntityClipboardTests.cpp
	Editor/EditorShortcutTests.cpp
	Editor/ProjectSettingsCommandTests.cpp
	Editor/RecentProjectsTests.cpp
	Editor/AutosaveTests.cpp
	Editor/EditorStateTests.cpp
	Editor/Commands/EditorCommandTests.cpp
	Editor/Panels/ConsolePanelTests.cpp
	Editor/Panels/ContentBrowserPanelTests.cpp
	Editor/Panels/ViewportPanelTests.cpp
	Editor/Panels/ViewBadgeTests.cpp
	Editor/GizmoTransformTests.cpp
	Editor/EditorCameraTests.cpp
	Editor/ExternalEditorTests.cpp
	Editor/PickingTests.cpp
	Editor/IconTests.cpp
	Editor/SelectionOutlineTests.cpp
	Editor/ViewportGridTests.cpp
	Editor/ViewportInputTests.cpp
	Editor/Export/ExportCookTests.cpp
	Editor/Export/ExportBuildTests.cpp
	Editor/Export/ExportStripTests.cpp
	Editor/Export/ExportIconTests.cpp
	Editor/Export/ExportLayoutTests.cpp
	Editor/Export/ExportSmokeTests.cpp
	Editor/Export/ExportValidateTests.cpp
	Editor/Panels/HierarchyDragTests.cpp
	Editor/Panels/HierarchySearchTests.cpp
	Editor/Panels/InspectorPanelTests.cpp
	Editor/Panels/SelectionTests.cpp
	Editor/PlayModeTests.cpp
	Editor/ProjectTests.cpp
	Editor/Commands/UndoStackTests.cpp
	Editor/Common/HeadlessEditorFixture.cpp
	Editor/Rpc/RpcDispatcherTests.cpp
	Editor/Jobs/JobManagerTests.cpp
	Editor/Rpc/RpcServerTests.cpp
	Editor/Rpc/EditorRpcTests.cpp
	Editor/Panels/AgentActivityTests.cpp
	Editor/Rpc/BatchFileTests.cpp
	Editor/Rpc/AgentCommandsDocTests.cpp
	Editor/Rpc/SchemaTests.cpp
	Editor/Enginectl/EnginectlTests.cpp
	Editor/Enginectl/TetrisWorkflowTests.cpp
	Editor/Testing/PerfReportTests.cpp
	Editor/Testing/ScriptTestBatchTests.cpp
	Editor/FeatureTest/FeatureTestProjectTests.cpp
	Editor/Rpc/ExportBuildCommandTests.cpp
	Editor/Rpc/ExportCommandsTests.cpp
	Editor/Rpc/TestCommandsTests.cpp
	Editor/Rpc/LuaEvalTests.cpp
		Editor/Rpc/ScriptCommandsTests.cpp
	Common/TestEnvironment.cpp)

target_compile_definitions(BasaltEditorTests PRIVATE
	BS_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Data"
	BS_TEST_RESULTS_DIR="${CMAKE_BINARY_DIR}/test-results"
	# The committed golden images (13 section 13.5.1); the ImGui backend's
	# golden frame lives here too.
	BS_TEST_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Goldens"
	# The path of this executable, for tests that mount the engine scheme at it
	# and for --death-test.
	BS_TEST_EXECUTABLE="$<TARGET_FILE:BasaltEditorTests>"
	# 10-Editor.md section 10.1.4's command line is the editor's own contract, and
	# the benchmark tests run the editor to read it: argument validation answers
	# before anything is created, so these need no GPU.
	BS_EDITOR_EXECUTABLE="$<TARGET_FILE:BasaltEditor>"
	# 13-Testing.md section 13.8.3: the Dist symbol check is a Python tool in
	# the repository, so the tests that run it need to find it. The map itself
	# only exists once the `dist` preset has been built; the tests that look at
	# the real one say so and assert nothing when it is absent.
	BS_TEST_TOOLS_DIR="${CMAKE_SOURCE_DIR}/Tools"
	BS_TEST_DIST_MAP="${CMAKE_BINARY_DIR}/../dist/bin/BasaltRuntime.map")

# The ImGui backend tests drive a real device, so the shader blobs have to
# exist before the binary runs (13 section 13.2.2).
add_dependencies(BasaltEditorTests EditorShaders)

# The shared GPU helpers read and write PNGs with stb (13 section 13.2.2),
# which Basalt does not expose.
target_include_directories(BasaltEditorTests PRIVATE
	"${CMAKE_CURRENT_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/ThirdParty/stb")

# The exit-code tests RUN the CLI, so the executable has to be current when the
# test binary is: without this a change to the parser would be tested against
# yesterday's basaltctl.
add_dependencies(BasaltEditorTests basaltctl)

# The same for the editor itself: the tests that read --benchmark's exit code run
# yesterday's binary if nothing makes it current.
add_dependencies(BasaltEditorTests BasaltEditor)

# The agent CLI's tests link the CLI's parser and client, not the executable:
# 13-Testing.md section 13.6 tests the argument mapping with no server and the
# exit codes against a headless editor, and both are this library plus a child
# process rather than `main`.
target_link_libraries(BasaltEditorTests PRIVATE basaltctl_core)

target_compile_definitions(BasaltEditorTests PRIVATE
	# The path of the CLI executable, for the exit-code tests, which run it.
	BS_ENGINECTL_EXECUTABLE="$<TARGET_FILE:basaltctl>"
	# The repository's Docs directory, where the two generated references live.
	# `Editor: the committed references are the ones the registry renders` reads the
	# checked-in files and compares them with what a running editor writes, so a command
	# added without regenerating fails a test rather than misleading every agent.
	BS_TEST_DOCS_DIR="${CMAKE_SOURCE_DIR}/Docs"
	# The engine's own resources. `UI: the editor font has the ellipsis glyph` reads the
	# font the editor ships rather than the one Dear ImGui falls back to.
	BS_TEST_ENGINE_RESOURCES_DIR="${CMAKE_SOURCE_DIR}/Basalt/Resources")
# The stub editor of 13-Testing.md section 13.6's "Enginectl: endpoint discovery
# and start": the smallest program that is an editor from basaltctl's point of
# view, so that section 11.5.5's spawn-and-wait algorithm is tested as an algorithm
# and not as the editor's start-up time.
add_executable(BasaltStubEditor
	Editor/Enginectl/StubEditor.cpp)

bs_set_compiler_options(BasaltStubEditor)

target_link_libraries(BasaltStubEditor PRIVATE
	httplib::httplib
	nlohmann_json::nlohmann_json)

add_dependencies(BasaltEditorTests BasaltStubEditor)

target_compile_definitions(BasaltEditorTests PRIVATE
	# The stub editor's path, for the tests that spawn it.
	BS_STUB_EDITOR_EXECUTABLE="$<TARGET_FILE:BasaltStubEditor>")

# The transport tests speak real HTTP from a helper thread, so the test target
# links the HTTP library the editor's server is built on. The editor itself keeps
# it private: no public editor header names httplib (11-AgentControl.md
# section 11.2.1 puts it behind RpcServer's pimpl).
target_link_libraries(BasaltEditorTests PRIVATE
	BasaltEditorLib
	httplib::httplib
	doctest)

# The runtime file layout plus the editor shader set next to the test binary
# (02-RepoAndBuild.md sections 2.2.6 and 2.2.7).
bs_copy_runtime_files(BasaltEditorTests)
bs_copy_editor_files(BasaltEditorTests)

bs_add_test_executable(BasaltEditorTests)

# The RPC command coverage gate (13-Testing.md section 13.6.3). CTest discovers every
# doctest case as a process of its own, so the gate -- which can only be judged over a
# whole run -- is registered here as a run of its own over the Rpc suite, the suites that
# exist to satisfy it, with the report it writes next to the others.
add_test(NAME "Editor: the rpc coverage gate"
	COMMAND BasaltEditorTests --test-case=Rpc:* --rpc-coverage-report "${CMAKE_BINARY_DIR}/test-results/rpc-coverage.json")
set_tests_properties("Editor: the rpc coverage gate" PROPERTIES LABELS Editor)

# The fuzz targets (docs / design / 02 - RepoAndBuild.md section 2.2.8): libFuzzer
# drivers over the scene serializer and the agent interface, built only with
# BS_BUILD_FUZZERS and run only by the nightly `fuzz` job, so neither is registered
# with CTest. `-fsanitize=fuzzer-no-link` comes from the top-level CMakeLists; the
# link line is what pulls in libFuzzer's own main.
if(BS_BUILD_FUZZERS)
	add_executable(SceneFuzzer Fuzz/SceneFuzzer.cpp)
	bs_set_compiler_options(SceneFuzzer)
	target_link_options(SceneFuzzer PRIVATE -fsanitize=fuzzer)
	target_link_libraries(SceneFuzzer PRIVATE Basalt)
	bs_copy_runtime_files(SceneFuzzer)

	add_executable(JsonRpcFuzzer Fuzz/JsonRpcFuzzer.cpp)
	bs_set_compiler_options(JsonRpcFuzzer)
	target_include_directories(JsonRpcFuzzer PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
	target_link_options(JsonRpcFuzzer PRIVATE -fsanitize=fuzzer)
	target_link_libraries(JsonRpcFuzzer PRIVATE BasaltEditorLib httplib::httplib)
	bs_copy_editor_files(JsonRpcFuzzer)
endif()
