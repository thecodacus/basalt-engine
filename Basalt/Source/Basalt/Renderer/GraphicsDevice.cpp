// GraphicsDevice, docs/design/06-Renderer.md section 6.2.
//
// This is the single translation unit that owns the vulkan.hpp dynamic
// dispatcher storage (06 section 6.2.2). It also owns the VkInstance, the
// logical VkDevice, the debug messenger and the headless backbuffer; NVRHI
// borrows them and never destroys them (06 section 6.1.7).
//
// The Vulkan-HPP and NVRHI types stay behind this pimpl so GraphicsDevice.h
// exposes only nvrhi's API-agnostic types.

#include "Basalt/Renderer/GraphicsDevice.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Core/Version.h"
#include "Basalt/Core/Window.h"

// The dynamic dispatcher must be selected before vulkan.hpp is included, and
// exactly one translation unit defines the storage (06 section 6.2.2). The
// storage macro is a statement, not a #define.
#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1

#include <GLFW/glfw3.h>
#include <nvrhi/nvrhi.h>
#include <nvrhi/validation.h>
#include <nvrhi/vulkan.h>
#include <vulkan/vulkan.hpp>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

#include <array>
#include <cstring>
#include <string>
#include <vector>

namespace Basalt
{
	namespace
	{
		// NVRHI message callback. Stateless: it only forwards to the log, so it
		// can outlive the NVRHI device that holds a pointer to it (06 6.2.5).
		struct NvrhiMessageCallback : nvrhi::IMessageCallback
		{
			void message(nvrhi::MessageSeverity severity, const char* messageText) override
			{
				switch (severity)
				{
					case nvrhi::MessageSeverity::Info:
						BS_CORE_INFO_TAG("Renderer", "{}", messageText);
						break;
					case nvrhi::MessageSeverity::Warning:
						BS_CORE_WARN_TAG("Renderer", "{}", messageText);
						break;
					case nvrhi::MessageSeverity::Error:
						BS_CORE_ERROR_TAG("Renderer", "{}", messageText);
						break;
					case nvrhi::MessageSeverity::Fatal:
						BS_CORE_CRITICAL_TAG("Renderer", "{}", messageText);
						break;
				}
			}
		};

		// Vulkan debug messenger callback (06 section 6.2.9). Errors are logged
		// through the Error tag so the test error counter sees them; the callback
		// always returns VK_FALSE (never abort).
		vk::Bool32 VKAPI_CALL DebugUtilsCallback(vk::DebugUtilsMessageSeverityFlagBitsEXT severity, vk::DebugUtilsMessageTypeFlagsEXT,
			const vk::DebugUtilsMessengerCallbackDataEXT* data, void*)
		{
			if (severity == vk::DebugUtilsMessageSeverityFlagBitsEXT::eError)
				BS_CORE_ERROR_TAG("Vulkan", "[{}] {}", data->pMessageIdName, data->pMessage);
			else
				BS_CORE_WARN_TAG("Vulkan", "[{}] {}", data->pMessageIdName, data->pMessage);
			return VK_FALSE;
		}

		// Translates a VkResult into a Basalt Error for the given context.
		Error VkError(vk::Result result, const char* context)
		{
			return MakeError(ErrorCode::DeviceError, "{} failed: {}", context, static_cast<int>(result));
		}

		// True when `name` is among the enumerated instance extensions.
		bool HasInstanceExtension(const char* name)
		{
			uint32_t count = 0;
			vk::Result result = vk::enumerateInstanceExtensionProperties(nullptr, &count, nullptr);
			if (result != vk::Result::eSuccess) return false;
			std::vector<vk::ExtensionProperties> extensions(count);
			(void)vk::enumerateInstanceExtensionProperties(nullptr, &count, extensions.data());
			for (const vk::ExtensionProperties& extension : extensions)
			{
				if (std::strcmp(extension.extensionName.data(), name) == 0) return true;
			}
			return false;
		}

		// True when `name` is among the enumerated instance layers.
		bool HasInstanceLayer(const char* name)
		{
			uint32_t count = 0;
			vk::Result result = vk::enumerateInstanceLayerProperties(&count, nullptr);
			if (result != vk::Result::eSuccess) return false;
			std::vector<vk::LayerProperties> layers(count);
			(void)vk::enumerateInstanceLayerProperties(&count, layers.data());
			for (const vk::LayerProperties& layer : layers)
			{
				if (std::strcmp(layer.layerName.data(), name) == 0) return true;
			}
			return false;
		}

