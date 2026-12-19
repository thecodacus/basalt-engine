# basaltctl executable, docs/design/02-RepoAndBuild.md section 2.2.6.
# Stand-alone: links only nlohmann_json and cpp-httplib (M0.5 adds them),
# never Basalt.

# The part of the CLI that is not `main`: the argument parser of section 11.5.3,
# the HTTP client of section 11.2.3 and the discovery of section 11.5.1. A
# library rather than one translation unit because 13-Testing.md tests the
# parser with no server and the exit codes with a headless editor, and both of
# those need to link this and not run the executable's `main`.
add_library(basaltctl_core STATIC
	Source/Cli.cpp
	Source/EditorProcess.cpp
	Source/Mcp.cpp
	Source/RpcClient.cpp)

bs_set_compiler_options(basaltctl_core)

target_link_libraries(basaltctl_core PUBLIC
	nlohmann_json::nlohmann_json
	httplib::httplib)

target_include_directories(basaltctl_core PUBLIC Source)

add_executable(basaltctl
	Source/Main.cpp)

bs_set_compiler_options(basaltctl)

target_link_libraries(basaltctl PRIVATE
	basaltctl_core)