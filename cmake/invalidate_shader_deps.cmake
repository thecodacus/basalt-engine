# Forces ShaderMake to recompile the permutations whose shared includes changed.
#
# ShaderMake (pinned commit d7550f0, cmake/Dependencies.cmake) decides per
# permutation whether to skip compilation from a .deps file next to its
# output. For DXC that file lists only the top-level source file: upstream
# reads compiler-reported dependencies for Slang and Metal only, and DXC has
# no dependency output. A change to a shared .hlsli re-runs ShaderMake (the
# target's DEPENDS list covers every include) but would otherwise never
# recompile the permutations that include it, leaving the staged blob stale.
#
# This script hashes every shader input (cmake -E md5sum, content-based, so
# the check is exact at any edit-to-build delay) and, when the inputs changed
# since the previous run, deletes ShaderMake's .deps files. Every permutation
# then has an unreadable deps file, which forces a compile, and ShaderMake
# recompiles and rewrites them. Nothing here depends on the deps file format.
#
# Usage:
#   cmake -DOUTPUT_DIR=<dir> -DINPUT_FILE=<file> -DHASH_FILE=<file> \
#         -P invalidate_shader_deps.cmake
# INPUT_FILE holds one absolute shader source or include path per line; it
# is written by bs_shadermake_add_target at configure time.

if(NOT DEFINED OUTPUT_DIR OR NOT DEFINED INPUT_FILE OR NOT DEFINED HASH_FILE)
	message(FATAL_ERROR "invalidate_shader_deps.cmake needs OUTPUT_DIR, INPUT_FILE and HASH_FILE")
endif()

file(READ "${INPUT_FILE}" inputsText)
string(REPLACE "\n" ";" inputsList "${inputsText}")
set(shaderInputs "")
foreach(input IN LISTS inputsList)
	if(NOT input STREQUAL "")
		list(APPEND shaderInputs "${input}")
	endif()
endforeach()

if(shaderInputs STREQUAL "")
	message(FATAL_ERROR "no shader inputs listed in ${INPUT_FILE}")
endif()

execute_process(
	COMMAND "${CMAKE_COMMAND}" -E md5sum ${shaderInputs}
	OUTPUT_VARIABLE currentHashes
	RESULT_VARIABLE hashResult
	ERROR_VARIABLE hashError
)
if(NOT hashResult EQUAL 0)
	message(FATAL_ERROR "cmake -E md5sum failed: ${hashError}")
endif()

set(previousHashes "")
if(EXISTS "${HASH_FILE}")
	file(READ "${HASH_FILE}" previousHashes)
endif()

if(previousHashes STREQUAL currentHashes)
	return()
endif()

# The inputs changed: delete ShaderMake's per-permutation dependency files so
# every permutation recompiles. The .deps directories themselves stay; only
# their contents go.
file(GLOB depsFiles "${OUTPUT_DIR}/.ShaderMake.*.deps/*")
if(NOT depsFiles STREQUAL "")
	file(REMOVE ${depsFiles})
endif()

file(WRITE "${HASH_FILE}" "${currentHashes}")