		// The device-local memory of `physicalDevice`, in bytes (06 6.2.1).
		uint64_t DeviceLocalMemoryBytes(vk::PhysicalDevice physicalDevice)
		{
			vk::PhysicalDeviceMemoryProperties memory;
			physicalDevice.getMemoryProperties(&memory);
			uint64_t bytes = 0;
			for (uint32_t i = 0; i < memory.memoryHeapCount; ++i)
			{
				if ((memory.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal) != vk::MemoryHeapFlags{})
					bytes += memory.memoryHeaps[i].size;
			}
			return bytes;
		}

		// The suitability score of `physicalDevice` (06 section 6.2.4): discrete
		// devices win, then integrated, then virtual; CPU (and any unknown type)
		// ranks lowest. Device-local memory breaks ties.
		uint64_t DeviceScore(const vk::PhysicalDevice& physicalDevice, const vk::PhysicalDeviceProperties& properties)
		{
			uint64_t base = 1;
			switch (properties.deviceType)
			{
				case vk::PhysicalDeviceType::eDiscreteGpu:
					base = 1000;
					break;
				case vk::PhysicalDeviceType::eIntegratedGpu:
					base = 100;
					break;
				case vk::PhysicalDeviceType::eVirtualGpu:
					base = 50;
					break;
				default:
					break;
			}
			return base * (1ULL << 32) + (DeviceLocalMemoryBytes(physicalDevice) >> 30);
		}

		// Builds the GpuInfo for `physicalDevice` (06 section 6.2.1).
		GpuInfo BuildGpuInfo(vk::PhysicalDevice physicalDevice)
		{
			GpuInfo info;
			const vk::PhysicalDeviceProperties properties = physicalDevice.getProperties();
			info.Name = properties.deviceName.data();
			// NOTE (M2.1): NVIDIA packs the driver version into the 10.8.8.6 bits
			// of driverVersion; the per-vendor decode is deferred. Other vendors
			// report a plain major.minor.patch here.
			info.DriverVersion = fmt::format("{}.{}.{}", VK_API_VERSION_MAJOR(properties.driverVersion),
				VK_API_VERSION_MINOR(properties.driverVersion), VK_API_VERSION_PATCH(properties.driverVersion));
			info.VendorID = properties.vendorID;
			info.ApiVersion = static_cast<uint32_t>(properties.apiVersion);
			info.DeviceLocalMemoryBytes = DeviceLocalMemoryBytes(physicalDevice);
			info.IsDiscrete = properties.deviceType == vk::PhysicalDeviceType::eDiscreteGpu;
			info.SupportsWireframe = physicalDevice.getFeatures().fillModeNonSolid == VK_TRUE;
			return info;
		}

		// The first queue family that supports graphics and compute (06 6.2.5).
		// The surface-present check is deferred to M2.2 (no surface yet).
		bool FindQueueFamily(vk::PhysicalDevice physicalDevice, uint32_t& outFamily)
		{
			const std::vector<vk::QueueFamilyProperties> families = physicalDevice.getQueueFamilyProperties();
			for (uint32_t i = 0; i < static_cast<uint32_t>(families.size()); ++i)
			{
				const vk::QueueFlags required = vk::QueueFlagBits::eGraphics | vk::QueueFlagBits::eCompute | vk::QueueFlagBits::eTransfer;
				if ((families[i].queueFlags & required) == required && families[i].queueCount > 0)
				{
					outFamily = i;
					return true;
				}
			}
			return false;
		}

		// Creates the debug messenger when validation is on (06 section 6.2.9).
		Result<vk::DebugUtilsMessengerEXT> CreateDebugMessenger(vk::Instance instance)
		{
			vk::DebugUtilsMessengerCreateInfoEXT createInfo{};
			createInfo.setMessageSeverity(
				vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning | vk::DebugUtilsMessageSeverityFlagBitsEXT::eError);
			createInfo.setMessageType(vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral | vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation |
				vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance);
			createInfo.setPfnUserCallback(DebugUtilsCallback);

			vk::DebugUtilsMessengerEXT messenger;
			const vk::Result result = instance.createDebugUtilsMessengerEXT(&createInfo, nullptr, &messenger);
			if (result != vk::Result::eSuccess) return VkError(result, "vkCreateDebugUtilsMessengerEXT");
			return messenger;
		}
	} // namespace

