// Tests for 06-Renderer.md section 6.13.3's overlay renderer and section 13.6's
// coverage rules: pass 13 draws the frame's overlay quads over the finished image,
// with no depth, and the pixels it draws are visible on the presented output.

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/FontBaker.h"
#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/OverlayRenderer.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Renderer/TextureGpu.h"
#include "Common/GpuTestContext.h"

#include <doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <string>
#include <vector>

using namespace Basalt;

using Basalt::Testing::GpuTestContext;
using Basalt::Testing::Image;

namespace
{
	bool MountEngineDirectory(VirtualFileSystem& fileSystem)
	{
		const std::filesystem::path exeDir = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		return fileSystem.MountDirectory("engine", exeDir, false).IsOk();
	}

	// Every record logged at Warn or above while `body` runs. A validation error is
	// logged, not thrown, so a test that only checks for a crash would pass on a
	// frame that drew nothing.
	std::vector<std::string> CaptureLog(LogLevel atLeast, const std::function<void()>& body)
	{
		Log::ClearRingBuffer();
		const uint64_t before = Log::GetLatestSequence();
		body();
		Log::Flush();

		std::vector<std::string> messages;
		uint64_t after = before;
		for (uint32_t guard = 0; guard < 32; ++guard)
		{
			const LogQueryResult result = Log::Query(after, atLeast, 256);
			for (const LogRecord& record : result.Records)
			{
				messages.push_back(std::format("[{}] {}", record.Tag, record.Message));
			}
			if (result.Records.empty() || result.NextSequence == 0)
			{
				break;
			}
			after = result.NextSequence;
		}
		return messages;
	}

