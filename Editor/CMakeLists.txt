# BasaltEditorLib, docs/design/02-RepoAndBuild.md section 2.2.6.
# Editor-only code: panels, ImGui backend, commands/undo, RPC server,
# asset importers/cooker, gizmos and the exporter. Never linked into BasaltRuntime.

add_library(BasaltEditorLib STATIC
	Source/Editor/AssetPipeline/AssetDependencies.cpp
	Source/Editor/AssetPipeline/AssetMetaFile.cpp
	Source/Editor/AssetPipeline/AudioClipImporter.cpp
	Source/Editor/AssetPipeline/DerivedDataCache.cpp
	Source/Editor/AssetPipeline/EditorAssetManager.cpp
	Source/Editor/AssetPipeline/EnvironmentMapImporter.cpp
	Source/Editor/AssetPipeline/FontImporter.cpp
	Source/Editor/AssetPipeline/GltfImporter.cpp
	Source/Editor/AssetPipeline/MaterialImporter.cpp
	Source/Editor/AssetPipeline/ModelManifest.cpp
	Source/Editor/AssetPipeline/ScriptImporter.cpp
	Source/Editor/AssetPipeline/TextureAssets.cpp
	Source/Editor/AssetPipeline/TextureImporter.cpp
	Source/Editor/EditorApplication.cpp
	Source/Editor/EditorContext.cpp
	Source/Editor/EditorLayer.cpp
	Source/Editor/EditorVersion.cpp
	Source/Editor/ImGui/ImGuiRendererNvrhi.cpp
	Source/Editor/Project/Project.cpp)

bs_set_compiler_options(BasaltEditorLib)

target_include_directories(BasaltEditorLib PUBLIC Source)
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

# BasaltEditor executable, docs/design/02-RepoAndBuild.md section 2.2.6.
add_executable(BasaltEditor
	Source/EditorApp.cpp)

bs_set_compiler_options(BasaltEditor)

target_link_libraries(BasaltEditor PRIVATE BasaltEditorLib)

# The runtime file layout plus the editor shader set (02-RepoAndBuild.md
# sections 2.2.6 and 2.2.7).
bs_copy_runtime_files(BasaltEditor)
bs_copy_editor_files(BasaltEditor)