	struct GraphicsDevice::Impl
	{
		// The window the device renders to; non-owning and must outlive the
		// device (06 section 6.2). Used to size the headless backbuffer.
		Window* WindowPtr = nullptr;

		// Kept alive for the whole device so the loader library stays loaded.
		vk::detail::DynamicLoader DynamicLoader;

		vk::Instance Instance;
		vk::DebugUtilsMessengerEXT Messenger;
		vk::PhysicalDevice PhysicalDevice;
		vk::Device VkDevice;
		vk::Queue Queue;
		uint32_t QueueFamilyIndex = 0;

		// The NVRHI message callback must outlive DeviceVk, which holds a
		// pointer to it (06 6.2.5).
		NvrhiMessageCallback MessageCallback;
		nvrhi::vulkan::DeviceHandle DeviceVk;
		nvrhi::DeviceHandle Device;

		// The extension names NVRHI is given; they must outlive the device.
		std::vector<std::string> DeviceExtensionNames;
		std::vector<const char*> DeviceExtensions;

		bool Headless = false;
		GpuInfo GpuInfoData;

		uint32_t FrameIndex = 0;
		std::array<nvrhi::EventQueryHandle, FramesInFlight> FrameFence;
		std::function<void(uint32_t)> FrameBeginCallback;

		nvrhi::TextureHandle BackbufferTexture;
		nvrhi::FramebufferHandle BackbufferFramebuffer;
		uint32_t BackbufferWidth = 0;
		uint32_t BackbufferHeight = 0;

		// (Re)creates the headless backbuffer when the window size changed
		// (06 section 6.2.8).
		void RecreateHeadlessBackbuffer()
		{
			const uint32_t width = WindowPtr->GetFramebufferWidth();
			const uint32_t height = WindowPtr->GetFramebufferHeight();
			if (width == 0 || height == 0) return;
			if (width == BackbufferWidth && height == BackbufferHeight && BackbufferTexture) return;

			BackbufferTexture = nullptr;
			BackbufferFramebuffer = nullptr;

			nvrhi::TextureDesc textureDesc;
			textureDesc.width = width;
			textureDesc.height = height;
			textureDesc.format = nvrhi::Format::RGBA8_UNORM;
			textureDesc.isShaderResource = false;
			textureDesc.isRenderTarget = true;
			textureDesc.debugName = "Headless backbuffer";
			BackbufferTexture = Device->createTexture(textureDesc);

			nvrhi::FramebufferDesc framebufferDesc;
			framebufferDesc.addColorAttachment(BackbufferTexture.Get());
			BackbufferFramebuffer = Device->createFramebuffer(framebufferDesc);

			BackbufferWidth = width;
			BackbufferHeight = height;
		}
	};

	GraphicsDevice::GraphicsDevice(Scope<Impl> impl) : m_Impl(std::move(impl))
	{
	}

	GraphicsDevice::~GraphicsDevice()
	{
		if (m_Impl)
		{
			m_Impl->Device->waitForIdle();
			m_Impl->Device->runGarbageCollection();
			// The backbuffer and the NVRHI device are released with m_Impl; the
			// VkDevice, messenger and VkInstance follow in reverse declaration
			// order (06 section 6.1.7).
		}
	}

