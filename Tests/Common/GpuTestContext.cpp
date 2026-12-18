// GpuTestContext, docs/design/13-Testing.md section 13.2.2.

#include "Common/GpuTestContext.h"

#include "Basalt/Core/Window.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Common/EngineTestArgs.h"
#include "Common/ImageCompare.h"
#include "Common/TestUtils.h"

#include <doctest.h>
#include <stb_image.h>
#include <stb_image_write.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <sstream>
#include <string>
#include <utility>

namespace Basalt::Testing
{
	using TestUtils::DecodeHalfFloat;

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

	Image GpuTestContext::CaptureRendererTexture(SceneRenderer& renderer, const SceneRendererFrame& sceneOfFrame, nvrhi::ITexture* texture,
		uint32_t width, uint32_t height, int frame, nvrhi::ResourceStates priorState)
	{
		REQUIRE_MESSAGE(frame >= 1, "CaptureRendererTexture needs at least one frame");
		REQUIRE_MESSAGE(sceneOfFrame != nullptr, "CaptureRendererTexture needs a frame routine");
		REQUIRE_MESSAGE(texture != nullptr, "CaptureRendererTexture was given no texture");
		REQUIRE_MESSAGE(width > 0, "CaptureRendererTexture needs a width");
		REQUIRE_MESSAGE(height > 0, "CaptureRendererTexture needs a height");
		// The copy below takes the whole texture, so a size that does not match it would
		// ask Vulkan to write more bytes than the staging buffer holds.
		const nvrhi::TextureDesc& declaredDescription = texture->getDesc();
		REQUIRE_MESSAGE(declaredDescription.width == width, "the width does not match the texture");
		REQUIRE_MESSAGE(declaredDescription.height == height, "the height does not match the texture");

		for (uint32_t frameNumber = 1; frameNumber <= static_cast<uint32_t>(frame); ++frameNumber)
		{
			REQUIRE_MESSAGE(GetGraphicsDevice().BeginFrame(), "BeginFrame failed");
			const RenderScene scene = sceneOfFrame(frameNumber);
			renderer.Render(scene);
			GetGraphicsDevice().EndFrame();
			GetGraphicsDevice().Present();
		}
		GetGraphicsDevice().WaitIdle();
		return ReadbackTexture(texture, width, height, priorState);
	}

	Image GpuTestContext::CaptureFrames(int frame, const std::function<void()>& renderFrame,
		const std::function<nvrhi::ITexture*()>& textureOfFrame, uint32_t width, uint32_t height, nvrhi::ResourceStates priorState)
	{
		REQUIRE_MESSAGE(frame >= 1, "CaptureFrames needs at least one frame");
		REQUIRE_MESSAGE(renderFrame != nullptr, "CaptureFrames needs a frame routine");
		REQUIRE_MESSAGE(textureOfFrame != nullptr, "CaptureFrames needs a texture");

		for (int frameNumber = 0; frameNumber < frame; ++frameNumber)
		{
			REQUIRE_MESSAGE(GetGraphicsDevice().BeginFrame(), "BeginFrame failed");
			renderFrame();
			GetGraphicsDevice().EndFrame();
			GetGraphicsDevice().Present();
		}
		GetGraphicsDevice().WaitIdle();

		nvrhi::ITexture* texture = textureOfFrame();
		if (texture == nullptr)
		{
			FAIL("the code under test produced no texture");
			return {};
		}
		return ReadbackTexture(texture, width, height, priorState);
	}

	Image GpuTestContext::CaptureSettledFrames(const std::function<void()>& renderFrame,
		const std::function<nvrhi::ITexture*()>& textureOfFrame, uint32_t width, uint32_t height, int maxAttempts,
		nvrhi::ResourceStates priorState)
	{
		REQUIRE_MESSAGE(maxAttempts >= 2, "CaptureSettledFrames needs at least two attempts");
		REQUIRE_MESSAGE(renderFrame != nullptr, "CaptureSettledFrames needs a frame routine");
		REQUIRE_MESSAGE(textureOfFrame != nullptr, "CaptureSettledFrames needs a texture");

		// One frame is enough to fill a target that did not exist yet; the loop below is
		// what waits for the readback to catch up.
		Image previous = CaptureFrames(1, renderFrame, textureOfFrame, width, height, priorState);

		for (int attempt = 1; attempt < maxAttempts; ++attempt)
		{
			const Image current = CaptureFrames(1, renderFrame, textureOfFrame, width, height, priorState);
			if (CountChangedPixels(previous, current) == 0u) return current;
			previous = current;
		}

		FAIL("two captures of one state never agreed: the frame does not settle");
		return {};
	}

