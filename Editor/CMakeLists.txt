# BasaltEditorLib, docs/design/02-RepoAndBuild.md section 2.2.6.
# Editor-only code: panels, ImGui backend, commands/undo, RPC server,
# asset importers/cooker, gizmos and the exporter. Never linked into BasaltRuntime.

add_library(BasaltEditorLib STATIC
	Source/Editor/AutosaveService.cpp
	Source/Editor/AssetPipeline/AssetDependencies.cpp
	Source/Editor/AssetPipeline/AssetMetaFile.cpp
	Source/Editor/AssetPipeline/AudioClipImporter.cpp
	Source/Editor/AssetPipeline/DerivedDataCache.cpp
	Source/Editor/AssetPipeline/EditorAssetManager.cpp
	Source/Editor/AssetPipeline/EnvironmentMapImporter.cpp
	Source/Editor/AssetPipeline/FontImporter.cpp
	Source/Editor/AssetPipeline/GltfImporter.cpp
	Source/Editor/AssetPipeline/MaterialImporter.cpp
	Source/Editor/AssetPipeline/PrefabImporter.cpp
	Source/Editor/AssetPipeline/SceneImporter.cpp
	Source/Editor/AssetPipeline/ModelManifest.cpp
	Source/Editor/AssetPipeline/ScriptImporter.cpp
	Source/Editor/AssetPipeline/TextureAssets.cpp
	Source/Editor/AssetPipeline/TextureImporter.cpp
	Source/Editor/EditorApplication.cpp
	Source/Editor/Commands/ComponentClipboard.cpp
	Source/Editor/Commands/ComponentCommands.cpp
	Source/Editor/Commands/AssetCommands.cpp
	Source/Editor/Commands/CompositeCommand.cpp
	Source/Editor/Commands/EntityClipboard.cpp
	Source/Editor/Commands/PrefabCommands.cpp
	Source/Editor/Commands/SceneCommands.cpp
	Source/Editor/Commands/ProjectCommands.cpp
	Source/Editor/Commands/HierarchyCommands.cpp
	Source/Editor/Commands/UndoStack.cpp
	Source/Editor/EditorContext.cpp
	Source/Editor/Panels/ViewportPanel.cpp
	Source/Editor/Panels/ViewBadges.cpp
	Source/Editor/AssetPipeline/ThumbnailCache.cpp
	Source/Editor/AssetPipeline/ThumbnailRenderer.cpp
	Source/Editor/EditorCamera.cpp
	Source/Editor/Gizmos/EntityIdPass.cpp
	Source/Editor/Gizmos/EntityPicker.cpp
	Source/Editor/Gizmos/EditorDebugDraw.cpp
	Source/Editor/Gizmos/SelectionOutline.cpp
	Source/Editor/Gizmos/IconPass.cpp
	Source/Editor/Gizmos/ViewAxisGizmo.cpp
	Source/Editor/Gizmos/ViewportGridPass.cpp
	Source/Editor/GizmoTransform.cpp
	Source/Editor/Panels/ConsolePanel.cpp
	Source/Editor/Panels/AgentActivityPanel.cpp
	Source/Editor/Panels/ContentBrowserPanel.cpp
	Source/Editor/Panels/HierarchyPanel.cpp
	Source/Editor/Panels/InspectorPanel.cpp
	Source/Editor/Panels/RenderStatsPanel.cpp
	Source/Editor/Panels/ProjectSettingsPanel.cpp
	Source/Editor/Panels/EditorPreferencesPanel.cpp
	Source/Editor/Selection.cpp
	Source/Editor/ScriptTemplates.cpp
	Source/Editor/SessionLock.cpp
	Source/Editor/EditorLayer.cpp
	Source/Editor/EditorVersion.cpp
	Source/Editor/Rpc/CommandRegistry.cpp
	Source/Editor/Rpc/RpcDispatcher.cpp
	Source/Editor/Rpc/RpcError.cpp
	Source/Editor/Rpc/RpcProtocol.cpp
	Source/Editor/Rpc/SchemaBuilder.cpp
	Source/Editor/Rpc/SchemaValidator.cpp
	Source/Editor/Rpc/Handlers/EditorCommands.cpp
	Source/Editor/Rpc/Handlers/AssetReadCommands.cpp
	Source/Editor/Rpc/Handlers/AssetDocument.cpp
	Source/Editor/Rpc/Handlers/AssetWriteCommands.cpp
	Source/Editor/Rpc/Handlers/AssetRef.cpp
	Source/Editor/Rpc/Handlers/ComponentCommands.cpp
	Source/Editor/Rpc/Handlers/ComponentReflection.cpp
	Source/Editor/Rpc/Handlers/EngineCommands.cpp
	Source/Editor/Rpc/Handlers/EntityRef.cpp
	Source/Editor/Rpc/Handlers/JobCommands.cpp
	Source/Editor/Events/EditorEvents.cpp
	Source/Editor/Rpc/Handlers/ObservationCommands.cpp
	Source/Editor/Rpc/Handlers/ViewportCommands.cpp
	Source/Editor/Rpc/Handlers/BatchCommands.cpp
	Source/Editor/Rpc/AgentActivityLog.cpp
	Source/Editor/Rpc/RpcCoverage.cpp
	Source/Editor/Rpc/AgentCommandsDoc.cpp
	Source/Editor/Rpc/ScriptingApiDoc.cpp
	Source/Editor/Rpc/BatchFile.cpp
	Source/Editor/Rpc/Handlers/InputCommands.cpp
	Source/Editor/Rpc/Handlers/PlayCommands.cpp
	Source/Editor/Rpc/Handlers/ProjectCommands.cpp
	Source/Editor/Rpc/Handlers/EntityCommands.cpp
	Source/Editor/Rpc/Handlers/PrefabCommands.cpp
	Source/Editor/Rpc/Handlers/SceneCommands.cpp
	Source/Editor/Rpc/Handlers/SceneContext.cpp
	Source/Editor/Rpc/Handlers/LuaCommands.cpp
	Source/Editor/Rpc/Handlers/ScriptCommands.cpp
	Source/Editor/Rpc/Handlers/SelectionCommands.cpp
	Source/Editor/Rpc/Handlers/TestCommands.cpp
	Source/Editor/Rpc/Handlers/ExportCommands.cpp
	Source/Editor/Export/Cooker.cpp
	Source/Editor/Export/GameManifest.cpp
	Source/Editor/Export/Icons.cpp
	Source/Editor/Export/Packager.cpp
	Source/Editor/Export/PackageProcess.cpp
	Source/Editor/Export/Exporter.cpp
	Source/Editor/Rpc/RpcServer.cpp
	Source/Editor/Jobs/JobManager.cpp
	Source/Editor/ImGui/EditorIcons.cpp
	Source/Editor/ImGui/LucideIcons.cpp
	Source/Editor/ImGui/EditorTooltips.cpp
	Source/Editor/ImGui/EmptyState.cpp
	Source/Editor/ImGui/ToastStack.cpp
	Source/Editor/ImGui/FolderBrowser.cpp
	Source/Editor/ImGui/TreeRows.cpp
	Source/Editor/ImGui/ImGuiErrorRouting.cpp
	Source/Editor/ImGui/ImGuiLayer.cpp
	Source/Editor/ImGui/ImGuiRendererNvrhi.cpp
	Source/Editor/Project/Project.cpp
	Source/Editor/Project/EditorState.cpp
	Source/Editor/Project/RecentProjects.cpp
	Source/Editor/Testing/ScriptTestBatch.cpp
	Source/Editor/PerfReport.cpp
	Source/Editor/Benchmark.cpp
	Source/Editor/EditorChrome.cpp
	Source/Editor/EditorSettings.cpp
	Source/Editor/EntityFactory.cpp
	Source/Editor/ExternalEditor.cpp
	Source/Editor/SceneTemplate.cpp)