	Result<Scope<GraphicsDevice>> GraphicsDevice::Create(Window& window, const GraphicsDeviceSpecification& specification)
	{
		Scope<Impl> impl = CreateScope<Impl>();
		Impl& d = *impl;
		// Load the global Vulkan entry points (vkCreateInstance and friends)
		// before anything else is dispatched through the default dispatcher.
		VULKAN_HPP_DEFAULT_DISPATCHER.init();
		d.WindowPtr = &window;
		d.Headless = window.IsHeadless();

		// The application info (06 section 6.2.3).
		vk::ApplicationInfo applicationInfo{};
		applicationInfo.setPApplicationName(specification.ApplicationName.c_str());
		applicationInfo.setPEngineName("Basalt");
		applicationInfo.setApiVersion(VK_API_VERSION_1_3);
		applicationInfo.setApplicationVersion(VK_MAKE_API_VERSION(0, EngineVersionMajor, EngineVersionMinor, EngineVersionPatch));

		// The instance must speak at least Vulkan 1.3 (06 section 6.2.3).
		{
			uint32_t instanceVersion = 0;
			const vk::Result result = vk::enumerateInstanceVersion(&instanceVersion);
			if (result != vk::Result::eSuccess) return VkError(result, "vkEnumerateInstanceVersion");
			if (instanceVersion < VK_MAKE_API_VERSION(0, 1, 3, 0))
				return MakeError(ErrorCode::GraphicsUnavailable, "The Vulkan loader reports API version {}.{}.{}, but 1.3 is required",
					VK_API_VERSION_MAJOR(instanceVersion), VK_API_VERSION_MINOR(instanceVersion), VK_API_VERSION_PATCH(instanceVersion));
		}

		// The instance extensions: the windowing extensions when windowed, the
		// debug extension when validation is on, and the portability extension
		// when it is advertised (06 section 6.2.3).
		std::vector<const char*> instanceExtensions;
		if (!d.Headless)
		{
			uint32_t count = 0;
			const char** required = glfwGetRequiredInstanceExtensions(&count);
			for (uint32_t i = 0; i < count; ++i)
				instanceExtensions.push_back(required[i]);
		}
		if (specification.EnableValidation && HasInstanceExtension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME))
			instanceExtensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
		if (HasInstanceExtension(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME))
			instanceExtensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);

		std::vector<const char*> instanceLayers;
		if (specification.EnableValidation)
		{
			if (HasInstanceLayer("VK_LAYER_KHRONOS_validation"))
				instanceLayers.push_back("VK_LAYER_KHRONOS_validation");
			else
				BS_CORE_WARN_TAG("Renderer",
					"Validation was requested but the Khronos validation layer is not "
					"available; continuing without it");
		}

		vk::InstanceCreateInfo instanceCreateInfo{};
		instanceCreateInfo.setPApplicationInfo(&applicationInfo);
		if (!instanceExtensions.empty())
		{
			instanceCreateInfo.setPEnabledExtensionNames(instanceExtensions);
			instanceCreateInfo.setEnabledExtensionCount(static_cast<uint32_t>(instanceExtensions.size()));
		}
		if (!instanceLayers.empty())
		{
			instanceCreateInfo.setPEnabledLayerNames(instanceLayers);
			instanceCreateInfo.setEnabledLayerCount(static_cast<uint32_t>(instanceLayers.size()));
		}

		const vk::Result instanceResult = vk::createInstance(&instanceCreateInfo, nullptr, &d.Instance);
		if (instanceResult != vk::Result::eSuccess) return VkError(instanceResult, "vkCreateInstance");
		VULKAN_HPP_DEFAULT_DISPATCHER.init(d.Instance);

		// The debug messenger (06 section 6.2.9).
		if (specification.EnableValidation)
		{
			BS_TRY_ASSIGN(d.Messenger, CreateDebugMessenger(d.Instance));
		}

		// Enumerate and choose the physical device (06 section 6.2.4).
		uint32_t deviceCount = 0;
		{
			const vk::Result result = d.Instance.enumeratePhysicalDevices(&deviceCount, nullptr);
			if (result != vk::Result::eSuccess) return VkError(result, "vkEnumeratePhysicalDevices");
		}
		if (deviceCount == 0) return MakeError(ErrorCode::GraphicsUnavailable, "No Vulkan physical device was found");

		std::vector<vk::PhysicalDevice> physicalDevices(deviceCount);
		{
			(void)d.Instance.enumeratePhysicalDevices(&deviceCount, physicalDevices.data());
		}

		vk::PhysicalDevice chosen;
		if (specification.PreferredGpuIndex >= 0)
		{
			if (static_cast<uint32_t>(specification.PreferredGpuIndex) >= physicalDevices.size())
				return MakeError(ErrorCode::GraphicsUnavailable,
					"PreferredGpuIndex {} is out of range; the device reports {} physical device(s)", specification.PreferredGpuIndex,
					deviceCount);
			chosen = physicalDevices[static_cast<uint32_t>(specification.PreferredGpuIndex)];
		}
		else
		{
			uint64_t bestScore = 0;
			bool found = false;
			for (const vk::PhysicalDevice& candidate : physicalDevices)
			{
				uint32_t family = 0;
				if (!FindQueueFamily(candidate, family)) continue;
				const vk::PhysicalDeviceProperties properties = candidate.getProperties();
				if (properties.apiVersion < VK_MAKE_API_VERSION(0, 1, 3, 0)) continue;
				const uint64_t score = DeviceScore(candidate, properties);
				if (!found || score > bestScore)
				{
					bestScore = score;
					chosen = candidate;
					found = true;
				}
			}
			if (!found)
				return MakeError(ErrorCode::GraphicsUnavailable,
					"No suitable Vulkan device: every physical device lacks a queue family with graphics and compute");
		}
		d.PhysicalDevice = chosen;
		d.GpuInfoData = BuildGpuInfo(chosen);

		BS_CORE_INFO_TAG("Renderer", "Chosen GPU '{}' (Vulkan {}.{}.{}, {} MiB device-local, {})", d.GpuInfoData.Name,
			VK_API_VERSION_MAJOR(d.GpuInfoData.ApiVersion), VK_API_VERSION_MINOR(d.GpuInfoData.ApiVersion),
			VK_API_VERSION_PATCH(d.GpuInfoData.ApiVersion), d.GpuInfoData.DeviceLocalMemoryBytes >> 20,
			d.GpuInfoData.IsDiscrete ? "discrete" : "integrated/virtual");

		// The required and optional features (06 section 6.2.5).
		const vk::PhysicalDeviceFeatures supported = chosen.getFeatures();
		vk::PhysicalDeviceFeatures enabledFeatures{};
		enabledFeatures.samplerAnisotropy = VK_TRUE;
		enabledFeatures.imageCubeArray = VK_TRUE;
		if (supported.fillModeNonSolid == VK_TRUE) enabledFeatures.fillModeNonSolid = VK_TRUE;

		const vk::StructureChain<vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceVulkan12Features, vk::PhysicalDeviceVulkan13Features>
			featureChain =
				chosen.getFeatures2<vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceVulkan12Features, vk::PhysicalDeviceVulkan13Features>();
		const vk::PhysicalDeviceVulkan12Features supported12 = featureChain.get<vk::PhysicalDeviceVulkan12Features>();
		const vk::PhysicalDeviceVulkan13Features supported13 = featureChain.get<vk::PhysicalDeviceVulkan13Features>();

		// Report every missing required feature at once as a readable list, so a
		// device that lacks several reports all of them (16-ImplementationPlan M2.1).
		// NOTE (M2.1): this path is not unit-tested; reaching it needs a physical
		// device that lacks a required feature, which no CI device provides.
		std::vector<std::string> missingFeatures;
		if (supported.samplerAnisotropy != VK_TRUE) missingFeatures.emplace_back("samplerAnisotropy");
		if (supported.imageCubeArray != VK_TRUE) missingFeatures.emplace_back("imageCubeArray");
		if (supported12.timelineSemaphore != VK_TRUE) missingFeatures.emplace_back("timelineSemaphore");
		if (supported13.dynamicRendering != VK_TRUE) missingFeatures.emplace_back("dynamicRendering");
		if (supported13.synchronization2 != VK_TRUE) missingFeatures.emplace_back("synchronization2");
		if (supported13.maintenance4 != VK_TRUE) missingFeatures.emplace_back("maintenance4");
		if (!missingFeatures.empty())
		{
			std::string list;
			for (size_t i = 0; i < missingFeatures.size(); ++i)
			{
				if (i != 0) list += ", ";
				list += missingFeatures[i];
			}
			return MakeError(ErrorCode::GraphicsUnavailable, "The chosen device lacks the required feature(s): {}", list);
		}

		vk::PhysicalDeviceVulkan12Features enabled12{};
		enabled12.timelineSemaphore = VK_TRUE;
		if (supported12.bufferDeviceAddress == VK_TRUE) enabled12.bufferDeviceAddress = VK_TRUE;

		vk::PhysicalDeviceVulkan13Features enabled13{};
		enabled13.dynamicRendering = VK_TRUE;
		enabled13.synchronization2 = VK_TRUE;
		enabled13.maintenance4 = VK_TRUE;
		enabled13.setPNext(&enabled12);

		// The device extensions (06 section 6.2.5).
		uint32_t deviceExtensionCount = 0;
		{
			const vk::Result result = chosen.enumerateDeviceExtensionProperties(nullptr, &deviceExtensionCount, nullptr);
			if (result == vk::Result::eSuccess)
			{
				std::vector<vk::ExtensionProperties> available(deviceExtensionCount);
				(void)chosen.enumerateDeviceExtensionProperties(nullptr, &deviceExtensionCount, available.data());
				auto supports = [&available](const char* name)
				{
					for (const vk::ExtensionProperties& extension : available)
					{
						if (std::strcmp(extension.extensionName.data(), name) == 0) return true;
					}
					return false;
				};
				if (!d.Headless && supports(VK_KHR_SWAPCHAIN_EXTENSION_NAME))
					d.DeviceExtensionNames.emplace_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
				if (supports("VK_KHR_portability_subset")) d.DeviceExtensionNames.emplace_back("VK_KHR_portability_subset");
			}
		}
		for (const std::string& name : d.DeviceExtensionNames)
			d.DeviceExtensions.push_back(name.c_str());

		// The logical device (06 section 6.2.5).
		if (!FindQueueFamily(chosen, d.QueueFamilyIndex))
			return MakeError(ErrorCode::GraphicsUnavailable, "The chosen device has no graphics/compute queue family");

		const float queuePriority = 1.0f;
		vk::DeviceQueueCreateInfo queueCreateInfo{};
		queueCreateInfo.setQueueFamilyIndex(d.QueueFamilyIndex);
		queueCreateInfo.setQueueCount(1);
		queueCreateInfo.setPQueuePriorities(&queuePriority);

		vk::DeviceCreateInfo deviceCreateInfo{};
		deviceCreateInfo.setPQueueCreateInfos(&queueCreateInfo);
		deviceCreateInfo.setQueueCreateInfoCount(1);
		deviceCreateInfo.setPEnabledFeatures(&enabledFeatures);
		enabled13.setPNext(&enabled12);
		deviceCreateInfo.setPNext(&enabled13);
		if (!d.DeviceExtensions.empty())
		{
			deviceCreateInfo.setPEnabledExtensionNames(d.DeviceExtensions);
			deviceCreateInfo.setEnabledExtensionCount(static_cast<uint32_t>(d.DeviceExtensions.size()));
		}

		const vk::Result deviceResult = chosen.createDevice(&deviceCreateInfo, nullptr, &d.VkDevice);
		if (deviceResult != vk::Result::eSuccess) return VkError(deviceResult, "vkCreateDevice");
		VULKAN_HPP_DEFAULT_DISPATCHER.init(d.VkDevice);
		d.Queue = d.VkDevice.getQueue(d.QueueFamilyIndex, 0);

		// The NVRHI device (06 section 6.2.5).
		nvrhi::vulkan::DeviceDesc deviceDesc;
		deviceDesc.errorCB = &d.MessageCallback;
		deviceDesc.instance = static_cast<VkInstance>(d.Instance);
		deviceDesc.physicalDevice = static_cast<VkPhysicalDevice>(d.PhysicalDevice);
		deviceDesc.device = static_cast<VkDevice>(d.VkDevice);
		deviceDesc.graphicsQueue = static_cast<VkQueue>(d.Queue);
		deviceDesc.graphicsQueueIndex = static_cast<int>(d.QueueFamilyIndex);
		deviceDesc.computeQueue = static_cast<VkQueue>(d.Queue);
		deviceDesc.computeQueueIndex = static_cast<int>(d.QueueFamilyIndex);
		deviceDesc.transferQueue = static_cast<VkQueue>(d.Queue);
		deviceDesc.transferQueueIndex = static_cast<int>(d.QueueFamilyIndex);
		if (!d.DeviceExtensions.empty())
		{
			deviceDesc.deviceExtensions = d.DeviceExtensions.data();
			deviceDesc.numDeviceExtensions = d.DeviceExtensions.size();
		}
		d.DeviceVk = nvrhi::vulkan::createDevice(deviceDesc);
		if (!d.DeviceVk) return MakeError(ErrorCode::DeviceError, "NVRHI failed to create the Vulkan device");

		if (specification.EnableValidation)
		{
			d.Device = nvrhi::validation::createValidationLayer(d.DeviceVk.Get());
			if (!d.Device) return MakeError(ErrorCode::DeviceError, "NVRHI failed to create the validation layer");
		}
		else
		{
			d.Device = d.DeviceVk;
		}

		// The frame fences (06 section 6.2.7).
		for (uint32_t i = 0; i < FramesInFlight; ++i)
			d.FrameFence[i] = d.Device->createEventQuery();

		// The headless backbuffer (06 section 6.2.8).
		if (d.Headless) d.RecreateHeadlessBackbuffer();

		return CreateScope<GraphicsDevice>(std::move(impl));
	}

	bool GraphicsDevice::BeginFrame()
	{
		Impl& d = *m_Impl;
		// A minimised window or a zero-size framebuffer must not render; the
		// caller then skips EndFrame and Present for this frame (06 6.2.7).
		if (!d.Headless && d.WindowPtr->IsMinimized()) return false;
		if (d.WindowPtr->GetFramebufferWidth() == 0 || d.WindowPtr->GetFramebufferHeight() == 0) return false;

		const uint32_t slot = d.FrameIndex % FramesInFlight;
		// Wait for the GPU to finish the frame that used this fence slot, then
		// reset it (06 section 6.2.7).
		d.Device->waitEventQuery(d.FrameFence[slot].Get());
		d.Device->runGarbageCollection();
		if (d.FrameBeginCallback) d.FrameBeginCallback(slot);
		if (d.Headless) d.RecreateHeadlessBackbuffer();
		d.Device->resetEventQuery(d.FrameFence[slot].Get());
		return true;
	}

	void GraphicsDevice::EndFrame()
	{
		Impl& d = *m_Impl;
		// Signal the fence so the next BeginFrame on this slot waits for this
		// frame's GPU work (06 section 6.2.7).
		d.Device->setEventQuery(d.FrameFence[d.FrameIndex % FramesInFlight].Get(), nvrhi::CommandQueue::Graphics);
	}

	void GraphicsDevice::Present()
	{
		++m_Impl->FrameIndex;
	}

	void GraphicsDevice::SetFrameBeginCallback(std::function<void(uint32_t)> callback)
	{
		m_Impl->FrameBeginCallback = std::move(callback);
	}

	void GraphicsDevice::WaitIdle()
	{
		m_Impl->Device->waitForIdle();
	}

	nvrhi::IDevice* GraphicsDevice::GetDevice() const
	{
		return m_Impl->Device.Get();
	}

	nvrhi::ITexture* GraphicsDevice::GetBackbuffer() const
	{
		return m_Impl->Headless ? m_Impl->BackbufferTexture.Get() : nullptr;
	}

	nvrhi::IFramebuffer* GraphicsDevice::GetBackbufferFramebuffer() const
	{
		return m_Impl->Headless ? m_Impl->BackbufferFramebuffer.Get() : nullptr;
	}

	nvrhi::Format GraphicsDevice::GetBackbufferFormat() const
	{
		return nvrhi::Format::RGBA8_UNORM;
	}

	uint32_t GraphicsDevice::GetBackbufferWidth() const
	{
		return m_Impl->BackbufferWidth;
	}

	uint32_t GraphicsDevice::GetBackbufferHeight() const
	{
		return m_Impl->BackbufferHeight;
	}

	uint32_t GraphicsDevice::GetFrameIndex() const
	{
		return m_Impl->FrameIndex;
	}

	uint32_t GraphicsDevice::GetFrameInFlightIndex() const
	{
		return m_Impl->FrameIndex % FramesInFlight;
	}

	const GpuInfo& GraphicsDevice::GetGpuInfo() const
	{
		return m_Impl->GpuInfoData;
	}

	bool GraphicsDevice::IsHeadless() const
	{
		return m_Impl->Headless;
	}
} // namespace Basalt
