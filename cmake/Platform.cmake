# Per-OS settings and compiler minimums,
# docs/design/02-RepoAndBuild.md section 2.4.

# Section 2.4.1: compiler minimums, enforced at configure time.
if(MSVC AND MSVC_VERSION LESS 1940)
	message(FATAL_ERROR "Visual Studio 2022 17.10 or newer is required (MSVC 19.40+); found ${MSVC_VERSION}")
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 15.0)
	message(FATAL_ERROR "Xcode 15 (AppleClang 15) or newer is required; found ${CMAKE_CXX_COMPILER_VERSION}")
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 13.2)
	message(FATAL_ERROR "GCC 13.2 or newer is required; found ${CMAKE_CXX_COMPILER_VERSION}")
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 18.1)
	message(FATAL_ERROR "Clang 18.1 or newer is required; found ${CMAKE_CXX_COMPILER_VERSION}")
endif()

# Section 2.4.3: arm64 only in 1.0 on Apple hosts.
if(APPLE AND NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
	message(FATAL_ERROR "CMAKE_OSX_ARCHITECTURES must be arm64 in 1.0; found '${CMAKE_OSX_ARCHITECTURES}'")
endif()