	RenderScene BuildFrame(uint32_t width, uint32_t height)
	{
		RenderScene renderScene;
		renderScene.Camera.View = glm::lookAtLH(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		renderScene.Camera.Projection = glm::perspectiveLH_ZO(glm::radians(60.0f), 1.0f, 0.1f, 100.0f);
		renderScene.Camera.Position = { 0.0f, 0.0f, 4.0f };
		renderScene.Camera.VerticalFov = glm::radians(60.0f);
		renderScene.Camera.AspectRatio = static_cast<float>(width) / static_cast<float>(height);
		renderScene.Camera.NearClip = 0.1f;
		renderScene.Camera.FarClip = 100.0f;
		// A black frame, so every coloured pixel is one the overlay put there itself.
		renderScene.Environment.AmbientColor = glm::vec3(0.0f);
		renderScene.Environment.ShowSkybox = false;
		renderScene.Environment.Map = nullptr;
		renderScene.Camera.ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		return renderScene;
	}

	// The frame's built-in font, which BuiltinAssets::Register baked from
	// engine://Resources/Fonts. Section 4.9: it is what a TextComponent with no font
	// falls back to, so the overlay test draws with it too.
	Ref<Font> MakeFont(VirtualFileSystem& fileSystem, GraphicsDevice& device)
	{
		FontBakeSettings settings;
		const Result<std::vector<uint8_t>> source = fileSystem.ReadBytes("engine://Resources/Fonts/Inter-Regular.ttf");
		REQUIRE(source.IsOk());
		const Result<Ref<Font>> baked = BakeFont(source.GetValue(), settings, "Inter-Regular.ttf");
		REQUIRE(baked.IsOk());
		Ref<Font> font = baked.GetValue();
		// Section 6.13.1: the renderer only samples the atlas, so the bake's bytes
		// have to become a texture before any glyph can be drawn.
		const Result<void> uploaded = TextureGpu::Upload(device, *font);
		REQUIRE(uploaded.IsOk());
		REQUIRE(font->GetAtlas() != nullptr);
		return font;
	}

	// The number of pixels the overlay lit. The frame is black, so any pixel above
	// the threshold is one it drew -- whatever colour the tonemap and the transfer
	// function turned the quad's linear colour into.
	size_t CountLit(const Image& image, uint8_t threshold)
	{
		size_t count = 0;
		for (size_t index = 0; index + 3 < image.Pixels.size(); index += 4)
		{
			if (image.Pixels[index] > threshold || image.Pixels[index + 1] > threshold || image.Pixels[index + 2] > threshold) ++count;
		}
		return count;
	}

	// The same count over the part of the image at or right of a column.
	size_t CountLitRegion(const Image& image, uint8_t threshold, size_t firstColumn)
	{
		size_t count = 0;
		for (uint32_t row = 0; row < image.Height; ++row)
		{
			for (size_t column = firstColumn; column < image.Width; ++column)
			{
				const size_t index = (static_cast<size_t>(row) * image.Width + column) * 4;
				if (image.Pixels[index] > threshold || image.Pixels[index + 1] > threshold || image.Pixels[index + 2] > threshold) ++count;
			}
		}
		return count;
	}
}

TEST_SUITE("Gpu")
{
	// 06-Renderer.md section 6.13.3 and 13-Testing.md section 13.6.2: pass 13 draws
	// the overlay's rectangles and text over the finished image, validation clean, and
	// a solid rect and a glyph run both light up pixels.
	TEST_CASE("Renderer: overlay draws over the finished frame")
	{
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		RuntimeAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());

		constexpr uint32_t width = 128;
		constexpr uint32_t height = 128;
		const Ref<Font> font = MakeFont(fileSystem, context.GetGraphicsDevice());

		SceneRendererSpecification specification;
		specification.DebugName = "OverlayTest";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		// The frame's overlay: a rectangle over the left half and a line of text
		// across the middle, both in a green bright enough to survive the tonemap.
		const glm::vec4 green(0.2f, 4.0f, 0.2f, 1.0f);
		const auto drawOverlay = [&]()
		{
			OverlayRenderer& overlay = sceneRenderer.GetOverlay();
			// Through the SceneRenderer, not the overlay directly: Prepare begins the
			// frame's list, and a list begun here would be cleared before pass 13.
			sceneRenderer.BeginOverlayFrame();
			overlay.DrawRect({ 8.0f, 8.0f }, { 48.0f, 48.0f }, green);
			overlay.DrawText("Hello", { 16.0f, 80.0f }, 24.0f, green, *font, TextAlignment::Left);
		};

		// One frame runs first, because the frame's resource set -- and with it the
		// output -- is created by the first Render and a capture needs its texture.
		{
			REQUIRE(context.GetGraphicsDevice().BeginFrame());
			sceneRenderer.Render(BuildFrame(width, height));
			context.GetGraphicsDevice().EndFrame();
			context.GetGraphicsDevice().Present();
		}

		// The frame with an empty overlay: the baseline the comparison runs against.
		const Image empty = context.CaptureRendererTexture(
			sceneRenderer,
			[&](uint32_t)
			{
				sceneRenderer.BeginOverlayFrame();
				return BuildFrame(width, height);
			},
			sceneRenderer.GetOutput(), width, height, 1, nvrhi::ResourceStates::RenderTarget);

		// The frame with the overlay: the same view, the quads added.
		const Image drawn = context.CaptureRendererTexture(
			sceneRenderer,
			[&](uint32_t)
			{
				drawOverlay();
				return BuildFrame(width, height);
			},
			sceneRenderer.GetOutput(), width, height, 1, nvrhi::ResourceStates::RenderTarget);

		// Section 6.13.5: the same layout in world space -- a billboarded label at the
		// origin of a camera looking down -Z from 4 m. The overlay's rectangle sits in
		// the top-left corner, so the right-hand half of the frame can only ever be
		// lit by world-space text, which makes the capture above the baseline for it.
		RenderWorldText label;
		label.FontAsset = font.get();
		label.Text = "World";
		label.World = glm::translate(glm::mat4{ 1.0f }, glm::vec3(0.0f, 0.0f, 0.0f));
		// Half a metre a line, which at 4 m through a 60-degree lens on 128 px covers a
		// good part of the view.
		label.WorldSize = 0.5f;
		label.Color = glm::vec4(0.2f, 4.0f, 0.2f, 1.0f);

		const Image worldDrawn = context.CaptureRendererTexture(
			sceneRenderer,
			[&](uint32_t)
			{
				drawOverlay();
				RenderScene frame = BuildFrame(width, height);
				frame.WorldTexts.push_back(label);
				return frame;
			},
			sceneRenderer.GetOutput(), width, height, 1, nvrhi::ResourceStates::RenderTarget);

		const std::vector<std::string> messages = CaptureLog(LogLevel::Warn,
			[&]()
			{
				drawOverlay();
				REQUIRE(context.GetGraphicsDevice().BeginFrame());
				sceneRenderer.Render(BuildFrame(width, height));
				context.GetGraphicsDevice().EndFrame();
				context.GetGraphicsDevice().Present();
			});
		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();

		for (const std::string& message : messages)
		{
			CAPTURE(message);
			CHECK(message.find("VALIDATION") == std::string::npos);
			CHECK(message.find("VUID") == std::string::npos);
			CHECK(message.find("could not be created") == std::string::npos);
			CHECK(message.find("failed") == std::string::npos);
		}

		// Both halves fail a renderer that records but does not draw: the empty overlay
		// lights nothing, and the drawn one lights the rect and the glyphs.
		CHECK(CountLit(empty, 16) == 0u);
		CHECK(CountLit(drawn, 16) > 0u);
		// The rectangle and the five glyphs are two separate things drawn, so the
		// drawn frame is far more than one pixel and far fewer than the whole view.
		CHECK(CountLit(drawn, 16) > 200u);
		CHECK(CountLit(drawn, 16) < width * height);
		// Nothing the overlay draws reaches the right-hand half of the frame.
		CHECK(CountLitRegion(drawn, 16, width / 2u) == 0u);
		// And the world-space half: a billboarded label at the origin lights the
		// right-hand half, which the capture above leaves entirely black.
		CHECK(CountLitRegion(worldDrawn, 16, width / 2u) > 20u);
	}

