# Dear ImGui static library, docs/design/02-RepoAndBuild.md section 2.3.3.
# The sources come from the FetchContent checkout; the renderer backend is our
# own (ImGuiRendererNvrhi), so there is no imgui_impl_vulkan.

add_library(imgui STATIC
	${imgui_SOURCE_DIR}/imgui.cpp
	${imgui_SOURCE_DIR}/imgui_draw.cpp
	${imgui_SOURCE_DIR}/imgui_tables.cpp
	${imgui_SOURCE_DIR}/imgui_widgets.cpp
	${imgui_SOURCE_DIR}/imgui_demo.cpp
	${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp
	${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp)

target_include_directories(imgui SYSTEM PUBLIC ${imgui_SOURCE_DIR})
target_compile_definitions(imgui PUBLIC
	IMGUI_DISABLE_OBSOLETE_FUNCTIONS
	IMGUI_DEFINE_MATH_OPERATORS)
# The backend only uses window APIs; never pull in GL/gl.h (there is no OpenGL
# in this engine).
target_compile_definitions(imgui PRIVATE GLFW_INCLUDE_NONE)
target_link_libraries(imgui PUBLIC glfw)