// GpuTestContext, docs/design/13-Testing.md section 13.2.2.

#include "Common/GpuTestContext.h"

#include "Basalt/Core/Window.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Common/EngineTestArgs.h"

#include <doctest.h>
#include <stb_image.h>
#include <stb_image_write.h>

#include <cstring>
#include <sstream>
#include <string>
#include <utility>

namespace Basalt::Testing
{
	Image ReadImageFile(const std::filesystem::path& path)
	{
		int width = 0;
		int height = 0;
		int componentsInFile = 0;
		// Force four channels: goldens are RGBA8 (13 section 13.5.1) and the
		// comparison ignores alpha anyway. u8string gives the UTF-8 bytes stb's
		// C API takes on every OS.
		const std::u8string pathText = path.u8string();
		unsigned char* pixels = stbi_load(reinterpret_cast<const char*>(pathText.c_str()), &width, &height, &componentsInFile, 4);
		REQUIRE_MESSAGE(pixels != nullptr, "stb_image could not read " << path);
		Image image;
		image.Width = static_cast<uint32_t>(width);
		image.Height = static_cast<uint32_t>(height);
		image.Pixels.assign(pixels, pixels + static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
		stbi_image_free(pixels);
		return image;
	}

	void WriteImageFile(const std::filesystem::path& path, const Image& image)
	{
		const std::u8string pathText = path.u8string();
		const int written = stbi_write_png(reinterpret_cast<const char*>(pathText.c_str()), static_cast<int>(image.Width),
			static_cast<int>(image.Height), 4, image.Pixels.data(), static_cast<int>(static_cast<size_t>(image.Width) * 4));
		REQUIRE_MESSAGE(written != 0, "stb_image_write could not write " << path);
	}

	GpuTestContext::GpuTestContext()
	{
		// The headless window only feeds device creation; the capture target
		// is independent of it (06-Renderer.md section 6.2.8).
		Basalt::WindowSpecification windowSpec;
		windowSpec.Title = "GpuTestContext";
		windowSpec.Width = 640;
		windowSpec.Height = 360;
		Basalt::Result<Basalt::Scope<Basalt::Window>> windowResult = Basalt::Window::Create(windowSpec, true);
		REQUIRE_MESSAGE(windowResult.IsOk(), "headless window creation failed");
		m_Window = std::move(windowResult).GetValue();

		const EngineTestSettings& settings = GetEngineTestSettings();
		Basalt::GraphicsDeviceSpecification deviceSpec;
		deviceSpec.EnableValidation = true;
		if (settings.HasGpuIndex)
		{
			deviceSpec.PreferredGpuIndex = settings.GpuIndex;
		}
		Basalt::Result<Basalt::Scope<Basalt::GraphicsDevice>> deviceResult = Basalt::GraphicsDevice::Create(*m_Window, deviceSpec);
		// 13 section 13.2.2: Gpu tests are never skipped silently. The device
		// also logs the concrete reason, which TestEnvironment reports on top
		// of this message.
		REQUIRE_MESSAGE(deviceResult.IsOk(), "No Vulkan device available; Gpu tests need lavapipe or a GPU");
		m_Device = std::move(deviceResult).GetValue();
	}

	GpuTestContext::~GpuTestContext()
	{
		// 13 section 13.2.2: wait for the GPU to go idle; the device and then
		// the window are destroyed in reverse declaration order. NOTE (M5):
		// the renderer is destroyed here as well.
		m_Device->WaitIdle();
	}

	nvrhi::IDevice* GpuTestContext::GetDevice() const
	{
		return m_Device->GetDevice();
	}

	GraphicsDevice& GpuTestContext::GetGraphicsDevice() const
	{
		return *m_Device;
	}

	Image GpuTestContext::RenderAndCapture(const CaptureRoutine& routine, uint32_t width, uint32_t height, int frame)
	{
		REQUIRE_MESSAGE(frame >= 1, "RenderAndCapture needs at least one frame");
		nvrhi::IDevice* device = GetDevice();

		// The capture target: an RGBA8 colour attachment, a D32 depth
		// attachment and the framebuffer that binds both.
		nvrhi::TextureDesc colorDesc;
		colorDesc.setDebugName("GpuTestContextColor");
		colorDesc.setWidth(width);
		colorDesc.setHeight(height);
		colorDesc.setFormat(nvrhi::Format::RGBA8_UNORM);
		colorDesc.isShaderResource = false; // Public field: there is no setter.
		colorDesc.setIsRenderTarget(true);
		nvrhi::TextureHandle colorTexture = device->createTexture(colorDesc);
		REQUIRE_MESSAGE(colorTexture != nullptr, "could not create the capture colour texture");

		nvrhi::TextureDesc depthDesc;
		depthDesc.setDebugName("GpuTestContextDepth");
		depthDesc.setWidth(width);
		depthDesc.setHeight(height);
		depthDesc.setFormat(nvrhi::Format::D32);
		depthDesc.isShaderResource = false;
		depthDesc.setIsRenderTarget(true);
		nvrhi::TextureHandle depthTexture = device->createTexture(depthDesc);
		REQUIRE_MESSAGE(depthTexture != nullptr, "could not create the capture depth texture");

		nvrhi::FramebufferDesc framebufferDesc;
		framebufferDesc.addColorAttachment(colorTexture);
		framebufferDesc.setDepthAttachment(depthTexture);
		nvrhi::FramebufferHandle framebuffer = device->createFramebuffer(framebufferDesc);
		REQUIRE_MESSAGE(framebuffer != nullptr, "could not create the capture framebuffer");

		nvrhi::TextureDesc stagingDesc;
		stagingDesc.setDebugName("GpuTestContextReadback");
		stagingDesc.setWidth(width);
		stagingDesc.setHeight(height);
		stagingDesc.setFormat(nvrhi::Format::RGBA8_UNORM);
		nvrhi::StagingTextureHandle staging = device->createStagingTexture(stagingDesc, nvrhi::CpuAccessMode::Read);
		REQUIRE_MESSAGE(staging != nullptr, "could not create the readback staging texture");

		// One command list records all frames: the fresh textures start in
		// ResourceStates::Common (the orientation test's first-render comment)
		// and the static M2 scenes render the same image every frame.
		// NOTE (M5): the SceneRenderer overload steps the simulation per frame.
		nvrhi::CommandListHandle commandList = device->createCommandList(nvrhi::CommandListParameters());
		REQUIRE_MESSAGE(commandList != nullptr, "could not create the capture command list");
		commandList->open();
		commandList->beginTrackingTextureState(colorTexture, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::Common);
		commandList->beginTrackingTextureState(depthTexture, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::Common);
		const CaptureTarget target{ colorTexture, depthTexture, framebuffer, width, height };
		for (int currentFrame = 1; currentFrame <= frame; ++currentFrame)
		{
			routine(*commandList, target);
		}
		commandList->copyTexture(staging, nvrhi::TextureSlice(), colorTexture, nvrhi::TextureSlice());
		commandList->close();
		device->executeCommandList(commandList);
		device->waitForIdle();

		// The readback: row 0 is the top row and the staging row pitch can
		// exceed width * 4, so copy row by row (the orientation test reads the
		// same way).
		size_t rowPitch = 0;
		void* mappedPixels = device->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch);
		REQUIRE_MESSAGE(mappedPixels != nullptr, "could not map the readback staging texture");
		Image image;
		image.Width = width;
		image.Height = height;
		image.Pixels.resize(static_cast<size_t>(width) * height * 4);
		if (mappedPixels != nullptr)
		{
			const uint8_t* source = static_cast<const uint8_t*>(mappedPixels);
			for (uint32_t row = 0; row < height; ++row)
			{
				std::memcpy(&image.Pixels[static_cast<size_t>(row) * width * 4], source + static_cast<size_t>(row) * rowPitch,
					static_cast<size_t>(width) * 4);
			}
		}
		device->unmapStagingTexture(staging);
		return image;
	}

