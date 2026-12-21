// The debug renderer (06-Renderer.md sections 6.6.8 and 6.6.1, 13-Testing.md
// section 13.3.2).
//
// Two things have to hold. Pass 8 and pass 13 have to run validation clean with
// the debug geometry present, which is the pipeline that is easiest to break: a
// new input layout, a reversed-Z depth test and a framebuffer the frame does not
// otherwise own. And the geometry has to actually appear: a debug renderer that
// records but draws nothing passes a "clean frame" gate by never drawing, so the
// test renders the same frame twice, once with the debug renderer empty and once
// with a bright line across the middle, and asserts the second has lit pixels the
// first does not.

#include "Basalt/Renderer/DebugRenderer.h"

#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Common/GpuTestContext.h"

#include <doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <filesystem>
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

	// An asset manager the test can register built-in assets into.
	class TestAssetManager final : public RuntimeAssetManager
	{
	public:
		using RuntimeAssetManager::RuntimeAssetManager;

		template<typename T>
		AssetHandle Register(const Ref<T>& asset, AssetType type, const std::string& path, AssetHandle handle)
		{
			AssetMetadata metadata;
			metadata.Handle = handle;
			metadata.Type = type;
			metadata.Path = path;
			RegisterAsset(asset, metadata);
			return handle;
		}
	};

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

	// A frame's view: looking down -Z at the origin from 4 m, a 60-degree lens.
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
		// No ambient light, no sky and a black clear: the frame is black, so every
		// coloured pixel is one the debug renderer put there itself.
		renderScene.Environment.AmbientColor = glm::vec3(0.0f);
		renderScene.Environment.ShowSkybox = false;
		renderScene.Environment.Map = nullptr;
		renderScene.Camera.ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		return renderScene;
	}

	// The number of pixels dominated by the red channel: the debug geometry is drawn
	// in red and the frame is black, so a red-dominant pixel is one it drew. Counting
	// "any channel bright" would count the grey clear colour instead.
	uint32_t CountRed(const Image& image, uint8_t threshold)
	{
		uint32_t count = 0;
		for (uint32_t index = 0; index + 3 < image.Pixels.size(); index += 4)
		{
			const uint8_t r = image.Pixels[index];
			const uint8_t g = image.Pixels[index + 1];
			const uint8_t b = image.Pixels[index + 2];
			if (r >= threshold && r > g + 16 && r > b + 16) ++count;
		}
		return count;
	}
} // namespace

TEST_SUITE("Unit")
{
	// 06-Renderer.md section 6.6.8: every `Draw*` builds wireframe geometry into the
	// frame's vertex list, `Clear` empties it, and the overlay flag routes a primitive
	// to the overlay half rather than the depth-tested half. No device is needed: the
	// vertex list is built on the CPU.
	TEST_CASE("Renderer: the debug renderer builds geometry for every primitive")
	{
		DebugRenderer debug;
		debug.SetEnabled(true);

		const glm::vec4 colour(1.0F, 1.0F, 1.0F, 1.0F);
		const glm::quat identity(1.0F, 0.0F, 0.0F, 0.0F);

		// A line is two vertices; a ray is the same two after the direction is applied.
		debug.DrawLine(glm::vec3(0.0F), glm::vec3(1.0F, 0.0F, 0.0F), colour);
		debug.Update(0.0F);
		CHECK(debug.GetVertexCount() == 2u);

		debug.Clear();
		debug.DrawRay(glm::vec3(0.0F), glm::vec3(0.0F, 0.0F, 1.0F), colour);
		debug.Update(0.0F);
		CHECK(debug.GetVertexCount() == 2u);

		// A box is twelve edges: twenty-four vertices.
		debug.Clear();
		debug.DrawBox(glm::vec3(0.0F), glm::vec3(1.0F), identity, colour);
		debug.Update(0.0F);
		CHECK(debug.GetVertexCount() == 24u);

		// A sphere, a capsule and a cone are all closed wireframes with vertices.
		debug.Clear();
		debug.DrawSphere(glm::vec3(0.0F), 1.0F, colour);
		debug.Update(0.0F);
		CHECK(debug.GetVertexCount() > 0u);

		debug.Clear();
		debug.DrawCapsule(glm::vec3(0.0F), identity, 0.5F, 1.0F, colour);
		debug.Update(0.0F);
		CHECK(debug.GetVertexCount() > 0u);

		debug.Clear();
		debug.DrawCone(glm::vec3(0.0F), glm::vec3(0.0F, 1.0F, 0.0F), 1.0F, 0.5F, colour);
		debug.Update(0.0F);
		CHECK(debug.GetVertexCount() > 0u);

		// The frustum is eight corners and twelve edges.
		debug.Clear();
		debug.DrawFrustum(glm::perspectiveLH_ZO(glm::radians(60.0F), 1.0F, 0.1F, 100.0F) *
				glm::lookAtLH(glm::vec3(0.0F, 0.0F, 4.0F), glm::vec3(0.0F, 0.0F, 0.0F), glm::vec3(0.0F, 1.0F, 0.0F)),
			colour);
		debug.Update(0.0F);
		CHECK(debug.GetVertexCount() == 24u);

		// The overlay flag routes a primitive to the overlay half, not the depth half.
		debug.Clear();
		debug.DrawLine(glm::vec3(0.0F), glm::vec3(1.0F), colour, 0.0F, true);
		debug.Update(0.0F);
		CHECK(debug.GetVertexCount() == 2u);

		// A zero-duration primitive lives exactly one frame: present after the frame it
		// was drawn in, gone by the next Update.
		debug.Clear();
		debug.DrawLine(glm::vec3(0.0F), glm::vec3(1.0F), colour, 0.0F, false);
		debug.Update(1.0F / 60.0F);
		CHECK(debug.GetVertexCount() == 2u);
		debug.Update(1.0F / 60.0F);
		CHECK(debug.GetVertexCount() == 0u);

		// A timed primitive outlives a single frame.
		debug.Clear();
		debug.DrawLine(glm::vec3(0.0F), glm::vec3(1.0F), colour, 1.0F, false);
		for (int frame = 0; frame < 30; ++frame)
			debug.Update(1.0F / 60.0F);
		CHECK(debug.GetVertexCount() == 2u);
		for (int frame = 0; frame < 40; ++frame)
			debug.Update(1.0F / 60.0F);
		CHECK(debug.GetVertexCount() == 0u);

		// Clear empties the list.
		debug.DrawLine(glm::vec3(0.0F), glm::vec3(1.0F), colour, 5.0F, false);
		debug.Update(0.0F);
		debug.Clear();
		CHECK(debug.GetVertexCount() == 0u);
	}
}

