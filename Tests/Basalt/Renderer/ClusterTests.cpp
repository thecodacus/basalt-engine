// Cluster light culling tests (06-Renderer.md section 6.6.4, 13-Testing.md
// section 13.6.2).
//
// "Clusters: overflow" puts 200 point lights on one spot. A cluster keeps at
// most 128 lights, so the clusters that see all of them must report the
// overflow: LightCullingCS counts them into RendererFeedback[0], the frame
// copies that to a staging buffer, and two frames later the renderer reads it
// back and warns. The test therefore checks both halves -- the counter and the
// log -- and renders enough frames for the two-frame delay to have passed.

#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Common/EngineTestArgs.h"
#include "Common/GpuTestContext.h"

#include <doctest.h>
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace
{
	using namespace Basalt;

	using Basalt::Testing::GpuTestContext;

	// 13-Testing.md section 13.6.2: 200 overlapping point lights.
	constexpr int LightCount = 200;

	bool MountEngineDirectory(VirtualFileSystem& fileSystem)
	{
		const std::filesystem::path exeDir = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		return fileSystem.MountDirectory("engine", exeDir, false).IsOk();
	}

	// Everything logged at Warn or above while `body` runs.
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
} // namespace

TEST_SUITE("Clusters")
{
	TEST_CASE("Clusters: overflow")
	{
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());

		Scene scene;
		Entity camera = scene.CreateEntity("Camera");
		camera.AddComponent<CameraComponent>();
		// Left-handed, +Z forward: the camera sits behind the origin so that the
		// origin, and the lights on it, are in front of it.
		camera.GetOrAddComponent<TransformComponent>().Translation = { 0.0f, 0.0f, -4.0f };
		scene.NotifyTransformChanged(camera);

		// All 200 lights sit on the origin, which is what the camera looks at, so
		// every cluster along the view ray sees all of them.
		for (int index = 0; index < LightCount; ++index)
		{
			Entity light = scene.CreateEntity(std::format("Light{}", index));
			light.GetOrAddComponent<TransformComponent>().Translation = { 0.0f, 0.0f, 0.0f };
			scene.NotifyTransformChanged(light);
			PointLightComponent& component = light.AddComponent<PointLightComponent>();
			component.Range = 10.0f;
			component.Intensity = 100.0f;
		}

		// No meshes: this test is about the light list, so an empty asset manager
		// is all the renderer needs.
		RuntimeAssetManager assets(&context.GetGraphicsDevice());
		SceneRendererSpecification specification;
		specification.DebugName = "ClusterOverflow";
		specification.OutputWidth = 64;
		specification.OutputHeight = 64;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		const auto drawOneFrame = [&]()
		{
			RenderScene renderScene;
			renderScene.Camera.View = glm::lookAtLH(glm::vec3(0.0f, 0.0f, -4.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
			renderScene.Camera.Projection = glm::perspectiveLH_ZO(glm::radians(60.0f), 1.0f, 0.1f, 100.0f);
			renderScene.Camera.Position = { 0.0f, 0.0f, -4.0f };
			renderScene.Camera.VerticalFov = glm::radians(60.0f);
			renderScene.Camera.AspectRatio = 1.0f;
			renderScene.Camera.NearClip = 0.1f;
			renderScene.Camera.FarClip = 100.0f;

			REQUIRE(context.GetGraphicsDevice().BeginFrame());
			Basalt::TransformSystem::Update(scene);
			scene.BuildRenderScene(renderScene, &assets, 64, 64);
			sceneRenderer.Render(renderScene);
			context.GetGraphicsDevice().EndFrame();
			context.GetGraphicsDevice().Present();
		};

		// The feedback is read two frames after the frame that wrote it
		// (section 6.6.4), so a handful of frames is needed before the counter
		// says anything. Six gives four frames of margin.
		const std::vector<std::string> messages = CaptureLog(LogLevel::Warn,
			[&]()
			{
				for (int frame = 0; frame < 6; ++frame)
				{
					drawOneFrame();
				}
			});
		context.GetGraphicsDevice().WaitIdle();

		CHECK(sceneRenderer.GetStats().Lights == LightCount);
		// The 200 lights sit at the centre of the screen, so only the clusters
		// their 10 m sphere reaches overflow: a few slices of one tile column,
		// not most of the grid. A grid-wide overflow means the AABBs are wrong.
		CHECK(sceneRenderer.GetStats().OverflowingClusters > 0);
		CHECK(sceneRenderer.GetStats().OverflowingClusters < 3456); // 16 x 9 x 24 (06 section 6.6.4)

		bool warned = false;
		for (const std::string& message : messages)
		{
			CAPTURE(message);
			if (message.find("clusters exceeded") != std::string::npos)
			{
				warned = true;
			}
		}
		CHECK(warned);

		Renderer::Shutdown();
	}
}
