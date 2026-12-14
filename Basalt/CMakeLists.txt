# Basalt core library, docs/design/02-RepoAndBuild.md section 2.2.6.
# The source list is explicit and grows per milestone; file(GLOB) is forbidden.

# Core/Version.h is generated from Version.h.in by project(VERSION ...) and
# the short git SHA (03 section 3.1.1); the generated headers land in
# <build>/generated and are on the PUBLIC include path.
execute_process(
	COMMAND git rev-parse --short HEAD
	WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
	OUTPUT_VARIABLE BS_GIT_COMMIT
	OUTPUT_STRIP_TRAILING_WHITESPACE
	ERROR_QUIET)
if(NOT BS_GIT_COMMIT)
	set(BS_GIT_COMMIT "unknown")
endif()
configure_file(Source/Basalt/Core/Version.h.in "${CMAKE_BINARY_DIR}/generated/Basalt/Core/Version.h" @ONLY)

add_library(Basalt STATIC
	Source/Basalt/Core/Application.cpp
	Source/Basalt/Core/Assert.cpp
	Source/Basalt/Core/Clock.cpp
	Source/Basalt/Core/CommandLine.cpp
	Source/Basalt/Core/Input.cpp
	Source/Basalt/Core/KeyCodes.cpp
	Source/Basalt/Core/LinearAllocator.cpp
	Source/Basalt/Core/Log.cpp
	Source/Basalt/Core/ThreadPool.cpp
	Source/Basalt/Core/Time.cpp
	Source/Basalt/Core/UUID.cpp
	Source/Basalt/Core/Window.cpp
	Source/Basalt/FileSystem/FileSystem.cpp
	Source/Basalt/FileSystem/PakArchive.cpp
	Source/Basalt/FileSystem/PakWriter.cpp
	Source/Basalt/FileSystem/VirtualFileSystem.cpp
	Source/Basalt/Platform/CrashHandler.cpp
	Source/Basalt/Platform/FileWatcher.cpp
	Source/Basalt/Platform/GlfwWindow.cpp
	Source/Basalt/Platform/HeadlessWindow.cpp
	Source/Basalt/Platform/PlatformUtils.cpp
	Source/Basalt/Reflection/ComponentRegistry.cpp
	Source/Basalt/Reflection/FieldDescriptor.cpp
	Source/Basalt/Renderer/GraphicsDevice.cpp
	Source/Basalt/Serialization/JsonMigrations.cpp
	Source/Basalt/Serialization/JsonUtils.cpp)

bs_set_compiler_options(Basalt)

target_include_directories(Basalt PUBLIC Source "${CMAKE_BINARY_DIR}/generated")

# PUBLIC when a Basalt public header includes the library (section 2.2.6).
target_link_libraries(Basalt PUBLIC
	glm::glm
	EnTT::EnTT
	spdlog::spdlog
	nlohmann_json::nlohmann_json
	# nvrhi_vk (the Vulkan backend) references symbols in the common nvrhi lib,
	# and NVRHI's static targets declare no inter-target dependency, so the
	# backend must be listed first or the linker cannot resolve them back into
	# the common library.
	nvrhi_vk
	nvrhi
	Vulkan::Headers)

# Everything else is PRIVATE: hidden behind Scope<Impl> members or forward
# declarations, so Editor and Runtime do not inherit their compile cost.
# GLFW headers are never pulled into Basalt's own headers (GlfwWindow.h
# forward-declares GLFWwindow), so the compile-time include guard is on.
target_compile_definitions(Basalt PRIVATE GLFW_INCLUDE_NONE)

target_link_libraries(Basalt PRIVATE
	glfw
	Vulkan::Vulkan
	Jolt
	lua_static
	sol2
	miniaudio
	zstd_static
	stb
	xxhash
	ShaderMakeBlob)

if(BS_ENABLE_PROFILING)
	target_link_libraries(Basalt PRIVATE Tracy::TracyClient)
endif()

if(WIN32)
	# Delay-loading the Vulkan loader means a machine without it gets the
	# engine's own "Vulkan is not installed" message box instead of a Windows
	# "DLL not found" dialog before main(). It is an INTERFACE link option so
	# it propagates from the static library to every executable.
	target_link_libraries(Basalt PRIVATE delayimp dbghelp)
	target_link_options(Basalt INTERFACE "/DELAYLOAD:vulkan-1.dll")
endif()

# The shader blob library is produced by the EngineShaders target
# (cmake/Shaders.cmake, added in M2.4); add_dependencies(Engine EngineShaders)
# comes with it.