# Basalt top-level build, docs/design/02-RepoAndBuild.md section 2.2.3.
# The order of the steps below is part of the contract: steps 2-3 must run
# before project(), step 8 before any target exists.

# 1. Minimum CMake (ShaderMake needs 3.30; FetchContent SYSTEM/EXCLUDE_FROM_ALL).
cmake_minimum_required(VERSION 3.30)

# 2. Our plain set(OPTION value) calls must override option() defaults in
# subprojects whose cmake_minimum_required predates policy CMP0077 (NVRHI
# declares 3.11).
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)

# 3. Apple hosts: macOS 13+, arm64 only in 1.0. Must be cache variables
# before project().
if(APPLE)
	# 13.3, not lower: std::format's floating-point formatting goes through
	# to_chars, which Apple's libc++ only has from 13.3, so anything that
	# formats a float fails to compile against an older target.
	set(CMAKE_OSX_DEPLOYMENT_TARGET "13.3" CACHE STRING "Minimum macOS deployment target")
	set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "Architectures to build")
endif()

# 4. The project. On Apple hosts OBJC is enabled too: nfd (nfd_cocoa.m) and
# GLFW (cocoa_*.m) ship Objective-C sources and neither enables the language
# project-wide, so a target with .m files elsewhere would fail to generate
# ("Missing variable is: CMAKE_OBJC_COMPILE_OBJECT").
if(APPLE)
	set(BS_PROJECT_LANGUAGES C CXX OBJC)
else()
	set(BS_PROJECT_LANGUAGES C CXX)
endif()
project(Basalt
	VERSION 0.1.0
	DESCRIPTION "Basalt - 3D game engine"
	LANGUAGES ${BS_PROJECT_LANGUAGES})

# 5. Build type check. One build directory per preset, single-config Ninja.
if(CMAKE_PROJECT_NAME STREQUAL PROJECT_NAME AND CMAKE_BUILD_TYPE STREQUAL "")
	message(FATAL_ERROR "Use a preset: cmake --preset debug | release | dist | asan (see CMakePresets.json)")
endif()
set(BS_VALID_BUILD_TYPES Debug Release Dist)
if(NOT CMAKE_BUILD_TYPE STREQUAL "" AND NOT CMAKE_BUILD_TYPE IN_LIST BS_VALID_BUILD_TYPES)
	message(FATAL_ERROR "CMAKE_BUILD_TYPE must be one of: Debug;Release;Dist")
endif()

# 6. Options (docs/design/02-RepoAndBuild.md section 2.2.3).
option(BS_BUILD_EDITOR "Build BasaltEditor, BasaltEditorLib, basaltctl, the editor shaders and the editor tests" ON)
option(BS_BUILD_TESTS "Build BasaltTests and BasaltEditorTests and register them with CTest" ON)
option(BS_ENABLE_PROFILING "Fetch Tracy and profile the engine with it" OFF)
option(BS_WARNINGS_AS_ERRORS "Add /WX or -Werror to first-party targets" ON)
option(BS_ENABLE_SANITIZERS "ASan + UBSan on every target (Linux/macOS, Debug only)" OFF)
option(BS_ENABLE_TSAN "ThreadSanitizer on every target (Clang on Linux, Debug only)" OFF)
option(BS_BUILD_FUZZERS "Build the libFuzzer targets SceneFuzzer and JsonRpcFuzzer" OFF)
option(BS_TEST_SELF_TEST_PROBES "Compile the probe tests used by 'Testing: expected log errors are enforced'" ON)

if(CMAKE_BUILD_TYPE STREQUAL "Dist" AND (BS_BUILD_EDITOR OR BS_BUILD_TESTS))
	message(FATAL_ERROR
		"Dist builds only BasaltRuntime: configure with -DBS_BUILD_EDITOR=OFF -DBS_BUILD_TESTS=OFF "
		"(the 'dist' preset does this)")
endif()

if(BS_ENABLE_SANITIZERS AND BS_ENABLE_TSAN)
	message(FATAL_ERROR "BS_ENABLE_SANITIZERS and BS_ENABLE_TSAN are mutually exclusive")
endif()

# 7. Global settings (section 2.2.2).
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL" CACHE STRING "" FORCE)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 8. The Dist configuration: Release flags, plus LTO and imported-config mapping.
foreach(lang C CXX)
	set(CMAKE_${lang}_FLAGS_DIST "${CMAKE_${lang}_FLAGS_RELEASE}" CACHE STRING "" FORCE)
endforeach()
foreach(kind EXE SHARED MODULE STATIC)
	set(CMAKE_${kind}_LINKER_FLAGS_DIST "${CMAKE_${kind}_LINKER_FLAGS_RELEASE}" CACHE STRING "" FORCE)
endforeach()
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_DIST ON)
set(CMAKE_MAP_IMPORTED_CONFIG_DIST "Release;RelWithDebInfo;" CACHE STRING "" FORCE)

# 9. Sanitizers.
if(BS_ENABLE_SANITIZERS)
	if(MSVC OR NOT "${CMAKE_BUILD_TYPE}" STREQUAL "Debug")
		message(FATAL_ERROR "BS_ENABLE_SANITIZERS requires Linux/macOS and CMAKE_BUILD_TYPE=Debug")
	endif()
	add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
	add_link_options(-fsanitize=address,undefined)
elseif(BS_ENABLE_TSAN)
	if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT UNIX OR NOT "${CMAKE_BUILD_TYPE}" STREQUAL "Debug")
		message(FATAL_ERROR "BS_ENABLE_TSAN requires Clang on Linux and CMAKE_BUILD_TYPE=Debug")
	endif()
	add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
	add_link_options(-fsanitize=thread)
endif()

if(BS_BUILD_FUZZERS)
	if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT BS_ENABLE_SANITIZERS OR NOT BS_BUILD_EDITOR)
		message(FATAL_ERROR "BS_BUILD_FUZZERS requires Clang, BS_ENABLE_SANITIZERS and BS_BUILD_EDITOR")
	endif()
	add_compile_options(-fsanitize=fuzzer-no-link)
endif()

# 10. Our CMake modules, in this order.
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(CompilerOptions)
include(Platform)
include(Dependencies)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/Shaders.cmake")
	include(Shaders)
endif()

# 11. Subdirectories.
add_subdirectory(Basalt)
add_subdirectory(Runtime)
if(BS_BUILD_EDITOR)
	add_subdirectory(Editor)
	add_subdirectory(Tools/basaltctl)
endif()
if(BS_BUILD_TESTS)
	enable_testing()
	include(Testing)
	add_subdirectory(Tests)
endif()