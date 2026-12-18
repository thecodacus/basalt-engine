# ImGuizmo static library, docs/design/02-RepoAndBuild.md section 2.3.3.
# Upstream's own CMake builds six widget files and doesn't link ImGui, so we
# use only ImGuizmo.cpp. Always upgraded together with ImGui.

add_library(imguizmo STATIC
	${imguizmo_SOURCE_DIR}/src/ImGuizmo.cpp)

target_include_directories(imguizmo SYSTEM PUBLIC ${imguizmo_SOURCE_DIR}/src)
target_link_libraries(imguizmo PUBLIC imgui)