# Shader compilation with ShaderMake, docs/design/02-RepoAndBuild.md section
# 2.2.7. ShaderMake itself is fetched by cmake/Dependencies.cmake (host tool,
# built once in Release); this file defines the two shader targets and the
# binding-shift variables shared with Basalt's compile definitions.

# Binding shifts: NVRHI's VulkanBindingOffsets defaults (06-Renderer.md
# section 6.3.1). Basalt mirrors them through the same-named compile
# definitions and Renderer/BindingOffsets.h static_asserts them.
set(BS_VK_BINDING_SHIFT_T 0)
set(BS_VK_BINDING_SHIFT_S 128)
set(BS_VK_BINDING_SHIFT_B 256)
set(BS_VK_BINDING_SHIFT_U 384)

if(NOT SHADERMAKE_DXC_VK_PATH)
	message(FATAL_ERROR "DXC not found: install Vulkan SDK 1.4.363.1 and set VULKAN_SDK")
endif()

# bs_shadermake_add_target(<target> <config> <out> INCLUDES <dirs...> SOURCES <files...>)
#
# A custom target that runs ShaderMake over <config> into <out>. SOURCES are
# listed explicitly (no file(GLOB), 02-RepoAndBuild.md section 2.1) as CMake
# dependencies: every source and shared .hlsli must appear, so ninja re-runs
# ShaderMake when any of them changes. ShaderMake itself (pinned d7550f0)
# records only the top-level source file in each permutation's .deps file for
# DXC - compiler-reported dependencies exist for Slang and Metal only - so a
# .hlsli change alone would never recompile the permutations that include it.
# Before ShaderMake runs, cmake/invalidate_shader_deps.cmake hashes the inputs
# and deletes those .deps files when they changed, which forces one full
# recompile; top-level source edits stay per-permutation incremental
# (16-ImplementationPlan.md M2.4).
function(bs_shadermake_add_target TARGET CONFIG_FILE OUTPUT_DIR)
	cmake_parse_arguments(SHADERS "" "" "INCLUDES;SOURCES" ${ARGN})

	# Each extra include directory becomes its own --include argument; a bare
	# path would be an unexpected positional argument to ShaderMake.
	foreach(include_dir IN LISTS SHADERS_INCLUDES)
		list(APPEND EXTRA_INCLUDE_ARGS "--include" "${include_dir}")
	endforeach()

	set(OPTIMIZATION 3)
	set(PDB_ARGS "")
	if(CMAKE_BUILD_TYPE STREQUAL "Debug")
		set(OPTIMIZATION 0)
		set(PDB_ARGS --embedPDB)
	endif()

	# The input list and its hash live next to the build tree, not in
	# ${OUTPUT_DIR}: ShaderMake owns that folder, and the runtime-file copy
	# stages it next to the executables.
	set(INPUTS_FILE "${CMAKE_BINARY_DIR}/shader-inputs-${TARGET}.txt")
	set(INPUTS_HASH "${CMAKE_BINARY_DIR}/shader-inputs-${TARGET}.md5")
	string(REPLACE ";" "\n" INPUTS_TEXT "${SHADERS_SOURCES}")
	file(WRITE "${INPUTS_FILE}" "${INPUTS_TEXT}")

	set(STAMP "${OUTPUT_DIR}/.shaders-stamp")
	# Publish the stamp path for the runtime-file copies (bs_copy_runtime_files
	# and bs_copy_editor_files in Basalt/CMakeLists.txt), which depend on it as
	# a real file. A dependency on the shader *target* alone is order-only in
	# Ninja (the target is phony), so a shader-only change - a new or updated
	# blob without any C++ recompile - would never refresh the staged copy in
	# bin/Shaders/. Shaders.cmake is included before every add_subdirectory,
	# so the variable reaches all of them.
	set(BS_SHADER_STAMP_${TARGET} "${STAMP}" PARENT_SCOPE)
	add_custom_command(
		OUTPUT "${STAMP}"
		COMMAND "${CMAKE_COMMAND}"
			"-DOUTPUT_DIR=${OUTPUT_DIR}"
			"-DINPUT_FILE=${INPUTS_FILE}"
			"-DHASH_FILE=${INPUTS_HASH}"
			"-P" "${CMAKE_SOURCE_DIR}/cmake/invalidate_shader_deps.cmake"
		COMMAND "${SHADERMAKE_PATH}"
			--config "${CONFIG_FILE}"
			--out "${OUTPUT_DIR}"
			--platform SPIRV
			--binaryBlob
			--compiler "${SHADERMAKE_DXC_VK_PATH}"
			--vulkanVersion 1.3
			--vulkanMemoryLayout dx
			--tRegShift "${BS_VK_BINDING_SHIFT_T}"
			--sRegShift "${BS_VK_BINDING_SHIFT_S}"
			--bRegShift "${BS_VK_BINDING_SHIFT_B}"
			--uRegShift "${BS_VK_BINDING_SHIFT_U}"
			--shaderModel 6_0
			--WX
			# ShaderMake maps --matrixRowMajor to DXC -Zpr ("pack matrices in
			# row-major order"). Verified with standalone dxc: for the engine's
			# shader syntax it changes neither the emitted instructions nor the
			# ColMajor decorations - the glm-compatible column-major layout comes
			# from --vulkanMemoryLayout dx (-fvk-use-dx-layout). What does matter
			# is the multiplication order: shaders write mul(vector, matrix),
			# which compiles to OpMatrixTimesVector and computes matrix * vector
			# on the glm-uploaded bytes; mul(matrix, vector) compiles to
			# OpVectorTimesMatrix and reads every matrix transposed
			# (06-Renderer.md section 6.3.1).
			--matrixRowMajor
			${EXTRA_INCLUDE_ARGS}
			--include "${CMAKE_SOURCE_DIR}/Basalt/Shaders"
			--optimization "${OPTIMIZATION}"
			${PDB_ARGS}
		COMMAND "${CMAKE_COMMAND}" -E make_directory "${OUTPUT_DIR}"
		COMMAND "${CMAKE_COMMAND}" -E touch "${STAMP}"
		DEPENDS "${CONFIG_FILE}" ${SHADERS_SOURCES}
		WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
		VERBATIM)
	add_custom_target("${TARGET}" DEPENDS "${STAMP}")
	add_dependencies("${TARGET}" ShaderMake)
	set_target_properties("${TARGET}" PROPERTIES FOLDER "Shaders")
