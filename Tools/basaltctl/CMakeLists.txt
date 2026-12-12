# basaltctl executable, docs/design/02-RepoAndBuild.md section 2.2.6.
# Stand-alone: links only nlohmann_json and cpp-httplib (M0.5 adds them),
# never Basalt.

add_executable(basaltctl
	Source/Main.cpp)

bs_set_compiler_options(basaltctl)

target_link_libraries(basaltctl PRIVATE
	nlohmann_json::nlohmann_json
	httplib::httplib)