// Vulkan physical-device listing implementation,
// docs/design/13-Testing.md section 13.1.2.

#include "Common/GpuListing.h"

// Dynamic dispatch, matching GraphicsDevice.cpp (06 section 6.2.2); the
// storage itself lives in that translation unit, which the tests link.
#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#include <vulkan/vulkan.hpp>

#include <cstring>

namespace Basalt::Testing
{
	namespace
	{
		const char* PhysicalDeviceTypeName(vk::PhysicalDeviceType type)
		{
			switch (type)
			{
				case vk::PhysicalDeviceType::eDiscreteGpu:
					return "Discrete GPU";
				case vk::PhysicalDeviceType::eIntegratedGpu:
					return "Integrated GPU";
				case vk::PhysicalDeviceType::eCpu:
					return "CPU";
				case vk::PhysicalDeviceType::eVirtualGpu:
					return "Virtual GPU";
				default:
					return "Other";
			}
		}
	} // namespace

	std::vector<std::string> ListPhysicalDeviceLines()
	{
		VULKAN_HPP_DEFAULT_DISPATCHER.init();

		// The instance mirrors 06 section 6.2.3 so a macOS loader enumerates
		// MoltenVK devices.
		std::vector<const char*> extensions;
		vk::InstanceCreateFlags instanceFlags{};
		for (const vk::ExtensionProperties& property : vk::enumerateInstanceExtensionProperties())
		{
			if (std::strcmp(property.extensionName, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0)
			{
				extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
				instanceFlags |= vk::InstanceCreateFlagBits::eEnumeratePortabilityKHR;
				break;
			}
		}

		vk::ApplicationInfo applicationInfo{};
		applicationInfo.setPApplicationName("BasaltTests");
		applicationInfo.setApplicationVersion(1);
		applicationInfo.setApiVersion(VK_API_VERSION_1_0);
		vk::InstanceCreateInfo instanceCreateInfo{};
		instanceCreateInfo.setPApplicationInfo(&applicationInfo);
		instanceCreateInfo.setFlags(instanceFlags);
		if (!extensions.empty())
		{
			instanceCreateInfo.setPEnabledExtensionNames(extensions);
			instanceCreateInfo.setEnabledExtensionCount(static_cast<uint32_t>(extensions.size()));
		}

		vk::Instance instance;
		if (vk::createInstance(&instanceCreateInfo, nullptr, &instance) != vk::Result::eSuccess) return {};
		VULKAN_HPP_DEFAULT_DISPATCHER.init(instance);

		uint32_t deviceCount = 0;
		if (instance.enumeratePhysicalDevices(&deviceCount, nullptr) != vk::Result::eSuccess || deviceCount == 0) return {};
		std::vector<vk::PhysicalDevice> devices(deviceCount);
		if (instance.enumeratePhysicalDevices(&deviceCount, devices.data()) != vk::Result::eSuccess) return {};

		std::vector<std::string> lines;
		lines.reserve(deviceCount);
		for (uint32_t index = 0; index < deviceCount; ++index)
		{
			const vk::PhysicalDeviceProperties properties = devices[index].getProperties();
			lines.push_back(
				std::to_string(index) + ": " + properties.deviceName.data() + " (" + PhysicalDeviceTypeName(properties.deviceType) + ")");
		}
		return lines;
	}
}
