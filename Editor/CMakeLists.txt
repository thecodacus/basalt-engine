# BasaltEditorLib, docs/design/02-RepoAndBuild.md section 2.2.6.
# Editor-only code: panels, ImGui backend, commands/undo, RPC server,
# asset importers/cooker, gizmos and the exporter. Never linked into BasaltRuntime.

add_library(BasaltEditorLib STATIC
	Source/Editor/EditorVersion.cpp)

bs_set_compiler_options(BasaltEditorLib)

target_include_directories(BasaltEditorLib PUBLIC Source)
target_link_libraries(BasaltEditorLib PUBLIC Basalt)
target_link_libraries(BasaltEditorLib PRIVATE
	imgui
	imguizmo
	nfd
	httplib::httplib
	meshoptimizer
	tinyexr_impl
	cgltf_impl
	mikktspace)

# BasaltEditor executable, docs/design/02-RepoAndBuild.md section 2.2.6.
add_executable(BasaltEditor
	Source/EditorApp.cpp)

bs_set_compiler_options(BasaltEditor)

target_link_libraries(BasaltEditor PRIVATE BasaltEditorLib)