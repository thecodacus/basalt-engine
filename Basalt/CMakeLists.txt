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
	Source/Basalt/Asset/AssetManagerBase.cpp
	Source/Basalt/Asset/AssetTypes.cpp
	Source/Basalt/Asset/BuiltinAssets.cpp
	Source/Basalt/Asset/FontBaker.cpp
	Source/Basalt/Asset/BuiltinMeshes.cpp
	Source/Basalt/Asset/AssetSerializer.cpp
	Source/Basalt/Asset/EnvironmentMapBlob.cpp
	Source/Basalt/Asset/RuntimeAssetManager.cpp
	Source/Basalt/Audio/AudioProbe.cpp
	Source/Basalt/Audio/EngineAudioVfs.cpp
	Source/Basalt/Audio/AudioEngine.cpp
	Source/Basalt/Audio/AudioSourceInstance.cpp
	Source/Basalt/Physics/ColliderOutlines.cpp
	Source/Basalt/Physics/PhysicsSettingsJson.cpp
	Source/Basalt/Physics/PhysicsShapes.cpp
	Source/Basalt/Physics/PhysicsSystem.cpp
	Source/Basalt/Core/Application.cpp
	Source/Basalt/Core/Assert.cpp
	Source/Basalt/Core/Clock.cpp
	Source/Basalt/Core/CommandLine.cpp
	Source/Basalt/Core/Input.cpp
	Source/Basalt/Core/KeyCodes.cpp
	Source/Basalt/Core/LinearAllocator.cpp
	Source/Basalt/Core/Log.cpp
	Source/Basalt/Core/Math.cpp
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
	Source/Basalt/Platform/NativeDialog.cpp
	Source/Basalt/Project/GameManifest.cpp
	Source/Basalt/Project/InputActions.cpp
	Source/Basalt/Reflection/ComponentRegistry.cpp
	Source/Basalt/Reflection/FieldDescriptor.cpp
	Source/Basalt/Renderer/Cascades.cpp
	Source/Basalt/Renderer/DebugRenderer.cpp
	Source/Basalt/Renderer/PointShadows.cpp
	Source/Basalt/Renderer/SpotShadows.cpp
	Source/Basalt/Renderer/CubeReadback.cpp
	Source/Basalt/Renderer/FrustumCuller.cpp
	Source/Basalt/Renderer/FrameResources.cpp
	Source/Basalt/Renderer/OverlayRenderer.cpp
	Source/Basalt/Renderer/WorldTextRenderer.cpp
	Source/Basalt/Renderer/TextLayout.cpp
	Source/Basalt/Renderer/GraphicsDevice.cpp
	Source/Basalt/Renderer/BrdfLutGenerator.cpp
	Source/Basalt/Renderer/IblGenerator.cpp
	Source/Basalt/Renderer/MaterialRenderData.cpp
	Source/Basalt/Renderer/MeshGpu.cpp
	Source/Basalt/Renderer/PipelineCache.cpp
	Source/Basalt/Renderer/Renderer.cpp
	Source/Basalt/Renderer/SceneRenderer.cpp
	Source/Basalt/Renderer/ShaderLibrary.cpp
	Source/Basalt/Renderer/TextureGpu.cpp
	Source/Basalt/Renderer/UploadContext.cpp
	Source/Basalt/Scene/ComponentRegistration.cpp
	Source/Basalt/Scene/EulerAngles.cpp
	Source/Basalt/Scene/Entity.cpp
	Source/Basalt/Scene/NameRules.cpp
	Source/Basalt/Scene/PrefabSystem.cpp
	Source/Basalt/Scene/RuntimeSession.cpp
	Source/Basalt/Scene/Scene.cpp
	Source/Basalt/Scene/SceneExtraction.cpp
	Source/Basalt/Scene/SceneSerializer.cpp
	Source/Basalt/Scene/TransformSystem.cpp
	Source/Basalt/Scripting/ScriptApiBinding.cpp
	Source/Basalt/Scripting/ScriptAssets.cpp
	Source/Basalt/Scripting/ScriptApiRegistry.cpp
	Source/Basalt/Scripting/ScriptClass.cpp
	Source/Basalt/Scripting/ScriptCoroutine.cpp
	Source/Basalt/Scripting/ScriptEngine.cpp
	Source/Basalt/Scripting/ScriptEntity.cpp
	Source/Basalt/Scripting/ScriptDebug.cpp
	Source/Basalt/Scripting/ScriptUI.cpp
	Source/Basalt/Scripting/ScriptLog.cpp
	Source/Basalt/Scripting/ScriptInput.cpp
	Source/Basalt/Scripting/ScriptMath.cpp
	Source/Basalt/Scripting/ScriptAudio.cpp
	Source/Basalt/Scripting/ScriptPhysics.cpp
	Source/Basalt/Scripting/ScriptTime.cpp
	Source/Basalt/Scripting/ScriptProperties.cpp
	Source/Basalt/Scripting/ScriptRequire.cpp
	Source/Basalt/Scripting/ScriptScene.cpp
	Source/Basalt/Scripting/ScriptScratch.cpp
	Source/Basalt/Scripting/ScriptStorage.cpp
	Source/Basalt/Scripting/ScriptTest.cpp
	Source/Basalt/Scripting/ScriptTestRunner.cpp
	Source/Basalt/Scripting/ScriptVM.cpp
	Source/Basalt/Scripting/ScriptValueTypes.cpp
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

