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
#include "Basalt/Renderer/MeshGpu.h"
#include "Basalt/Renderer/TextureGpu.h"
#include "Basalt/Renderer/UploadContext.h"

// The dynamic dispatcher must be selected before vulkan.hpp is included, and
// exactly one translation unit defines the storage (06 section 6.2.2). The
// storage macro is a statement, not a #define.
#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
// GLFW declares glfwCreateWindowSurface only when it is told to pull in the
// Vulkan headers (glfw3.h includes vulkan/vulkan.h under this define).
#define GLFW_INCLUDE_VULKAN 1

#include <GLFW/glfw3.h>
#include <nvrhi/nvrhi.h>
#include <nvrhi/validation.h>
#include <nvrhi/vulkan.h>
#include <vulkan/vulkan.hpp>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

#include <array>
#include <cstring>
#include <limits>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace Basalt
{
	namespace
	{
		// The editor's per-frame upload budget (06 section 6.2.11): the rest of
		// the queue waits for later frames. Scene preload calls FlushUploads,
		// which drains without a budget.
		constexpr size_t UploadBudgetBytes = 64ull * 1024ull * 1024ull;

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
		// NOTE (M2.3): the surface-present half of 06 section 6.2.4 criterion 2 is
		// deferred: every device CI and development uses (llvmpipe, MoltenVK) has a
		// single family carrying all flags, so it cannot mis-select today. Closing it
		// needs the surface created before device selection.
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

		// Maps an nvrhi format to its VkFormat for the swapchain surface format
		// (06 section 6.2.6).
		vk::Format NvrhiFormatToVulkan(nvrhi::Format format)
		{
			switch (format)
			{
				case nvrhi::Format::BGRA8_UNORM:
					return vk::Format::eB8G8R8A8Unorm;
				case nvrhi::Format::RGBA8_UNORM:
					return vk::Format::eR8G8B8A8Unorm;
				default:
					return vk::Format::eUndefined;
			}
		}

		// True when `name` is among the physical device's extensions.
		bool HasDeviceExtension(vk::PhysicalDevice device, const char* name)
		{
			uint32_t count = 0;
			vk::Result result = device.enumerateDeviceExtensionProperties(nullptr, &count, nullptr);
			if (result != vk::Result::eSuccess) return false;
			std::vector<vk::ExtensionProperties> extensions(count);
			(void)device.enumerateDeviceExtensionProperties(nullptr, &count, extensions.data());
			for (const vk::ExtensionProperties& extension : extensions)
			{
				if (std::strcmp(extension.extensionName.data(), name) == 0) return true;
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

		// The pending-upload queue (06 section 6.2.11). Shared with every
		// UploadContext the device hands out, so a context stays valid while a
		// worker still holds it. Workers push under its mutex; only the main
		// thread drains it.
		std::shared_ptr<UploadQueue> UploadQueuePtr = std::make_shared<UploadQueue>();

		// The upload command list (06 section 6.4.7): one at a time, opened by
		// GetUploadCommandList and closed and executed by
		// SubmitUploadCommandList.
		nvrhi::CommandListHandle UploadCommandList;
		bool UploadCommandListOpen = false;

		uint32_t FrameIndex = 0;
		std::array<nvrhi::EventQueryHandle, FramesInFlight> FrameFence;
		std::function<void(uint32_t)> FrameBeginCallback;

		nvrhi::TextureHandle BackbufferTexture;
		nvrhi::FramebufferHandle BackbufferFramebuffer;
		uint32_t BackbufferWidth = 0;
		uint32_t BackbufferHeight = 0;

		// The windowed swapchain (06 section 6.2.6). Headless leaves these empty.
		// NOTE (M2.2): verified under Xvfb — surface and swapchain creation, acquire and
		// present of empty frames, the UNDEFINED->PRESENT_SRC barrier, and repeated
		// resize-driven recreation ("Renderer: windowed swapchain survives repeated
		// resize") run with no validation errors. The remaining manual checks are the
		// 30 s resize run under a real window manager and the real-hardware
		// VSync/present behaviour, on each OS (16-ImplementationPlan).
		vk::SurfaceKHR Surface;
		vk::SwapchainKHR Swapchain;
		std::vector<vk::Image> SwapchainImages;
		std::vector<nvrhi::TextureHandle> SwapchainTextures;
		std::vector<nvrhi::FramebufferHandle> SwapchainFramebuffers;
		std::vector<vk::Semaphore> AcquireSemaphores;
		std::vector<vk::Semaphore> PresentSemaphores;
		nvrhi::Format SwapchainFormat = nvrhi::Format::RGBA8_UNORM;
		uint32_t SwapchainWidth = 0;
		uint32_t SwapchainHeight = 0;
		uint32_t CurrentImageIndex = 0;
		uint32_t CurrentAcquireSemaphore = 0;
		bool SwapchainRecreatePending = false;
		// The VSync state the swapchain was created with; a change recreates it
		// (06 section 6.2.6).
		bool VSyncAtCreation = true;

		// Picks the surface format (06 section 6.2.6): B8G8R8A8_UNORM with
		// SRGB_NONLINEAR, else R8G8B8A8_UNORM with SRGB_NONLINEAR, else the first
		// 8-bit UNORM format. _SRGB surface formats are never used (06 6.10.5).
		Result<nvrhi::Format> ChooseSurfaceFormat()
		{
			std::vector<vk::SurfaceFormatKHR> formats = PhysicalDevice.getSurfaceFormatsKHR(Surface);
			if (formats.empty()) return MakeError(ErrorCode::GraphicsUnavailable, "The surface reports no formats");

			auto matches = [&formats](vk::Format fmt, vk::ColorSpaceKHR colorSpace)
			{
				for (const vk::SurfaceFormatKHR& available : formats)
					if (available.format == fmt && available.colorSpace == colorSpace) return true;
				return false;
			};
			if (matches(vk::Format::eB8G8R8A8Unorm, vk::ColorSpaceKHR::eSrgbNonlinear)) return nvrhi::Format::BGRA8_UNORM;
			if (matches(vk::Format::eR8G8B8A8Unorm, vk::ColorSpaceKHR::eSrgbNonlinear)) return nvrhi::Format::RGBA8_UNORM;
			for (const vk::SurfaceFormatKHR& available : formats)
			{
				const bool is8BitUnorm = available.format == vk::Format::eB8G8R8A8Unorm || available.format == vk::Format::eR8G8B8A8Unorm;
				if (is8BitUnorm)
					return available.format == vk::Format::eB8G8R8A8Unorm ? nvrhi::Format::BGRA8_UNORM : nvrhi::Format::RGBA8_UNORM;
			}
			return MakeError(ErrorCode::GraphicsUnavailable, "No UNORM swapchain format available");
		}

		// Picks the present mode (06 section 6.2.6): FIFO with VSync on; otherwise
		// MAILBOX, else IMMEDIATE, else FIFO.
		vk::PresentModeKHR ChoosePresentMode()
		{
			std::vector<vk::PresentModeKHR> modes = PhysicalDevice.getSurfacePresentModesKHR(Surface);
			auto has = [&modes](vk::PresentModeKHR mode)
			{
				for (const vk::PresentModeKHR& available : modes)
					if (available == mode) return true;
				return false;
			};
			if (WindowPtr->IsVSync() || !has(vk::PresentModeKHR::eMailbox)) return vk::PresentModeKHR::eFifo;
			if (has(vk::PresentModeKHR::eImmediate)) return vk::PresentModeKHR::eImmediate;
			return vk::PresentModeKHR::eFifo;
		}

		// Creates the Vulkan surface from the GLFW window (06 section 6.2.6).
		Result<void> CreateSurfaceImpl()
		{
			GLFWwindow* glfwWindow = static_cast<GLFWwindow*>(WindowPtr->GetNativeWindow());
			VkSurfaceKHR surface = VK_NULL_HANDLE;
			const VkResult result = glfwCreateWindowSurface(static_cast<VkInstance>(Instance), glfwWindow, nullptr, &surface);
			if (result != VK_SUCCESS) return VkError(static_cast<vk::Result>(result), "glfwCreateWindowSurface");
			Surface = vk::SurfaceKHR(surface);
			return {};
		}

		// Releases the NVRHI image handles, framebuffers and per-image present
		// semaphores; the VkSwapchainKHR and its images are destroyed separately
		// (06 section 6.2.6 recreation step 2).
		void ReleaseSwapchainResources()
		{
			SwapchainTextures.clear();
			SwapchainFramebuffers.clear();
			for (vk::Semaphore semaphore : PresentSemaphores)
				VkDevice.destroySemaphore(semaphore);
			PresentSemaphores.clear();
		}

		// Creates the swapchain, wraps its images and creates the semaphores
		// (06 section 6.2.6). OldSwapchain, when non-null, is the swapchain being
		// replaced; it stays valid until the caller destroys it.
		Result<void> CreateSwapchain(vk::SwapchainKHR oldSwapchain)
		{
			const vk::SurfaceCapabilitiesKHR capabilities = PhysicalDevice.getSurfaceCapabilitiesKHR(Surface);

			uint32_t imageCount = capabilities.minImageCount + 1;
			if (capabilities.maxImageCount > 0 && imageCount > capabilities.maxImageCount) imageCount = capabilities.maxImageCount;
			if (imageCount < 3) imageCount = 3;

			uint32_t width = WindowPtr->GetFramebufferWidth();
			uint32_t height = WindowPtr->GetFramebufferHeight();
			if (width < capabilities.minImageExtent.width) width = capabilities.minImageExtent.width;
			if (height < capabilities.minImageExtent.height) height = capabilities.minImageExtent.height;
			if (capabilities.maxImageExtent.width != std::numeric_limits<uint32_t>::max() && width > capabilities.maxImageExtent.width)
				width = capabilities.maxImageExtent.width;
			if (capabilities.maxImageExtent.height != std::numeric_limits<uint32_t>::max() && height > capabilities.maxImageExtent.height)
				height = capabilities.maxImageExtent.height;

			// Use the format ChooseSurfaceFormat picked, not whichever the surface
			// reports first, so the _SRGB-never-used rule (06 6.10.5) holds.
			const Result<nvrhi::Format> chosenFormat = ChooseSurfaceFormat();
			if (!chosenFormat.IsOk()) return MakeError(chosenFormat.GetError().Code, "{}", chosenFormat.GetError().Message);
			const vk::Format surfaceFormat = NvrhiFormatToVulkan(chosenFormat.GetValue());
			const vk::ColorSpaceKHR surfaceColorSpace = vk::ColorSpaceKHR::eSrgbNonlinear;
			const vk::PresentModeKHR presentMode = ChoosePresentMode();

			vk::SwapchainCreateInfoKHR createInfo{};
			createInfo.setSurface(Surface);
			createInfo.setMinImageCount(imageCount);
			createInfo.setImageFormat(surfaceFormat);
			createInfo.setImageColorSpace(surfaceColorSpace);
			createInfo.setImageExtent(vk::Extent2D{ width, height });
			createInfo.setImageArrayLayers(1);
			createInfo.setImageUsage(vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst);
			createInfo.setImageSharingMode(vk::SharingMode::eExclusive);
			createInfo.setPreTransform(capabilities.currentTransform);
			createInfo.setCompositeAlpha(vk::CompositeAlphaFlagBitsKHR::eOpaque);
			createInfo.setPresentMode(presentMode);
			createInfo.setClipped(VK_TRUE);
			createInfo.setOldSwapchain(oldSwapchain);

			const vk::Result result = VkDevice.createSwapchainKHR(&createInfo, nullptr, &Swapchain);
			if (result != vk::Result::eSuccess) return VkError(result, "vkCreateSwapchainKHR");

			uint32_t actualImageCount = 0;
			const vk::Result countResult = VkDevice.getSwapchainImagesKHR(Swapchain, &actualImageCount, nullptr);
			if (countResult != vk::Result::eSuccess) return VkError(countResult, "vkGetSwapchainImagesKHR");
			SwapchainImages.resize(actualImageCount);
			const vk::Result imagesResult = VkDevice.getSwapchainImagesKHR(Swapchain, &actualImageCount, SwapchainImages.data());
			if (imagesResult != vk::Result::eSuccess) return VkError(imagesResult, "vkGetSwapchainImagesKHR");

			// Map the surface format back to nvrhi for the wrapped images.
			SwapchainFormat = surfaceFormat == vk::Format::eB8G8R8A8Unorm ? nvrhi::Format::BGRA8_UNORM : nvrhi::Format::RGBA8_UNORM;
			SwapchainWidth = width;
			SwapchainHeight = height;
			VSyncAtCreation = WindowPtr->IsVSync();

			SwapchainTextures.resize(actualImageCount);
			SwapchainFramebuffers.resize(actualImageCount);
			for (uint32_t i = 0; i < actualImageCount; ++i)
			{
				nvrhi::TextureDesc textureDesc;
				textureDesc.width = width;
				textureDesc.height = height;
				textureDesc.format = SwapchainFormat;
				textureDesc.isShaderResource = false;
				textureDesc.isRenderTarget = true;
				textureDesc.debugName = "Swapchain image";
				const nvrhi::Object imageObject(static_cast<void*>(static_cast<VkImage>(SwapchainImages[i])));
				SwapchainTextures[i] = Device->createHandleForNativeTexture(nvrhi::ObjectTypes::VK_Image, imageObject, textureDesc);

				nvrhi::FramebufferDesc framebufferDesc;
				framebufferDesc.addColorAttachment(SwapchainTextures[i].Get());
				SwapchainFramebuffers[i] = Device->createFramebuffer(framebufferDesc);
			}

			// The per-image present semaphores (06 section 6.2.7).
			vk::SemaphoreCreateInfo semaphoreCreateInfo{};
			PresentSemaphores.resize(actualImageCount);
			for (uint32_t i = 0; i < actualImageCount; ++i)
			{
				const vk::Result semaphoreResult = VkDevice.createSemaphore(&semaphoreCreateInfo, nullptr, &PresentSemaphores[i]);
				if (semaphoreResult != vk::Result::eSuccess) return VkError(semaphoreResult, "vkCreateSemaphore");
			}
			return {};
		}

		// Destroys the swapchain and its images; the NVRHI wrappers must already
		// be released (06 section 6.2.6 recreation step 4).
		void DestroySwapchain()
		{
			if (Swapchain)
			{
				VkDevice.destroySwapchainKHR(Swapchain);
				Swapchain = vk::SwapchainKHR();
			}
			SwapchainImages.clear();
		}

		// Rebuilds the swapchain after a resize, VSync change or out-of-date
		// (06 section 6.2.6): idle, release, create with oldSwapchain, destroy the
		// old one.
		Result<void> RecreateSwapchain()
		{
			Device->waitForIdle();
			ReleaseSwapchainResources();
			const vk::SwapchainKHR oldSwapchain = Swapchain;
			Result<void> created = CreateSwapchain(oldSwapchain);
			if (!created.IsOk()) return created;
			if (oldSwapchain) VkDevice.destroySwapchainKHR(oldSwapchain);
			SwapchainRecreatePending = false;
			return {};
		}

		// True when the swapchain must be rebuilt: a recreation is pending, the
		// VSync state changed, or the framebuffer size differs from the extent
		// (06 section 6.2.6).
		bool SwapchainNeedsRecreate() const
		{
			if (SwapchainRecreatePending) return true;
			if (WindowPtr->IsVSync() != VSyncAtCreation) return true;
			return WindowPtr->GetFramebufferWidth() != SwapchainWidth || WindowPtr->GetFramebufferHeight() != SwapchainHeight;
		}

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
			// 06 section 6.1.7, in order. Every NVRHI handle goes first: NVRHI keeps
			// the device alive through the references its handles hold, and a handle
			// released after the VkDevice is gone is a use-after-free. That includes
			// the swapchain's textures and framebuffers, which used to die with Impl
			// -- after the VkSwapchain they wrap.
			m_Impl->UploadCommandList = nullptr;
			m_Impl->UploadCommandListOpen = false;
			m_Impl->FrameFence.fill(nvrhi::EventQueryHandle{});
			m_Impl->BackbufferTexture = nullptr;
			m_Impl->BackbufferFramebuffer = nullptr;

			// The windowed swapchain is torn down before the VkDevice and instance
			// die: release the NVRHI image handles, destroy the swapchain (and its
			// images), the per-image present semaphores and the surface (06 section
			// 6.2.6).
			if (!m_Impl->Headless)
			{
				m_Impl->ReleaseSwapchainResources();
				m_Impl->DestroySwapchain();
				for (vk::Semaphore acquire : m_Impl->AcquireSemaphores)
					m_Impl->VkDevice.destroySemaphore(acquire);
				m_Impl->AcquireSemaphores.clear();
				if (m_Impl->Surface) m_Impl->Instance.destroySurfaceKHR(m_Impl->Surface, nullptr);
			}

			// Then the NVRHI device, the VkDevice, the messenger and the VkInstance.
			// None of them can be left to the members' reverse declaration order: a
			// vk::Device and a vk::Instance are handle wrappers whose destructors do
			// nothing, and NVRHI does not destroy the VkDevice either, so without these
			// calls the driver keeps the device -- and everything it allocates for it,
			// down to the threads of its own worker pool -- alive for the whole
			// process. A game that makes one device and keeps it never notices; anything
			// that makes many leaks one per device, and the test suites open an editor
			// per case.
			m_Impl->Device = nullptr;
			m_Impl->DeviceVk = nullptr;
			m_Impl->VkDevice.destroy(nullptr, VULKAN_HPP_DEFAULT_DISPATCHER);
			m_Impl->VkDevice = vk::Device{};
			// The messenger outlives the device: the validation layer reports what
			// destroying it did, and a callback into a dead messenger is a crash.
			if (m_Impl->Messenger)
				m_Impl->Instance.destroyDebugUtilsMessengerEXT(m_Impl->Messenger, nullptr, VULKAN_HPP_DEFAULT_DISPATCHER);
			m_Impl->Messenger = vk::DebugUtilsMessengerEXT{};
			m_Impl->Instance.destroy(nullptr, VULKAN_HPP_DEFAULT_DISPATCHER);
			m_Impl->Instance = vk::Instance{};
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
		// when it is advertised (06 section 6.2.3). The portability extension and
		// the create flag below go together: without the flag a macOS loader does
		// not enumerate MoltenVK devices even with the extension enabled.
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
		const bool portabilityEnumeration = HasInstanceExtension(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
		if (portabilityEnumeration) instanceExtensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);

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
		if (portabilityEnumeration) instanceCreateInfo.setFlags(vk::InstanceCreateFlagBits::eEnumeratePortabilityKHR);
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
		// clip() (alpha-mask materials, 06 sections 6.3.3 and 6.5.3) compiles to
		// SPIR-V DemoteToHelperInvocation, so every alpha-mask pipeline needs it.
		if (supported13.shaderDemoteToHelperInvocation != VK_TRUE) missingFeatures.emplace_back("shaderDemoteToHelperInvocation");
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
		enabled13.shaderDemoteToHelperInvocation = VK_TRUE;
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

		if (d.Headless)
		{
			// The headless backbuffer (06 section 6.2.8).
			d.RecreateHeadlessBackbuffer();
		}
		else
		{
			// The windowed path: the surface, the swapchain and the acquire
			// semaphores (06 sections 6.2.6 and 6.2.7).
			const Result<void> surfaceResult = d.CreateSurfaceImpl();
			if (!surfaceResult.IsOk()) return MakeError(surfaceResult.GetError().Code, "{}", surfaceResult.GetError().Message);

			if (!HasDeviceExtension(chosen, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
				return MakeError(ErrorCode::GraphicsUnavailable, "The chosen device does not support VK_KHR_swapchain");

			const Result<void> swapchainResult = d.CreateSwapchain(vk::SwapchainKHR());
			if (!swapchainResult.IsOk()) return MakeError(swapchainResult.GetError().Code, "{}", swapchainResult.GetError().Message);

			// One acquire semaphore per image plus one, used round-robin (06 section
			// 6.2.7). The count depends on the swapchain, so it is created after it.
			const vk::SemaphoreCreateInfo acquireSemaphoreCreateInfo{};
			const uint32_t acquireSemaphoreCount = static_cast<uint32_t>(d.SwapchainImages.size()) + 1;
			d.AcquireSemaphores.resize(acquireSemaphoreCount);
			for (uint32_t i = 0; i < acquireSemaphoreCount; ++i)
			{
				const vk::Result semaphoreResult =
					d.VkDevice.createSemaphore(&acquireSemaphoreCreateInfo, nullptr, &d.AcquireSemaphores[i]);
				if (semaphoreResult != vk::Result::eSuccess) return VkError(semaphoreResult, "vkCreateSemaphore");
			}
		}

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
		// Process the pending upload queue (06 section 6.2.7 step 5), under the
		// per-frame budget of section 6.2.11. The rest waits for later frames;
		// scene preload calls FlushUploads, which has no budget.
		ProcessUploadQueue(UploadBudgetBytes);
		if (d.Headless)
		{
			d.RecreateHeadlessBackbuffer();
		}
		else
		{
			// Recreate the swapchain on a pending recreation, a VSync change or a
			// framebuffer size change (06 section 6.2.7 step 6).
			if (d.SwapchainNeedsRecreate())
			{
				const Result<void> recreated = d.RecreateSwapchain();
				if (!recreated.IsOk()) return false;
			}

			// Acquire the next image (06 section 6.2.7 step 7). An out-of-date
			// swapchain is recreated and the acquire retried once.
			const uint32_t acquireCount = static_cast<uint32_t>(d.AcquireSemaphores.size());
			const uint32_t acquireIndex = d.FrameIndex % acquireCount;
			d.CurrentAcquireSemaphore = acquireIndex;
			vk::Result acquireResult = d.VkDevice.acquireNextImageKHR(
				d.Swapchain, std::numeric_limits<uint64_t>::max(), d.AcquireSemaphores[acquireIndex], nullptr, &d.CurrentImageIndex);
			if (acquireResult == vk::Result::eErrorOutOfDateKHR)
			{
				const Result<void> recreated = d.RecreateSwapchain();
				if (!recreated.IsOk()) return false;
				acquireResult = d.VkDevice.acquireNextImageKHR(
					d.Swapchain, std::numeric_limits<uint64_t>::max(), d.AcquireSemaphores[acquireIndex], nullptr, &d.CurrentImageIndex);
			}
			if (acquireResult != vk::Result::eSuccess && acquireResult != vk::Result::eSuboptimalKHR) return false;

			// The next submission waits for the acquired image (06 6.2.7 step 7).
			nvrhi::vulkan::IDevice* vulkanDevice = static_cast<nvrhi::vulkan::IDevice*>(d.DeviceVk.Get());
			vulkanDevice->queueWaitForSemaphore(
				nvrhi::CommandQueue::Graphics, static_cast<VkSemaphore>(d.AcquireSemaphores[acquireIndex]), 0);
		}
		d.Device->resetEventQuery(d.FrameFence[slot].Get());
		return true;
	}

	void GraphicsDevice::EndFrame()
	{
		Impl& d = *m_Impl;
		if (!d.Headless)
		{
			// Signal the present semaphore, then execute an empty command list so
			// the signal is attached to a submission after all of the frame's work
			// (06 section 6.2.7 step 1).
			nvrhi::vulkan::IDevice* vulkanDevice = static_cast<nvrhi::vulkan::IDevice*>(d.DeviceVk.Get());
			vulkanDevice->queueSignalSemaphore(
				nvrhi::CommandQueue::Graphics, static_cast<VkSemaphore>(d.PresentSemaphores[d.CurrentImageIndex]), 0);
			// An empty command list is opened and closed so the submission carries
			// the queued acquire wait and present signal after all of the frame's
			// work (06 section 6.2.7 EndFrame step 1).
			nvrhi::CommandListHandle commandList = d.Device->createCommandList();
			commandList->open();

			// NVRHI has no swapchain support, so it never transitions a swapchain
			// image to VK_IMAGE_LAYOUT_PRESENT_SRC_KHR. The engine records that
			// barrier into the command list's VkCommandBuffer itself, before the
			// present signal, so vkQueuePresentKHR sees a presentable image.
			if (d.CurrentImageIndex < d.SwapchainImages.size())
			{
				vk::CommandBuffer commandBuffer =
					static_cast<vk::CommandBuffer>(commandList->getNativeObject(nvrhi::ObjectTypes::VK_CommandBuffer));
				vk::ImageMemoryBarrier barrier{};
				barrier.setSrcAccessMask(vk::AccessFlagBits::eNone);
				barrier.setDstAccessMask(vk::AccessFlagBits::eMemoryRead);
				barrier.setOldLayout(vk::ImageLayout::eUndefined);
				barrier.setNewLayout(vk::ImageLayout::ePresentSrcKHR);
				barrier.setSrcQueueFamilyIndex(VK_QUEUE_FAMILY_IGNORED);
				barrier.setDstQueueFamilyIndex(VK_QUEUE_FAMILY_IGNORED);
				barrier.setImage(d.SwapchainImages[d.CurrentImageIndex]);
				barrier.setSubresourceRange(vk::ImageSubresourceRange(vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1));
				commandBuffer.pipelineBarrier(vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eAllCommands,
					vk::DependencyFlags(), nullptr, nullptr, barrier);
			}

			commandList->close();
			d.Device->executeCommandList(commandList);
		}
		// Signal the fence so the next BeginFrame on this slot waits for this
		// frame's GPU work (06 section 6.2.7).
		d.Device->setEventQuery(d.FrameFence[d.FrameIndex % FramesInFlight].Get(), nvrhi::CommandQueue::Graphics);
	}

	void GraphicsDevice::Present()
	{
		Impl& d = *m_Impl;
		if (!d.Headless)
		{
			vk::PresentInfoKHR presentInfo{};
			presentInfo.setWaitSemaphoreCount(1);
			presentInfo.setPWaitSemaphores(&d.PresentSemaphores[d.CurrentImageIndex]);
			presentInfo.setSwapchainCount(1);
			presentInfo.setPSwapchains(&d.Swapchain);
			presentInfo.setPImageIndices(&d.CurrentImageIndex);
			const vk::Result result = d.Queue.presentKHR(&presentInfo);
			// An out-of-date or suboptimal present marks the swapchain for
			// recreation at the next BeginFrame (06 section 6.2.7).
			if (result == vk::Result::eErrorOutOfDateKHR || result == vk::Result::eSuboptimalKHR) d.SwapchainRecreatePending = true;
		}
		++d.FrameIndex;
	}

	void GraphicsDevice::SetFrameBeginCallback(std::function<void(uint32_t)> callback)
	{
		m_Impl->FrameBeginCallback = std::move(callback);
	}

	UploadContext GraphicsDevice::CreateUploadContext()
	{
		return UploadContext(m_Impl->UploadQueuePtr);
	}

	nvrhi::ICommandList* GraphicsDevice::GetUploadCommandList()
	{
		Impl& d = *m_Impl;
		if (!d.UploadCommandListOpen)
		{
			d.UploadCommandList = d.Device->createCommandList();
			d.UploadCommandList->open();
			d.UploadCommandListOpen = true;
		}
		return d.UploadCommandList.Get();
	}

	void GraphicsDevice::SubmitUploadCommandList()
	{
		Impl& d = *m_Impl;
		if (!d.UploadCommandListOpen) return;
		d.UploadCommandList->close();
		d.Device->executeCommandList(d.UploadCommandList);
		d.UploadCommandListOpen = false;
	}

	void GraphicsDevice::ProcessUploadQueue(size_t budgetBytes)
	{
		Impl& d = *m_Impl;
		const std::vector<UploadRequest> batch = d.UploadQueuePtr->Drain(budgetBytes);
		for (const UploadRequest& request : batch)
		{
			std::visit(
				[this](const auto& upload)
				{
					using Upload = std::remove_cvref_t<decltype(upload)>;
					if constexpr (std::is_same_v<Upload, TextureUpload>)
					{
						// The pixels land on the asset first, so the CPU copy and
						// the GPU copy always agree, then the texture is created.
						upload.Target->SetPixels(upload.Data.Width, upload.Data.Height, upload.Data.Format, upload.Data.MipCount,
							upload.Target->GetSamplerSettings());
						upload.Target->SetMips(upload.Data.Mips);
						if (const Result<void> uploaded = TextureGpu::Upload(*this, *upload.Target); uploaded.IsError())
						{
							BS_CORE_ERROR_TAG("Renderer", "Texture upload failed: {}", uploaded.GetError().Message);
							return;
						}
					}
					else
					{
						upload.Target->SetData(upload.Data.Positions, upload.Data.Attributes, upload.Data.Indices, upload.Data.Submeshes,
							upload.Data.DefaultMaterials);
						if (const Result<void> uploaded = MeshGpu::Upload(*this, *upload.Target); uploaded.IsError())
						{
							BS_CORE_ERROR_TAG("Renderer", "Mesh upload failed: {}", uploaded.GetError().Message);
							return;
						}
					}
					// The asset changed, so everything bound to it rebuilds
					// (06 section 6.2.11: the handles go in, then the version).
					upload.Target->IncrementVersion();
				},
				request);
		}
		// Whatever the batch wrote goes to the GPU now, in this frame.
		SubmitUploadCommandList();
	}

	void GraphicsDevice::FlushUploads()
	{
		// No budget (06 section 6.2.11): scene preload drains everything before
		// OnRuntimeStart, then waits so the first frame sees the data.
		ProcessUploadQueue(std::numeric_limits<size_t>::max());
		m_Impl->Device->waitForIdle();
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
		const Impl& d = *m_Impl;
		if (d.Headless) return d.BackbufferTexture.Get();
		if (d.CurrentImageIndex < d.SwapchainTextures.size()) return d.SwapchainTextures[d.CurrentImageIndex].Get();
		return nullptr;
	}

	nvrhi::IFramebuffer* GraphicsDevice::GetBackbufferFramebuffer() const
	{
		const Impl& d = *m_Impl;
		if (d.Headless) return d.BackbufferFramebuffer.Get();
		if (d.CurrentImageIndex < d.SwapchainFramebuffers.size()) return d.SwapchainFramebuffers[d.CurrentImageIndex].Get();
		return nullptr;
	}

	nvrhi::Format GraphicsDevice::GetBackbufferFormat() const
	{
		const Impl& d = *m_Impl;
		return d.Headless ? nvrhi::Format::RGBA8_UNORM : d.SwapchainFormat;
	}

	uint32_t GraphicsDevice::GetBackbufferWidth() const
	{
		const Impl& d = *m_Impl;
		return d.Headless ? d.BackbufferWidth : d.SwapchainWidth;
	}

	uint32_t GraphicsDevice::GetBackbufferHeight() const
	{
		const Impl& d = *m_Impl;
		return d.Headless ? d.BackbufferHeight : d.SwapchainHeight;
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