	Image GpuTestContext::ReadbackTexture(nvrhi::ITexture* texture, uint32_t width, uint32_t height, nvrhi::ResourceStates priorState)
	{
		// The staging texture has the source's format: a copy between two images has
		// to keep one, so the conversion to bytes happens on the CPU below.
		const nvrhi::TextureDesc& sourceDescription = texture->getDesc();
		nvrhi::IDevice* device = GetDevice();
		const bool isFloatSource = sourceDescription.format == nvrhi::Format::RGBA32_FLOAT;
		const bool isByteSource = sourceDescription.format == nvrhi::Format::RGBA8_UNORM;
		// doctest refuses a compound boolean in one of its macros, so the two are
		// folded into one name first. The encoding below has a branch per format, and
		// an 8-bit target -- the post chain's Ldr and Output -- is as readable as a
		// float one.
		const bool isSupportedFormat = isFloatSource || isByteSource;
		REQUIRE_MESSAGE(isSupportedFormat, "CaptureRendererTexture reads an 8-bit or a 32-bit float image");

		nvrhi::TextureDesc stagingDesc;
		stagingDesc.setDebugName("GpuTestContextTextureReadback");
		stagingDesc.setWidth(width);
		stagingDesc.setHeight(height);
		stagingDesc.setFormat(sourceDescription.format);
		nvrhi::StagingTextureHandle staging = device->createStagingTexture(stagingDesc, nvrhi::CpuAccessMode::Read);
		REQUIRE_MESSAGE(staging != nullptr, "could not create the readback staging texture");

		{
			nvrhi::CommandListHandle commandList = device->createCommandList();
			REQUIRE_MESSAGE(commandList != nullptr, "could not create the capture command list");
			commandList->open();
			// This command list has no history of the renderer's textures, so it has
			// to say what state the image is in -- and that is the state the frame's
			// *last* pass left it in, not the state of the pass that wrote it: a frame
			// ends with the forward pass sampling the AO target at t9, and claiming any
			// other state emits a barrier whose old layout is wrong, which the
			// validation layers reject the frame for.
			commandList->beginTrackingTextureState(texture, nvrhi::TextureSubresourceSet(), priorState);
			commandList->copyTexture(staging, nvrhi::TextureSlice(), texture, nvrhi::TextureSlice());
			commandList->close();
			device->executeCommandList(commandList);
			device->waitForIdle();
		}

		size_t rowPitch = 0;
		void* mappedPixels = device->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch);
		REQUIRE_MESSAGE(mappedPixels != nullptr, "could not map the readback texture");

		Image image;
		image.Width = width;
		image.Height = height;
		image.Pixels.resize(static_cast<size_t>(width) * height * 4);
		if (mappedPixels != nullptr)
		{
			for (uint32_t row = 0; row < height; ++row)
			{
				const uint8_t* sourceRow = static_cast<const uint8_t*>(mappedPixels) + static_cast<size_t>(row) * rowPitch;
				uint8_t* destination = &image.Pixels[static_cast<size_t>(row) * width * 4];
				if (isFloatSource)
				{
					const float* sourceFloat = reinterpret_cast<const float*>(sourceRow);
					for (uint32_t column = 0; column < width; ++column)
					{
						for (uint32_t channel = 0; channel < 4; ++channel)
						{
							const float value = sourceFloat[static_cast<size_t>(column) * 4 + channel];
							destination[column * 4 + channel] = static_cast<uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
						}
					}
				}
				else
				{
					std::memcpy(destination, sourceRow, static_cast<size_t>(width) * 4);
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
			// 13 section 13.5.3 step 4: where the differences are concentrated. A
			// saturated tile is a defect in one place, which is what the whole-image
			// fraction cannot see, so it is reported even when the fraction passed.
			if (result.SaturatedTileCount > 0)
			{
				message << "; " << result.SaturatedTileCount << " of the " << compareSettings.TileSize << "x" << compareSettings.TileSize
						<< " tiles are over the local limit " << compareSettings.MaxTileDifferingFraction << " (densest "
						<< result.WorstTileDifferingFraction << " at " << result.WorstTileX << "," << result.WorstTileY << ")";
			}
		}
		FAIL_CHECK(message.str());
	}
}
