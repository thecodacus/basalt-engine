# Basalt core library, docs/design/02-RepoAndBuild.md section 2.2.6.
# The source list is explicit and grows per milestone; file(GLOB) is forbidden.

add_library(Basalt STATIC
	Source/Basalt/Core/Version.cpp)

bs_set_compiler_options(Basalt)

target_include_directories(Basalt PUBLIC Source)