if(APPLE)
	# The Trash call of 03 section 3.14 is Objective-C++ (14 section 14.5).
	target_sources(Basalt PRIVATE Source/Basalt/Platform/PlatformUtilsMac.mm)
target_sources(Basalt PRIVATE Source/Basalt/Platform/MacDialogs.mm)
	target_link_libraries(Basalt PRIVATE "-framework Foundation" "-framework AppKit")
endif()

if(WIN32)
	# Delay-loading the Vulkan loader means a machine without it gets the
	# engine's own "Vulkan is not installed" message box instead of a Windows
	# "DLL not found" dialog before main(). It is an INTERFACE link option so
	# it propagates from the static library to every executable.
	target_link_libraries(Basalt PRIVATE delayimp dbghelp)
	target_link_options(Basalt INTERFACE "/DELAYLOAD:vulkan-1.dll")
endif()

# Binding shifts shared with the ShaderMake flags (02-RepoAndBuild.md section
# 2.2.7, set in cmake/Shaders.cmake); Renderer/BindingOffsets.h static_asserts
# them against nvrhi::VulkanBindingOffsets so the two sides cannot drift.
target_compile_definitions(Basalt PRIVATE
	BS_VK_BINDING_SHIFT_T=${BS_VK_BINDING_SHIFT_T}
	BS_VK_BINDING_SHIFT_S=${BS_VK_BINDING_SHIFT_S}
	BS_VK_BINDING_SHIFT_B=${BS_VK_BINDING_SHIFT_B}
	BS_VK_BINDING_SHIFT_U=${BS_VK_BINDING_SHIFT_U})

# The shader blobs come from the BasaltShaders target (cmake/Shaders.cmake).
add_dependencies(Basalt BasaltShaders)

