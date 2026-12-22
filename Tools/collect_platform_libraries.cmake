# Collects the platform libraries a package needs next to the runtime executable
# (12-Export.md section 12.1.1's table). Run with `cmake -P`:
#
#   cmake -DBS_PLATFORM_NAME=<Windows|macOS|Linux> -DBS_RUNTIME_DIRECTORY=<dir> \
#         -P Tools/collect_platform_libraries.cmake
#
# A library that is not on this machine is not an error: the runtime directory is
# what the exporter copies from, and a package missing its Vulkan loader fails
# there with the path it looked in, which says more than a configure-time message
# would. Linux needs nothing: glibc, libvulkan.so.1, libdl, libpthread and libm
# come from the system (section 12.3.3).

if(NOT DEFINED BS_PLATFORM_NAME OR NOT DEFINED BS_RUNTIME_DIRECTORY)
	message(FATAL_ERROR "BS_PLATFORM_NAME and BS_RUNTIME_DIRECTORY are required")
endif()

if(BS_PLATFORM_NAME STREQUAL "macOS")
	# MoltenVK ships with the LunarG SDK, which is also where DXC comes from.
	set(BS_VULKAN_LIBRARY_DIRECTORY "$ENV{VULKAN_SDK}/lib")
	foreach(name libvulkan.1.dylib libMoltenVK.dylib MoltenVK_icd.json)
		if(EXISTS "${BS_VULKAN_LIBRARY_DIRECTORY}/${name}")
			file(COPY "${BS_VULKAN_LIBRARY_DIRECTORY}/${name}" DESTINATION "${BS_RUNTIME_DIRECTORY}")
		else()
			message(STATUS "collect_platform_libraries: '${name}' not found under ${BS_VULKAN_LIBRARY_DIRECTORY}")
		endif()
	endforeach()
elseif(BS_PLATFORM_NAME STREQUAL "Windows")
	# The Microsoft C++ runtime the executable was linked against.
	foreach(name vcruntime140.dll vcruntime140_1.dll msvcp140.dll)
		find_file(BS_LIBRARY "${name}" HINTS "$ENV{VCToolsRedistDir}" "$ENV{VCToolsInstallDir}"
			PATH_SUFFIXES "bin/Hostx64/x64" NO_DEFAULT_PATH)
		if(BS_LIBRARY)
			file(COPY "${BS_LIBRARY}" DESTINATION "${BS_RUNTIME_DIRECTORY}")
		else()
			message(STATUS "collect_platform_libraries: '${name}' not found in the Visual C++ redistributable")
		endif()
	endforeach()
endif()