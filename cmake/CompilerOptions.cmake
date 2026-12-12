# Compiler and linker options for first-party targets,
# docs/design/02-RepoAndBuild.md section 2.2.5.
#
# Every first-party target calls bs_set_compiler_options() right after
# add_library/add_executable. Third-party targets never get these flags.

function(bs_set_compiler_options target)
	# 1. The C++20 compile feature, publicly, so dependents inherit it.
	target_compile_features(${target} PUBLIC cxx_std_20)

	# 2. Compile definitions, PUBLIC so every dependent target sees them.
	# Exactly one build-configuration macro is 1; all three are always defined
	# as 0 or 1, so code tests them with #if, never #ifdef (14 section 14.5).
	if(CMAKE_BUILD_TYPE STREQUAL "Debug")
		target_compile_definitions(${target} PUBLIC BS_DEBUG=1 BS_RELEASE=0 BS_DIST=0)
	elseif(CMAKE_BUILD_TYPE STREQUAL "Release")
		target_compile_definitions(${target} PUBLIC BS_DEBUG=0 BS_RELEASE=1 BS_DIST=0)
	elseif(CMAKE_BUILD_TYPE STREQUAL "Dist")
		target_compile_definitions(${target} PUBLIC BS_DEBUG=0 BS_RELEASE=0 BS_DIST=1)
	endif()

	if(NOT CMAKE_BUILD_TYPE STREQUAL "Dist")
		target_compile_definitions(${target} PUBLIC BS_ENABLE_ASSERTS=1)
	endif()

	if(WIN32)
		target_compile_definitions(${target} PUBLIC
			BS_PLATFORM_WINDOWS=1
			NOMINMAX
			WIN32_LEAN_AND_MEAN
			_CRT_SECURE_NO_WARNINGS)
	elseif(APPLE)
		target_compile_definitions(${target} PUBLIC BS_PLATFORM_MACOS=1)
	else()
		target_compile_definitions(${target} PUBLIC BS_PLATFORM_LINUX=1)
	endif()

	if(BS_ENABLE_PROFILING)
		target_compile_definitions(${target} PUBLIC BS_ENABLE_PROFILING=1)
	endif()

	# 3. Compiler and linker flags, PRIVATE.
	if(MSVC)
		target_compile_options(${target} PRIVATE
			/W4 /permissive- /Zc:__cplusplus /Zc:preprocessor /utf-8 /MP /EHsc
			/wd4100 /wd4201)
		if(BS_WARNINGS_AS_ERRORS)
			target_compile_options(${target} PRIVATE /WX)
		endif()
		if(CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "Dist")
			target_compile_options(${target} PRIVATE /Zi /O2)
			target_link_options(${target} PRIVATE /DEBUG /OPT:REF /OPT:ICF)
		endif()
	else()
		target_compile_options(${target} PRIVATE
			-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion
			-Wnon-virtual-dtor -Wold-style-cast -Woverloaded-virtual
			-Wnull-dereference -Wno-unused-parameter)
		if(BS_WARNINGS_AS_ERRORS)
			target_compile_options(${target} PRIVATE -Werror)
		endif()
		if(CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "Dist")
			target_compile_options(${target} PRIVATE -g -O2)
		endif()
	endif()
endfunction()