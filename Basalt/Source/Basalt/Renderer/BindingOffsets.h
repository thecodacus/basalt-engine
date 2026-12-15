// The Vulkan binding shifts shared by the shader build and the runtime,
// docs/design/02-RepoAndBuild.md section 2.2.7 and 06-Renderer.md section
// 6.3.1. cmake/Shaders.cmake sets the four values and passes them to Basalt
// as compile definitions of the same name; the static_asserts below prove
// they equal NVRHI's VulkanBindingOffsets defaults, which is what
// GraphicsDevice's binding layouts use. The two sides cannot drift.

#pragma once

#include <nvrhi/nvrhi.h>

namespace Basalt
{
	inline constexpr nvrhi::VulkanBindingOffsets kVulkanBindingOffsets{};

	static_assert(kVulkanBindingOffsets.shaderResource == BS_VK_BINDING_SHIFT_T,
		"BS_VK_BINDING_SHIFT_T must equal nvrhi::VulkanBindingOffsets::shaderResource");
	static_assert(
		kVulkanBindingOffsets.sampler == BS_VK_BINDING_SHIFT_S, "BS_VK_BINDING_SHIFT_S must equal nvrhi::VulkanBindingOffsets::sampler");
	static_assert(kVulkanBindingOffsets.constantBuffer == BS_VK_BINDING_SHIFT_B,
		"BS_VK_BINDING_SHIFT_B must equal nvrhi::VulkanBindingOffsets::constantBuffer");
	static_assert(kVulkanBindingOffsets.unorderedAccess == BS_VK_BINDING_SHIFT_U,
		"BS_VK_BINDING_SHIFT_U must equal nvrhi::VulkanBindingOffsets::unorderedAccess");
}
