# Third-party dependencies, docs/design/02-RepoAndBuild.md section 2.3.
#
# Every FetchContent dependency is declared the same way: its options are set
# as plain variables immediately before its declaration, GIT_TAG is the full
# commit SHA from section 2.3.1 with the tag name in a trailing comment,
# GIT_SHALLOW is FALSE (a shallow fetch cannot check out an arbitrary SHA),
# SYSTEM and EXCLUDE_FROM_ALL. Single-file libraries are vendored under
# ThirdParty/ with VERSION.txt and LICENSE (section 2.3.2).

include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

# The Vulkan SDK is the only system dependency (section 2.3.4).
find_package(Vulkan 1.4 REQUIRED)
find_package(Threads REQUIRED)

# ---- NVRHI (RHI over Vulkan) ------------------------------------------------
set(NVRHI_WITH_VULKAN ON)
set(NVRHI_WITH_DX12 OFF)
set(NVRHI_WITH_VALIDATION ON)
set(NVRHI_WITH_RTXMU OFF)
set(NVRHI_WITH_AFTERMATH OFF)
set(NVRHI_WITH_NVAPI OFF)
set(NVRHI_BUILD_SHARED OFF)
set(NVRHI_INSTALL OFF)
set(NVRHI_BUILD_TESTS OFF)
set(NVRHI_FETCH_VULKAN_HEADERS OFF)
FetchContent_Declare(nvrhi
	GIT_REPOSITORY https://github.com/NVIDIA-RTX/NVRHI.git
	GIT_TAG 648f745142a929a1a61c91799a3be1f6969bbcf8 # HEAD of main (no tags)
	GIT_SHALLOW FALSE
	GIT_SUBMODULES "" # RTXMU not needed
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(nvrhi)

# ---- ShaderMake (HLSL -> SPIR-V build tool) ---------------------------------
set(SHADERMAKE_FIND_COMPILERS ON)
set(SHADERMAKE_FIND_DXC_VK ON)
set(SHADERMAKE_FIND_DXC OFF)
set(SHADERMAKE_FIND_FXC OFF)
set(SHADERMAKE_FIND_SLANG OFF)
set(SHADERMAKE_TOOL ON)
FetchContent_Declare(ShaderMake
	GIT_REPOSITORY https://github.com/NVIDIA-RTX/ShaderMake.git
	GIT_TAG d7550f0fc69e724461eafbb0462467f2bec1b708 # HEAD of main (no tags)
	GIT_SHALLOW FALSE
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(ShaderMake)

# ---- GLFW (window and input) -------------------------------------------------
set(GLFW_BUILD_EXAMPLES OFF)
set(GLFW_BUILD_TESTS OFF)
set(GLFW_BUILD_DOCS OFF)
set(GLFW_INSTALL OFF)
set(GLFW_BUILD_X11 ON)
if(UNIX AND NOT APPLE)
	# Both backends are compiled; GLFW picks one at runtime (section 2.4.4).
	set(GLFW_BUILD_WAYLAND ON)
endif()
set(BUILD_SHARED_LIBS OFF)
FetchContent_Declare(glfw
	GIT_REPOSITORY https://github.com/glfw/glfw.git
	GIT_TAG d9d6f0f1f967807ffade6598ea9a631ebaf37a56 # 3.5.1
	GIT_SHALLOW FALSE
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(glfw)

# ---- glm (math) --------------------------------------------------------------
set(GLM_BUILD_LIBRARY OFF)
set(GLM_BUILD_TESTS OFF)
set(GLM_BUILD_INSTALL OFF)
FetchContent_Declare(glm
	GIT_REPOSITORY https://github.com/g-truc/glm.git
	GIT_TAG 8d1fd52e5ab5590e2c81768ace50c72bae28f2ed # 1.0.3
	GIT_SHALLOW FALSE
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(glm)
# Every user gets these (section 2.3.3). GLM_FORCE_INTRINSICS is deliberately
# NOT set: it keeps glm types layout-identical across x64/arm64.
target_compile_definitions(glm INTERFACE
	GLM_FORCE_DEPTH_ZERO_TO_ONE
	GLM_ENABLE_EXPERIMENTAL
	GLM_FORCE_SILENT_WARNINGS)
if(NOT TARGET glm::glm)
	add_library(glm::glm ALIAS glm)
endif()

# ---- EnTT (ECS storage, behind Scene/Entity) ---------------------------------
set(ENTT_INCLUDE_HEADERS OFF)
set(ENTT_INSTALL OFF)
set(ENTT_BUILD_TESTING OFF)
FetchContent_Declare(EnTT
	GIT_REPOSITORY https://github.com/skypjack/entt.git
	GIT_TAG b4e58bdd364ad72246c123a0c28538eab3252672 # v3.16.0
	GIT_SHALLOW FALSE
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(EnTT)

# ---- Jolt Physics -------------------------------------------------------------
# Every option's rationale is in docs/design/07-Physics.md section 7.1.
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF)
set(OVERRIDE_CXX_FLAGS OFF)
set(INTERPROCEDURAL_OPTIMIZATION OFF)
if(CMAKE_BUILD_TYPE STREQUAL "Dist")
	set(INTERPROCEDURAL_OPTIMIZATION ON)
endif()
set(ENABLE_ALL_WARNINGS OFF)
set(ENABLE_INSTALL OFF)
set(ENABLE_OBJECT_STREAM OFF)
set(OBJECT_LAYER_BITS 16 CACHE STRING "Object layer bits (07 section 7.2.3)")
set(CPP_RTTI_ENABLED ON)
set(CPP_EXCEPTIONS_ENABLED OFF)
set(FLOATING_POINT_EXCEPTIONS_ENABLED OFF)
set(DOUBLE_PRECISION OFF)
set(CROSS_PLATFORM_DETERMINISTIC OFF)
set(GENERATE_DEBUG_SYMBOLS ON)
set(JPH_BUILD_SHARED_LIBS OFF)
set(JPH_USE_DX12 OFF)
set(JPH_USE_VK OFF)
set(JPH_USE_MTL OFF)
set(JPH_USE_CPU_COMPUTE OFF)
set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE OFF)
set(PROFILER_IN_DEBUG_AND_RELEASE OFF)
set(USE_AVX OFF)
set(USE_AVX2 OFF)
set(USE_AVX512 OFF)
set(USE_LZCNT OFF)
set(USE_TZCNT OFF)
set(USE_F16C OFF)
set(USE_FMADD OFF)
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
	set(USE_ASSERTS ON)
else()
	set(USE_ASSERTS OFF)
endif()
FetchContent_Declare(JoltPhysics
	GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
	GIT_TAG cf16769bb0ede9c45d57d06068ff0689e9702f5c # v5.7.0
	GIT_SHALLOW FALSE
	GIT_SUBMODULES ""
	SOURCE_SUBDIR Build
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(JoltPhysics)

# ---- Lua 5.4 (compiled as C++, section 2.3.3) --------------------------------
# The repository has no CMakeLists.txt, so MakeAvailable only downloads it.
FetchContent_Declare(lua
	GIT_REPOSITORY https://github.com/lua/lua.git
	GIT_TAG 312b9efaa1061c2c4cad08554dbc1351c3270eef # v5.4.9
	GIT_SHALLOW FALSE
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(lua)

add_library(lua_static STATIC
	${lua_SOURCE_DIR}/lapi.c
	${lua_SOURCE_DIR}/lauxlib.c
	${lua_SOURCE_DIR}/lbaselib.c
	${lua_SOURCE_DIR}/lcode.c
	${lua_SOURCE_DIR}/lcorolib.c
	${lua_SOURCE_DIR}/lctype.c
	${lua_SOURCE_DIR}/ldblib.c
	${lua_SOURCE_DIR}/ldebug.c
	${lua_SOURCE_DIR}/ldo.c
	${lua_SOURCE_DIR}/ldump.c
	${lua_SOURCE_DIR}/lfunc.c
	${lua_SOURCE_DIR}/lgc.c
	${lua_SOURCE_DIR}/linit.c
	${lua_SOURCE_DIR}/liolib.c
	${lua_SOURCE_DIR}/llex.c
	${lua_SOURCE_DIR}/lmathlib.c
	${lua_SOURCE_DIR}/lmem.c
	${lua_SOURCE_DIR}/loadlib.c
	${lua_SOURCE_DIR}/lobject.c
	${lua_SOURCE_DIR}/lopcodes.c
	${lua_SOURCE_DIR}/loslib.c
	${lua_SOURCE_DIR}/lparser.c
	${lua_SOURCE_DIR}/lstate.c
	${lua_SOURCE_DIR}/lstring.c
	${lua_SOURCE_DIR}/lstrlib.c
	${lua_SOURCE_DIR}/ltable.c
	${lua_SOURCE_DIR}/ltablib.c
	${lua_SOURCE_DIR}/ltm.c
	${lua_SOURCE_DIR}/lundump.c
	${lua_SOURCE_DIR}/lutf8lib.c
	${lua_SOURCE_DIR}/lvm.c
	${lua_SOURCE_DIR}/lzio.c)
foreach(lua_source
	lapi.c lauxlib.c lbaselib.c lcode.c lcorolib.c lctype.c ldblib.c ldebug.c
	ldo.c ldump.c lfunc.c lgc.c linit.c liolib.c llex.c lmathlib.c lmem.c
	loadlib.c lobject.c lopcodes.c loslib.c lparser.c lstate.c lstring.c
	lstrlib.c ltable.c ltablib.c ltm.c lundump.c lutf8lib.c lvm.c lzio.c)
	set_source_files_properties(${lua_SOURCE_DIR}/${lua_source} PROPERTIES LANGUAGE CXX)
endforeach()
# /TP (MSVC) or -x c++ (others) forces C++ compilation of the .c sources.
target_compile_options(lua_static PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/TP> $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-x;c++>)
target_include_directories(lua_static SYSTEM PUBLIC ${lua_SOURCE_DIR})
if(NOT WIN32)
	target_compile_definitions(lua_static PUBLIC LUA_USE_POSIX)
endif()
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
	target_compile_definitions(lua_static PUBLIC LUA_USE_APICHECK)
endif()
# Warnings are suppressed (section 2.3.3).
target_compile_options(lua_static PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-w> $<$<CXX_COMPILER_ID:MSVC>:/w>)

# ---- sol2 (header-only; our own INTERFACE target, section 2.3.3) -------------
# SOURCE_SUBDIR _no_cmake does not exist, so MakeAvailable only downloads the
# sources and sol2's own CMake (which would find or build its own Lua) never
# runs.
FetchContent_Declare(sol2
	GIT_REPOSITORY https://github.com/ThePhD/sol2.git
	GIT_TAG 9190880c593dfb018ccf5cc9729ab87739709862 # v3.5.0
	GIT_SHALLOW FALSE
	SOURCE_SUBDIR _no_cmake
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(sol2)

add_library(sol2 INTERFACE)
target_include_directories(sol2 SYSTEM INTERFACE ${sol2_SOURCE_DIR}/include)
target_link_libraries(sol2 INTERFACE lua_static)
# SOL_EXCEPTIONS_SAFE_PROPAGATION and SOL_PROPAGATE_EXCEPTIONS are deliberately
# left undefined so sol2 turns C++ exceptions thrown in bindings into Lua
# errors (section 2.3.3).
target_compile_definitions(sol2 INTERFACE
	SOL_USING_CXX_LUA=1
	SOL_ALL_SAFETIES_ON=$<IF:$<CONFIG:Dist>,0,1>
	SOL_SAFE_NUMERICS=1
	SOL_PRINT_ERRORS=0)

# ---- spdlog (bundled fmt) ------------------------------------------------------
set(SPDLOG_BUILD_SHARED OFF)
set(SPDLOG_BUILD_EXAMPLE OFF)
set(SPDLOG_BUILD_TESTS OFF)
set(SPDLOG_BUILD_BENCH OFF)
set(SPDLOG_INSTALL OFF)
set(SPDLOG_FMT_EXTERNAL OFF)
FetchContent_Declare(spdlog
	GIT_REPOSITORY https://github.com/gabime/spdlog.git
	GIT_TAG 79524ddd08a4ec981b7fea76afd08ee05f83755d # v1.17.0
	GIT_SHALLOW FALSE
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(spdlog)

# ---- nlohmann/json --------------------------------------------------------------
set(JSON_BuildTests OFF)
set(JSON_Install OFF)
set(JSON_MultipleHeaders OFF)
set(JSON_ImplicitConversions OFF)
set(JSON_GlobalUDLs OFF)
FetchContent_Declare(nlohmann_json
	GIT_REPOSITORY https://github.com/nlohmann/json.git
	GIT_TAG 55f93686c01528224f448c19128836e7df245f72 # v3.12.0
	GIT_SHALLOW FALSE
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(nlohmann_json)

# ---- meshoptimizer (editor only) ------------------------------------------------
set(MESHOPT_BUILD_DEMO OFF)
set(MESHOPT_BUILD_GLTFPACK OFF)
set(MESHOPT_BUILD_SHARED_LIBS OFF)
set(MESHOPT_INSTALL OFF)
FetchContent_Declare(meshoptimizer
	GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
	GIT_TAG 9e1f07b159d3cb777f1c67ed31fc11fd117986f4 # v1.3
	GIT_SHALLOW FALSE
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(meshoptimizer)

# ---- zstd (pak compression) ------------------------------------------------------
set(ZSTD_BUILD_PROGRAMS OFF)
set(ZSTD_BUILD_TESTS OFF)
set(ZSTD_BUILD_CONTRIB OFF)
set(ZSTD_USE_STATIC_RUNTIME OFF)
set(ZSTD_BUILD_SHARED OFF)
set(ZSTD_BUILD_STATIC ON)
set(ZSTD_BUILD_DICTBUILDER OFF)
set(ZSTD_BUILD_DEPRECATED OFF)
set(ZSTD_LEGACY_SUPPORT OFF)
set(ZSTD_MULTITHREAD_SUPPORT OFF)
FetchContent_Declare(zstd
	GIT_REPOSITORY https://github.com/facebook/zstd.git
	GIT_TAG 916e8e70b33317d469a41ee837e47317807815c8 # v1.6.0
	GIT_SHALLOW FALSE
	SOURCE_SUBDIR build/cmake
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(zstd)
# Wrapper target: the public headers live in <repo>/lib, not next to the
# generated zstd.h.
add_library(zstd_static INTERFACE)
target_include_directories(zstd_static SYSTEM INTERFACE ${zstd_SOURCE_DIR}/lib)
target_link_libraries(zstd_static INTERFACE libzstd_static)

# ---- Dear ImGui (docking; our own CMake, section 2.3.3) -------------------------
FetchContent_Declare(imgui
	GIT_REPOSITORY https://github.com/ocornut/imgui.git
	GIT_TAG 144727fad6ded3055d388dadc4072c9c25ee1891 # v1.93.1-docking
	GIT_SHALLOW FALSE
	SOURCE_SUBDIR _no_cmake
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(imgui)
add_subdirectory(ThirdParty/imgui-cmake)

# ---- ImGuizmo (our own CMake, section 2.3.3) ------------------------------------
FetchContent_Declare(imguizmo
	GIT_REPOSITORY https://github.com/CedricGuillemet/ImGuizmo.git
	GIT_TAG 5b473bc30438dc128520b90b688745bca85c4a91 # HEAD of master
	GIT_SHALLOW FALSE
	SOURCE_SUBDIR _no_cmake
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(imguizmo)
add_subdirectory(ThirdParty/imguizmo-cmake)

# ---- nativefiledialog-extended (editor only) -------------------------------------
set(NFD_BUILD_TESTS OFF)
set(NFD_INSTALL OFF)
# Linux: xdg-desktop-portal via D-Bus, so no GTK dependency.
set(NFD_PORTAL ON)
FetchContent_Declare(nfd
	GIT_REPOSITORY https://github.com/btzy/nativefiledialog-extended.git
	GIT_TAG 65b2f070a0fcfee0d453a64e770a217ab0b6ff4f # v1.4.1
	GIT_SHALLOW FALSE
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(nfd)

# ---- cpp-httplib (localhost HTTP for the agent RPC) ------------------------------
set(HTTPLIB_USE_OPENSSL_IF_AVAILABLE OFF)
set(HTTPLIB_USE_ZLIB_IF_AVAILABLE OFF)
set(HTTPLIB_USE_BROTLI_IF_AVAILABLE OFF)
set(HTTPLIB_REQUIRE_OPENSSL OFF)
set(HTTPLIB_COMPILE OFF)
set(HTTPLIB_INSTALL OFF)
set(HTTPLIB_TEST OFF)
FetchContent_Declare(cpp-httplib
	GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
	GIT_TAG 1f59c57662156cc07bd7638b68534d90b430dff1 # v0.70.0
	GIT_SHALLOW FALSE
	SYSTEM
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(cpp-httplib)

# ---- Tracy (only with BS_ENABLE_PROFILING) ----------------------------------------
if(BS_ENABLE_PROFILING)
	set(TRACY_ENABLE ON)
	set(TRACY_ON_DEMAND ON)
	set(TRACY_ONLY_LOCALHOST ON)
	set(TRACY_NO_BROADCAST ON)
	set(TRACY_STATIC ON)
	FetchContent_Declare(tracy
		GIT_REPOSITORY https://github.com/wolfpld/tracy.git
		GIT_TAG f2a4f2529e7e71844c9e434b877770a21ecf7587 # v0.15.0
		GIT_SHALLOW FALSE
		SYSTEM
		EXCLUDE_FROM_ALL)
	FetchContent_MakeAvailable(tracy)
endif()

# ---- Vendored single-file libraries (section 2.3.2) ------------------------------
# Each is compiled exactly once in an implementation file we own, into a small
# static library; no first-party file defines *_IMPLEMENTATION. Their warnings
# are suppressed.

# stb: image, image-write, truetype, image-resize2 and vorbis (vorbis is
# compiled inside miniaudio's implementation TU, section 2.3.3).
add_library(stb STATIC
	ThirdParty/stb/stb_impl.c)
target_include_directories(stb SYSTEM PUBLIC ThirdParty/stb)
target_compile_definitions(stb PUBLIC
	STBI_NO_GIF
	STBI_NO_PIC
	STBI_NO_PNM
	STBI_NO_PSD)
target_compile_options(stb PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-w> $<$<CXX_COMPILER_ID:MSVC>:/w>)

# miniaudio, with Ogg Vorbis through stb_vorbis (section 2.3.3).
add_library(miniaudio STATIC
	ThirdParty/miniaudio/miniaudio_impl.c)
target_include_directories(miniaudio SYSTEM PUBLIC ThirdParty/miniaudio)
target_compile_definitions(miniaudio PUBLIC
	MA_NO_ENCODING
	MA_NO_GENERATION)
target_compile_options(miniaudio PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-w> $<$<CXX_COMPILER_ID:MSVC>:/w>)
if(UNIX AND NOT APPLE)
	target_link_libraries(miniaudio PUBLIC ${CMAKE_DL_LIBS} Threads::Threads m)
elseif(APPLE)
	target_link_libraries(miniaudio PUBLIC
		"-framework CoreFoundation"
		"-framework CoreAudio"
		"-framework AudioToolbox")
endif()

# cgltf (editor only: glTF import; primitive meshes are generated in code).
add_library(cgltf_impl STATIC
	ThirdParty/cgltf/cgltf_impl.c)
target_include_directories(cgltf_impl SYSTEM PUBLIC ThirdParty/cgltf)
target_compile_options(cgltf_impl PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-w> $<$<CXX_COMPILER_ID:MSVC>:/w>)

# MikkTSpace (editor only: tangent generation at import).
add_library(mikktspace STATIC
	ThirdParty/mikktspace/mikktspace.c)
target_include_directories(mikktspace SYSTEM PUBLIC ThirdParty/mikktspace)
target_compile_options(mikktspace PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-w> $<$<CXX_COMPILER_ID:MSVC>:/w>)

# tinyexr (editor only: EXR loading; uses stb's zlib instead of miniz).
add_library(tinyexr_impl STATIC
	ThirdParty/tinyexr/tinyexr_impl.cpp)
target_include_directories(tinyexr_impl SYSTEM PUBLIC ThirdParty/tinyexr)
target_link_libraries(tinyexr_impl PRIVATE stb)
target_compile_options(tinyexr_impl PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-w> $<$<CXX_COMPILER_ID:MSVC>:/w>)

# xxHash: header-only, inlined into every user (XXH3, no separate TU).
# The vendored header is C-style code, so it is a SYSTEM include: like the -w
# given to the other vendored implementation TUs (02 section 2.3.2), the
# compiler suppresses diagnostics from it instead of the vendored file being
# edited.
add_library(xxhash INTERFACE)
target_include_directories(xxhash SYSTEM INTERFACE ThirdParty/xxhash)
target_compile_definitions(xxhash INTERFACE XXH_INLINE_ALL)

# doctest: header-only. One test TU per test executable defines
# DOCTEST_CONFIG_IMPLEMENT and supplies main() (section 2.3.2).
add_library(doctest INTERFACE)
target_include_directories(doctest SYSTEM INTERFACE ThirdParty/doctest)
# doctest stringifies a failed assertion through operator<<, and unless this
# is defined it only *forward-declares* std::ostream (it does so itself on
# libc++, which is why only MSVC noticed). A type whose operator<< is defined
# in a standard header - std::bitset, std::string_view - then needs the
# complete std::ostream and the translation unit fails to compile.
target_compile_definitions(doctest INTERFACE DOCTEST_CONFIG_USE_STD_HEADERS=1)