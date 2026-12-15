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
# A custom target that runs ShaderMake over <config> into <out>. ShaderMake
# tracks every include per permutation, so changing one shader rebuilds only
# that shader (16-ImplementationPlan.md M2.4). SOURCES are listed explicitly
# (no file(GLOB), 02-RepoAndBuild.md section 2.1) purely as CMake dependencies
# so a new file re-runs ShaderMake.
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

	set(STAMP "${OUTPUT_DIR}/.shaders-stamp")
	add_custom_command(
		OUTPUT "${STAMP}"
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
			# ShaderMake maps --matrixRowMajor to DXC -Zpr, which is what makes
			# DXC emit column-major (glm-compatible) matrix layout in SPIR-V:
			# without it DXC decorates every float4x4 RowMajor and the GPU reads
			# CPU-uploaded glm matrices transposed (06-Renderer.md section 6.3.1).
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
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/Fullscreen.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/Fullscreen.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/Math.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/Permutations.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Common/ShaderInterop.hlsli"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Bloom.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/ClusterBuild.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/DebugLines.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/DepthPrepass.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Exposure.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/ForwardLit.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Fxaa.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/GTAO.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/IBL/BrdfLut.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/IBL/CubeDownsample.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/IBL/EquirectToCube.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/IBL/PrefilterSpecular.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/IBL/ShProject.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/LightCulling.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Overlay.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Present.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Shadow.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/ShaderInteropTest.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Skybox.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Tonemap.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/Wireframe.hlsl"
	"${CMAKE_SOURCE_DIR}/Basalt/Shaders/WorldText.hlsl")

if(BS_BUILD_EDITOR)
	bs_shadermake_add_target(EditorShaders
		"${CMAKE_SOURCE_DIR}/Editor/Shaders/Shaders.cfg"
		"${CMAKE_BINARY_DIR}/EditorShaders"
		INCLUDES "${CMAKE_SOURCE_DIR}/Editor/Shaders"
		SOURCES
		"${CMAKE_SOURCE_DIR}/Editor/Shaders/EntityId.hlsl"
		"${CMAKE_SOURCE_DIR}/Editor/Shaders/Grid.hlsl"
		"${CMAKE_SOURCE_DIR}/Editor/Shaders/Icons.hlsl"
		"${CMAKE_SOURCE_DIR}/Editor/Shaders/ImGui.hlsl"
		"${CMAKE_SOURCE_DIR}/Editor/Shaders/Outline.hlsl")
endif()