	// Section 4.8: an asset whose GPU half is not there yet draws nothing and says
	// why, once, and names the asset. A frame that gets here first is the normal
	// case in an editor whose imports are still running, so the message has to be
	// the one that leads an author to the font or texture that is not ready.
	TEST_CASE("Renderer: overlay text and images from an asset with no GPU half warn once, naming it")
	{
		Testing::TestEnvironment environment;

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		// The overlay on its own: nothing here reaches a device, because a draw that
		// is dropped never gets as far as the frame's resources.
		OverlayRenderer overlay;
		overlay.BeginFrame(glm::vec2{ 128.0f, 128.0f }, 1.0f);

		// The manager has no device, which is what --null-gpu does and what an editor
		// looks like for the frames before an import finishes: the built-ins exist,
		// their GPU halves do not (sections 4.3.2 and 4.10). Their handles are the
		// built-in ones, so the test can say which asset the message has to name.
		RuntimeAssetManager assets(nullptr, &fileSystem);
		REQUIRE(assets.Initialize({}).IsOk());
		const Ref<Font> font = assets.GetAsset<Font>(AssetHandle(BuiltinAssets::FontDefault));
		REQUIRE_MESSAGE(font != nullptr, "the engine's default font is registered");
		REQUIRE_MESSAGE(font->GetAtlas() == nullptr, "and has no atlas without a device to upload one to");
		const Ref<Texture2D> texture = assets.GetAsset<Texture2D>(AssetHandle(BuiltinAssets::TextureWhite));
		REQUIRE_MESSAGE(texture != nullptr, "the white texture is registered too");
		REQUIRE_MESSAGE(texture->GetTexture() == nullptr, "and has no GPU texture either");
		const std::string fontHandle = AssetHandle(BuiltinAssets::FontDefault).ToString();
		const std::string textureHandle = AssetHandle(BuiltinAssets::TextureWhite).ToString();

		// Three frames, because the point is that it is said once and not every time.
		for (int frame = 0; frame < 3; ++frame)
		{
			overlay.BeginFrame(glm::vec2{ 128.0f, 128.0f }, 1.0f);
			overlay.DrawText("Hello", glm::vec2{ 8.0f, 8.0f }, 16.0f, glm::vec4{ 1.0f, 1.0f, 1.0f, 1.0f }, *font, TextAlignment::Left);
			overlay.DrawImage(*texture, glm::vec2{ 0.0f, 0.0f }, glm::vec2{ 8.0f, 8.0f }, glm::vec4{ 1.0f, 1.0f, 1.0f, 1.0f },
				glm::vec2{ 0.0f, 0.0f }, glm::vec2{ 1.0f, 1.0f });
		}

		int textWarnings = 0;
		std::string firstMessage;
		for (const LogRecord& record : environment.GetLogRecords(LogLevel::Warn))
		{
			if (record.Message.find("whose atlas is not uploaded yet") == std::string::npos) continue;
			if (firstMessage.empty()) firstMessage = record.Message;
			++textWarnings;
		}
		const std::string fontReported = std::format("the font is reported once and not once per frame: {}", textWarnings);
		CHECK_MESSAGE(textWarnings == 1, fontReported);
		CHECK_MESSAGE(firstMessage.find(fontHandle) != std::string::npos, std::format("and it names the font: {}", firstMessage));

		int imageWarnings = 0;
		std::string imageMessage;
		for (const LogRecord& record : environment.GetLogRecords(LogLevel::Warn))
		{
			if (record.Message.find("before its texture was uploaded") == std::string::npos) continue;
			if (imageMessage.empty()) imageMessage = record.Message;
			++imageWarnings;
		}
		const std::string textureReported = std::format("the texture is reported once and not once per frame: {}", imageWarnings);
		CHECK_MESSAGE(imageWarnings == 1, textureReported);
		CHECK_MESSAGE(imageMessage.find(textureHandle) != std::string::npos, std::format("and it names the texture: {}", imageMessage));
	}
}