bs_set_compiler_options(BasaltEditorLib)

target_include_directories(BasaltEditorLib PUBLIC Source)
# glfw3.h pulls in GL/gl.h unless told not to; the engine and imgui both build
# with GLFW_INCLUDE_NONE (02-RepoAndBuild.md section 2.1), and the editor links
# ImGui's GLFW platform backend.
target_compile_definitions(BasaltEditorLib PRIVATE GLFW_INCLUDE_NONE)
# 12-Export.md section 12.1.1's third search step: the runtime directory a source
# build stages next to the build tree (Runtime/CMakeLists.txt).
target_compile_definitions(BasaltEditorLib PRIVATE BS_RUNTIMES_DIR="${CMAKE_BINARY_DIR}/Runtimes")
target_link_libraries(BasaltEditorLib PUBLIC Basalt)
# imgui is PUBLIC because the ImGui backend's headers include <imgui.h> and the
# layer's header is included by tests and the editor application.
target_link_libraries(BasaltEditorLib PUBLIC imgui)
target_link_libraries(BasaltEditorLib PRIVATE
	imguizmo
	nfd
	httplib::httplib
	meshoptimizer
	tinyexr_impl
	cgltf_impl
	mikktspace
	stb)

if(WIN32)
	# BCryptGenRandom, which the RPC server calls for its token. It lives in its own
	# import library and nothing else pulls it in transitively.
	target_link_libraries(BasaltEditorLib PRIVATE bcrypt)
endif()

# BasaltEditor executable, docs/design/02-RepoAndBuild.md section 2.2.6.
add_executable(BasaltEditor
	Source/EditorApp.cpp)

bs_set_compiler_options(BasaltEditor)

target_link_libraries(BasaltEditor PRIVATE BasaltEditorLib)

# The runtime file layout plus the editor shader set (02-RepoAndBuild.md
# sections 2.2.6 and 2.2.7).
bs_copy_runtime_files(BasaltEditor)
bs_copy_editor_files(BasaltEditor)

# 09-Scripting.md section 9.5.6: `cmake --build <preset> --target GenerateScriptDocs`
# rewrites Docs/ScriptingAPI.md from the registry the built editor holds. It is not part
# of the default build -- generating a file is not building -- and CI runs it to check the
# committed copy against the engine that was just built.
add_custom_target(GenerateScriptDocs
	COMMAND $<TARGET_FILE:BasaltEditor> --headless --null-gpu --no-rpc --generate-script-docs "${CMAKE_SOURCE_DIR}/Docs"
	DEPENDS BasaltEditor
	WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
	COMMENT "Generating Docs/ScriptingAPI.md from the scripting API registry"
	VERBATIM)