# BasaltRuntime executable, docs/design/02-RepoAndBuild.md section 2.2.6.
# The export staging templates are added by later milestones.

add_executable(BasaltRuntime
	Source/GameLayer.cpp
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

# Section 12.3.3: the exported Linux binary carries `RPATH=$ORIGIN` and links
# libstdc++ and libgcc statically, which is what keeps one package running on a
# machine whose libstdc++ is older than the build machine's. libvulkan.so.1,
# libdl, libpthread and libm stay dynamic; X11/Wayland and the audio libraries are
# loaded at runtime by GLFW and miniaudio.
if(UNIX AND NOT APPLE)
	target_link_options(BasaltRuntime PRIVATE "SHELL:-Wl,-rpath,\$ORIGIN" "-static-libstdc++" "-static-libgcc")
endif()

# The runtime file layout (02-RepoAndBuild.md section 2.2.6).
bs_copy_runtime_files(BasaltRuntime)

# 12-Export.md section 12.1.1's runtime directory: the exporter copies a prebuilt
# runtime from <build>/Runtimes/<Platform>-<Config>/, so a Debug build produces
# none and an export from a Debug editor looks for the Release one.
if(CMAKE_BUILD_TYPE STREQUAL "Dist" OR CMAKE_BUILD_TYPE STREQUAL "Release")
	if(WIN32)
		set(BS_PLATFORM_NAME "Windows")
	elseif(APPLE)
		set(BS_PLATFORM_NAME "macOS")
	else()
		set(BS_PLATFORM_NAME "Linux")
	endif()
	set(BS_RUNTIME_DIRECTORY "${CMAKE_BINARY_DIR}/Runtimes/${BS_PLATFORM_NAME}-${CMAKE_BUILD_TYPE}")

	# `runtime.json` names the version the exporter compares against its own (E011)
	# and the pak format the reader accepts, which is `PakFormatVersion` in
	# Basalt/FileSystem/PakArchive.h -- a runtime that declares a newer format than
	# the reader knows is refused (PakArchive.cpp).
	set(BS_RUNTIME_JSON "{\n  \"EngineVersion\": \"${PROJECT_VERSION}\",\n  \"Platform\": \"${BS_PLATFORM_NAME}\",\n  \"Config\": \"${CMAKE_BUILD_TYPE}\",\n  \"PakFormatVersion\": 1\n}\n")
	file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/Runtimes/runtime.json" CONTENT "${BS_RUNTIME_JSON}")

	add_custom_command(TARGET BasaltRuntime POST_BUILD
		COMMAND "${CMAKE_COMMAND}" -E make_directory "${BS_RUNTIME_DIRECTORY}"
		COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:BasaltRuntime>"
			"${BS_RUNTIME_DIRECTORY}/$<TARGET_FILE_NAME:BasaltRuntime>"
		COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CMAKE_BINARY_DIR}/Runtimes/runtime.json"
			"${BS_RUNTIME_DIRECTORY}/runtime.json"
		COMMAND "${CMAKE_COMMAND}" -DBS_PLATFORM_NAME=${BS_PLATFORM_NAME} -DBS_RUNTIME_DIRECTORY=${BS_RUNTIME_DIRECTORY}
			-P "${CMAKE_SOURCE_DIR}/Tools/collect_platform_libraries.cmake"
		VERBATIM
		COMMENT "Staging ${BS_PLATFORM_NAME}-${CMAKE_BUILD_TYPE} into build/Runtimes")
endif()