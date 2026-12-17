// GpuTestContext, docs/design/13-Testing.md section 13.2.2.

#include "Common/GpuTestContext.h"

#include "Basalt/Core/Window.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Common/EngineTestArgs.h"

#include <doctest.h>
#include <stb_image.h>
#include <stb_image_write.h>

#include <bit>
#include <cmath>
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
		// the window are destroyed in reverse declaration order.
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

	// A staging texture holds the format's own representation, so an
	// RGBA16_FLOAT readback is four IEEE 754 half floats per texel. This decodes
	// one, including subnormals and the infinities.
	float DecodeHalfFloat(uint16_t half)
	{
		const uint32_t sign = static_cast<uint32_t>(half & 0x8000u) << 16;
		const uint32_t exponent = (half >> 10) & 0x1Fu;
		const uint32_t mantissa = half & 0x3FFu;
		uint32_t bits = 0;
		if (exponent == 0u)
		{
			if (mantissa == 0u)
			{
				bits = sign;
			}
			else
			{
				// A subnormal half: shift the mantissa until its implicit one is
				// set, and take the lost shifts out of the exponent.
				uint32_t shifted = mantissa;
				uint32_t shift = 1u;
				while ((shifted & 0x400u) == 0u)
				{
					shifted <<= 1;
					shift += 1;
				}
				shifted &= 0x3FFu;
				const uint32_t biased = 127u - 15u + 1u - shift;
				bits = sign | (biased << 23) | (shifted << 13);
			}
		}
		else if (exponent == 31u)
		{
			bits = sign | 0x7F800000u | (mantissa << 13);
		}
		else
		{
			bits = sign | ((exponent + 127u - 15u) << 23) | (mantissa << 13);
		}
		return std::bit_cast<float>(bits);
	}

	// The sRGB OETF, the inverse of the decode the hardware does for an sRGB
	// texture (13 section 13.5.1: the captured image is sRGB-encoded).
	uint8_t EncodeChannel(float linear)
	{
		const float clamped = linear > 0.0f ? (linear < 1.0f ? linear : 1.0f) : 0.0f;
		const float encoded = clamped <= 0.0031308f ? clamped * 12.92f : 1.055f * std::pow(clamped, 1.0f / 2.4f) - 0.055f;
		return static_cast<uint8_t>(std::lround(encoded * 255.0f));
	}

	Image GpuTestContext::CaptureScene(
		SceneRenderer& renderer, const SceneRendererFrame& sceneOfFrame, uint32_t width, uint32_t height, int frame)
	{
		REQUIRE_MESSAGE(frame >= 1, "CaptureScene needs at least one frame");
		REQUIRE_MESSAGE(sceneOfFrame != nullptr, "CaptureScene needs a frame routine");

		nvrhi::IDevice* device = GetDevice();

		// The whole frame protocol of 06-Renderer.md section 6.2.7, per frame:
		// the fence slot is only reset by BeginFrame and the frame index only
		// advances in Present.
		for (uint32_t frameNumber = 1; frameNumber <= static_cast<uint32_t>(frame); ++frameNumber)
		{
			REQUIRE_MESSAGE(GetGraphicsDevice().BeginFrame(), "BeginFrame failed");
			const RenderScene scene = sceneOfFrame(frameNumber);
			renderer.Render(scene);
			GetGraphicsDevice().EndFrame();
			GetGraphicsDevice().Present();
		}
		GetGraphicsDevice().WaitIdle();

		// SceneColor is RGBA16_FLOAT, so the readback has the same format and the
		// encode happens on the CPU.
		nvrhi::TextureDesc stagingDesc;
		stagingDesc.setDebugName("GpuTestContextSceneReadback");
		stagingDesc.setWidth(width);
		stagingDesc.setHeight(height);
		stagingDesc.setFormat(nvrhi::Format::RGBA16_FLOAT);
		nvrhi::StagingTextureHandle staging = device->createStagingTexture(stagingDesc, nvrhi::CpuAccessMode::Read);
		REQUIRE_MESSAGE(staging != nullptr, "could not create the scene readback staging texture");

		REQUIRE_MESSAGE(renderer.GetSceneColor() != nullptr, "the renderer drew no SceneColor");
		{
			nvrhi::CommandListHandle commandList = device->createCommandList();
			REQUIRE_MESSAGE(commandList != nullptr, "could not create the capture command list");
			commandList->open();
			// NVRHI tracks resource states per command list, and this one has no
			// record of the renderer's SceneColor. Pass 11 samples it as a shader
			// resource and NVRHI leaves the image in that state (it does not
			// transition back when a render pass ends), so declaring it
			// ShaderResource here inserts the SHADER_READ-OPTIMAL-to-TRANSFER_SRC
			// barrier the copy needs. Claiming any other state emits a barrier
			// whose old layout is wrong and the validation layers reject the frame.
			commandList->beginTrackingTextureState(
				renderer.GetSceneColor(), nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::ShaderResource);
			commandList->copyTexture(staging, nvrhi::TextureSlice(), renderer.GetSceneColor(), nvrhi::TextureSlice());
			commandList->close();
			device->executeCommandList(commandList);
			device->waitForIdle();
		}

		size_t rowPitch = 0;
		void* mappedPixels = device->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch);
		REQUIRE_MESSAGE(mappedPixels != nullptr, "could not map the scene readback texture");

		Image image;
		image.Width = width;
		image.Height = height;
		image.Pixels.resize(static_cast<size_t>(width) * height * 4);
		if (mappedPixels != nullptr)
		{
			const uint16_t* source = static_cast<const uint16_t*>(mappedPixels);
			const size_t rowStride = rowPitch / sizeof(uint16_t);
			for (uint32_t row = 0; row < height; ++row)
			{
				const uint16_t* sourceRow = source + row * rowStride;
				uint8_t* destination = &image.Pixels[static_cast<size_t>(row) * width * 4];
				for (uint32_t column = 0; column < width; ++column)
				{
					const uint16_t* texel = sourceRow + static_cast<size_t>(column) * 4;
					destination[column * 4 + 0] = EncodeChannel(DecodeHalfFloat(texel[0]));
					destination[column * 4 + 1] = EncodeChannel(DecodeHalfFloat(texel[1]));
					destination[column * 4 + 2] = EncodeChannel(DecodeHalfFloat(texel[2]));
					destination[column * 4 + 3] = 255;
				}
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
			// Tools/update_goldens.sh generates the missing goldens in the CI
			// container; a golden is committed together with the test that
			// checks it.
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