	void GpuTestContext::CheckGolden(const Image& image, std::string_view goldenName)
	{
		const EngineTestSettings& settings = GetEngineTestSettings();
		const std::string name(goldenName);
		const std::filesystem::path goldenPath = std::filesystem::path(BS_TEST_GOLDEN_DIR) / (name + ".png");

		if (settings.UpdateGoldens)
		{
			// 13 section 13.1.2: with --update-goldens the check writes the
			// captured image and passes instead of comparing.
			WriteImageFile(std::filesystem::path(settings.GoldenUpdateDirectory) / (name + ".png"), image);
			return;
		}

		if (!std::filesystem::exists(goldenPath))
		{
			// NOTE (M5): Tools/update_goldens.sh generates missing goldens in
			// the CI container; until then every golden is committed with the
			// test that checks it.
			FAIL_CHECK("golden '" << name << "' does not exist at " << goldenPath);
			return;
		}

		const Image golden = ReadImageFile(goldenPath);
		const ImageCompareSettings compareSettings =
			settings.GoldenLoose ? GetLooseImageCompareSettings() : GetStrictImageCompareSettings();
		const ImageCompareResult result = CompareImages(golden, image, compareSettings);
		if (result.Passed)
		{
			return;
		}

		// 13 section 13.5.1: the actual and diff images go to
		// <build>/test-results/Goldens/. On a size mismatch there are no
		// differing pixels to mark, so only the actual image is written.
		const std::filesystem::path resultsDirectory = std::filesystem::path(BS_TEST_RESULTS_DIR) / "Goldens";
		std::filesystem::create_directories(resultsDirectory);
		WriteImageFile(resultsDirectory / (name + ".actual.png"), image);
		if (result.SizesMatch)
		{
			WriteImageFile(resultsDirectory / (name + ".diff.png"), Image{ image.Width, image.Height, result.DiffImage });
		}

		// Fail with the comparison statistics (13 section 13.5.3).
		std::ostringstream message;
		if (!result.SizesMatch)
		{
			message << "size mismatch " << result.ExpectedWidth << "x" << result.ExpectedHeight << " vs " << result.ActualWidth << "x"
					<< result.ActualHeight;
		}
		else
		{
			message << "golden '" << name << "' mismatch (" << (settings.GoldenLoose ? "loose" : "strict")
					<< "): " << result.DifferingPixelCount << " of " << static_cast<size_t>(image.Width) * image.Height
					<< " pixels differ (fraction " << result.DifferingFraction << ", limit " << compareSettings.MaxDifferingFraction
					<< "), mean abs error " << result.MeanAbsError << " (limit " << compareSettings.MaxMeanAbsError
					<< "), max channel diff " << result.MaxChannelDifference << " (threshold " << compareSettings.PixelThreshold
					<< "); wrote " << resultsDirectory / (name + ".actual.png") << " and " << resultsDirectory / (name + ".diff.png");
		}
		FAIL_CHECK(message.str());
	}
}
