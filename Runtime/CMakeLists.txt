# BasaltRuntime executable, docs/design/02-RepoAndBuild.md section 2.2.6.
# The Dist configuration's linker map and the export staging templates are
# added by later milestones.

add_executable(BasaltRuntime
	Source/DemoSceneLayer.cpp
	Source/RuntimeApp.cpp
	Source/RuntimeApplication.cpp)

bs_set_compiler_options(BasaltRuntime)

target_link_libraries(BasaltRuntime PRIVATE Basalt)

# The runtime file layout (02-RepoAndBuild.md section 2.2.6).
bs_copy_runtime_files(BasaltRuntime)