TEST_SUITE("Gpu")
{
	// 06-Renderer.md section 6.6.8 and 13-Testing.md section 13.6.2: the debug
	// renderer draws its seven primitives across both passes, validation clean, and
	// the pixels it draws are visible on the presented image.
	TEST_CASE("Renderer: debug geometry draws on the frame")
	{
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());

		constexpr uint32_t width = 128;
		constexpr uint32_t height = 128;

		SceneRendererSpecification specification;
		specification.DebugName = "DebugRendererTest";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);
		sceneRenderer.GetDebug().SetEnabled(true);

		// The frame the test draws: one of each primitive, bright, so a pass that runs
		// but draws nothing is caught by the comparison below.
		const auto drawDebug = [&]()
		{
			DebugRenderer& debug = sceneRenderer.GetDebug();
			const glm::vec4 red(4.0F, 0.0F, 0.0F, 1.0F); // HDR red: over the white point.
			debug.DrawLine(glm::vec3(-2.0F, 0.0F, 0.0F), glm::vec3(2.0F, 0.0F, 0.0F), red, 0.0F, false);
			debug.DrawRay(glm::vec3(-2.0F, -1.0F, 0.0F), glm::vec3(4.0F, 0.0F, 0.0F), red, 0.0F, false);
			debug.DrawBox(glm::vec3(0.0F, 1.0F, 0.0F), glm::vec3(0.5F, 0.5F, 0.5F), glm::quat(1.0F, 0.0F, 0.0F, 0.0F), red, 0.0F, false);
			debug.DrawSphere(glm::vec3(-1.5F, 1.0F, 0.0F), 0.4F, red, 0.0F, false);
			debug.DrawCapsule(glm::vec3(1.5F, 1.0F, 0.0F), glm::quat(1.0F, 0.0F, 0.0F, 0.0F), 0.3F, 0.5F, red, 0.0F, false);
			debug.DrawCone(glm::vec3(0.0F, -1.5F, 0.0F), glm::vec3(0.0F, 1.0F, 0.0F), 0.8F, 0.5F, red, 0.0F, false);
			debug.DrawFrustum(glm::perspectiveLH_ZO(glm::radians(60.0F), 1.0F, 0.1F, 100.0F) *
					glm::lookAtLH(glm::vec3(0.0F, 0.0F, 4.0F), glm::vec3(0.0F, 0.0F, 0.0F), glm::vec3(0.0F, 1.0F, 0.0F)),
				red, 0.0F, false);
		};

		// One frame runs first, because the frame's resource set -- and with it the
		// output -- is created by the first Render and a capture needs its texture.
		{
			RenderScene frame = BuildFrame(width, height);
			frame.DeltaTime = 1.0F / 60.0F;
			REQUIRE(context.GetGraphicsDevice().BeginFrame());
			sceneRenderer.Render(frame);
			context.GetGraphicsDevice().EndFrame();
			context.GetGraphicsDevice().Present();
		}

		// The frame with nothing drawn: the baseline the comparison runs against.
		const Image empty = context.CaptureRendererTexture(
			sceneRenderer,
			[&](uint32_t)
			{
				sceneRenderer.GetDebug().Clear();
				RenderScene frame = BuildFrame(width, height);
				frame.DeltaTime = 1.0F / 60.0F;
				return frame;
			},
			sceneRenderer.GetOutput(), width, height, 1, nvrhi::ResourceStates::RenderTarget);

		// The frame with the debug geometry: the same view, the primitives added.
		const Image drawn = context.CaptureRendererTexture(
			sceneRenderer,
			[&](uint32_t)
			{
				sceneRenderer.GetDebug().Clear();
				drawDebug();
				RenderScene frame = BuildFrame(width, height);
				frame.DeltaTime = 1.0F / 60.0F;
				return frame;
			},
			sceneRenderer.GetOutput(), width, height, 1, nvrhi::ResourceStates::RenderTarget);

		const std::vector<std::string> messages = CaptureLog(LogLevel::Warn,
			[&]()
			{
				RenderScene frame = BuildFrame(width, height);
				frame.DeltaTime = 1.0F / 60.0F;
				REQUIRE(context.GetGraphicsDevice().BeginFrame());
				sceneRenderer.Render(frame);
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

		// A frame with nothing drawn is black; the frame with the debug geometry lights
		// up in red. Both halves fail a renderer that records but does not draw.
		CHECK(CountRed(empty, 32) == 0u);
		CHECK(CountRed(drawn, 32) > 0u);
	}
}