endfunction()

bs_shadermake_add_target(BasaltShaders
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Shaders.cfg"
	"${CMAKE_BINARY_DIR}/Shaders"
	SOURCES
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/Bindings.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/Bloom.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/ColorSpace.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/DebugView.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/Fullscreen.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/Fullscreen.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/GTAO.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/Math.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/Octahedral.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/Permutations.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/PostBindings.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/SH.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/ShaderInterop.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/ShadowLookup.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/Tonemap.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Bloom.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/ClusterBuild.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/DebugLines.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/DepthPrepass.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Exposure.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/ForwardLit.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Fxaa.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/GTAO.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/GTAOResolve.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/IBL/BrdfLut.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/IBL/CubeDownsample.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/IBL/EquirectToCube.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/IBL/PrefilterSpecular.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/IBL/ShProject.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/LightCulling.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Overlay.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/OrientationTest.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Present.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Shadow.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/ShaderInteropTest.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Skybox.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Tonemap.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Wireframe.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/WorldText.hlsl")

if(BS_BUILD_EDITOR)
	# The editor shaders #include the engine's Common/Bindings.hlsli and
	# Common/Permutations.hlsli, so those belong in the dependency list too.
	bs_shadermake_add_target(EditorShaders
		"${CMAKE_SOURCE_DIR}/Editor/Shaders/Shaders.cfg"
		"${CMAKE_BINARY_DIR}/EditorShaders"
		INCLUDES "${CMAKE_SOURCE_DIR}/Editor/Shaders"
		SOURCES
		"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/Bindings.hlsli"
		"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/Permutations.hlsli"
		"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/DebugView.hlsli"
		"${CMAKE_SOURCE_DIR}/Editor/Shaders/EntityId.hlsl"
		"${CMAKE_SOURCE_DIR}/Editor/Shaders/Grid.hlsl"
		"${CMAKE_SOURCE_DIR}/Editor/Shaders/Icons.hlsl"
		"${CMAKE_SOURCE_DIR}/Editor/Shaders/ImGui.hlsl"
		"${CMAKE_SOURCE_DIR}/Editor/Shaders/Outline.hlsl")
endif()