# bs_copy_runtime_files(<exe target>): the runtime file layout (02-RepoAndBuild.md
# section 2.2.6). Every executable target except basaltctl calls it. The copies
# never delete, so a file removed from the source stays until a clean build.
#
# The copy is one shared stamped custom command, not a POST_BUILD step: a
# shader-only change re-runs BasaltShaders without relinking the executable,
# and a POST_BUILD copy would then never refresh the stale blobs next to the
# tests. All callers link into ${CMAKE_RUNTIME_OUTPUT_DIRECTORY} (= bin), so
# one copy serves every executable; running it per target would race four
# copy_directory steps over the same tree.
function(bs_copy_runtime_files TARGET)
	add_dependencies(${TARGET} BasaltShaders)
	if(NOT TARGET BasaltRuntimeFiles)
		# A directory dependency does not notice a file *added* to
		# Basalt/Resources, so a new resource would never be staged next to the
		# executables. The glob is re-run at build time (CONFIGURE_DEPENDS), which
		# makes every resource file a real dependency of the copy.
		file(GLOB_RECURSE BS_BASELT_RESOURCE_FILES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/Basalt/Resources/*")
		set(STAMP "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/.runtime-files-stamp")
		add_custom_command(OUTPUT "${STAMP}"
			COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
			COMMAND "${CMAKE_COMMAND}" -E copy_directory
				"${CMAKE_SOURCE_DIR}/Basalt/Resources" "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/Resources"
			COMMAND "${CMAKE_COMMAND}" -E copy_directory
				"${CMAKE_BINARY_DIR}/Shaders" "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/Shaders"
			COMMAND "${CMAKE_COMMAND}" -E touch "${STAMP}"
			DEPENDS BasaltShaders ${BS_BASELT_RESOURCE_FILES} "${BS_SHADER_STAMP_BasaltShaders}"
			WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
			VERBATIM)
		add_custom_target(BasaltRuntimeFiles DEPENDS "${STAMP}")
	endif()
	add_dependencies(${TARGET} BasaltRuntimeFiles)
endfunction()

# bs_copy_editor_files(<exe target>): the editor shader set, next to
# BasaltEditor and BasaltEditorTests only (02-RepoAndBuild.md section 2.2.7).
# One shared stamped command, serialized after the runtime copy: both write
# into the same Shaders tree.
function(bs_copy_editor_files TARGET)
	if(NOT TARGET EditorShaders)
		return()
	endif()
	add_dependencies(${TARGET} EditorShaders)
	if(NOT TARGET BasaltEditorFiles)
		# The editor's own resources -- the icon textures of 06-Renderer.md section
		# 6.12.4 -- go under Resources/Editor, beside the engine's Resources/. As with
		# Basalt/Resources the glob is re-run at build time, so a file added there is a
		# dependency of the copy.
		file(GLOB_RECURSE BS_EDITOR_RESOURCE_FILES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/Editor/Resources/*")
		# Section 11.4.1's engine.docs serves the agent guide from beside the editor, so
		# the hand-written Docs/AgentGuide.md is staged with the editor's resources
		# rather than copied into a second place in the source tree. Docs/ stays the one
		# copy that is edited.
		set(BS_AGENT_GUIDE "${CMAKE_SOURCE_DIR}/Docs/AgentGuide.md")
		set(BS_STAGED_AGENT_GUIDE "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/Resources/Editor/Docs/AgentGuide.md")
		set(STAMP "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/.editor-files-stamp")
		add_custom_command(OUTPUT "${STAMP}"
			COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/Shaders/Editor"
			COMMAND "${CMAKE_COMMAND}" -E copy_directory
				"${CMAKE_BINARY_DIR}/EditorShaders" "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/Shaders/Editor"
			COMMAND "${CMAKE_COMMAND}" -E copy_directory
				"${CMAKE_SOURCE_DIR}/Editor/Resources" "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/Resources/Editor"
			COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/Resources/Editor/Docs"
			COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${BS_AGENT_GUIDE}" "${BS_STAGED_AGENT_GUIDE}"
			COMMAND "${CMAKE_COMMAND}" -E touch "${STAMP}"
			DEPENDS EditorShaders BasaltRuntimeFiles "${BS_SHADER_STAMP_EditorShaders}" ${BS_EDITOR_RESOURCE_FILES} "${BS_AGENT_GUIDE}"
			WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
			VERBATIM)
		add_custom_target(BasaltEditorFiles DEPENDS "${STAMP}")
	endif()
	add_dependencies(${TARGET} BasaltEditorFiles)
endfunction()