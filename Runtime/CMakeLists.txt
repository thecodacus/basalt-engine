# BasaltRuntime executable, docs/design/02-RepoAndBuild.md section 2.2.6.
# The export staging templates are added by later milestones.

add_executable(BasaltRuntime
	Source/DemoSceneLayer.cpp
	Source/RuntimeApp.cpp
	Source/RuntimeApplication.cpp)

bs_set_compiler_options(BasaltRuntime)

target_link_libraries(BasaltRuntime PRIVATE Basalt)

# The Dist linker map, 02-RepoAndBuild.md section 2.2.6 and 01 section 1.5:
# Tools/check_dist_symbols.py reads the map rather than the binary, because the
# shipped binary is stripped and no longer carries the names. Each linker spells
# it differently. MSVC's own generator hands link options straight to link.exe,
# so they are written the way link.exe wants them and not the way cl.exe would
# forward them: a leading /link here is passed through verbatim and answerable
# only by LNK4044.
if(CMAKE_BUILD_TYPE STREQUAL "Dist")
	set(BS_DIST_MAP "${CMAKE_BINARY_DIR}/bin/BasaltRuntime.map")
	if(MSVC)
		target_link_options(BasaltRuntime PRIVATE "SHELL:/MAP:\"${BS_DIST_MAP}\"")
	elseif(APPLE)
		target_link_options(BasaltRuntime PRIVATE "-Wl,-map,${BS_DIST_MAP}")
	else()
		target_link_options(BasaltRuntime PRIVATE "-Wl,-Map=${BS_DIST_MAP}")
	endif()
endif()

# The runtime file layout (02-RepoAndBuild.md section 2.2.6).
bs_copy_runtime_files(BasaltRuntime)