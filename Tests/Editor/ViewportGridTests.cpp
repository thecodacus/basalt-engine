// The viewport grid, docs/design/06-Renderer.md section 6.12.4: the floor the editor
// draws under a scene, with the 1 m and 10 m grids of step 4, the coloured axes of
// step 5 and the depth test of step 3 that stops it at scene geometry.
//
// What the test pins down is what the shader's own arithmetic cannot be checked for by
// eye: that the pass reaches Output at all, that the two axes come out in their two
// colours rather than in grey, and that a solid object between the camera and the plane
// hides the lines behind it. The lines' exact width is a property of `fwidth` and of
// the projection, and pinning it here would only pin the test's own camera.

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/BuiltinMeshes.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Math/Projection.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Common/GpuTestContext.h"
#include "Editor/AssetPipeline/EditorAssetManager.h"
#include "Editor/Gizmos/ViewportGridPass.h"
#include "Editor/Project/Project.h"

#include <doctest.h>
#include <glm/gtc/matrix_transform.hpp>
#include <nvrhi/nvrhi.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>

using Basalt::Entity;
using Basalt::Ref;
using Basalt::Result;
using Basalt::Scene;
using Basalt::TransformComponent;
using Basalt::Editor::ViewportGridPass;
using Basalt::Testing::CountChangedPixels;
using Basalt::Testing::GpuTestContext;
using Basalt::Testing::Image;

namespace
{
	constexpr uint32_t FrameWidth = 200;
	constexpr uint32_t FrameHeight = 120;
	constexpr float FieldOfView = 50.0f;
	constexpr float NearClip = 0.1f;
	constexpr float FarClip = 200.0f;
	// The camera looks down at the origin from six metres back, so the plane fills the
	// lower half of the frame and the horizon crosses the middle.
	const glm::vec3 CameraEye(0.0f, 2.0f, 6.0f);
	const glm::vec3 CameraTarget(0.0f, 0.0f, 0.0f);

	// The engine scheme is mounted at the executable directory (03 section 3.8.3, X79),
	// which is where the shader blobs live.
	bool MountEngineDirectory(Basalt::VirtualFileSystem& fileSystem)
	{
		const std::filesystem::path executableDirectory = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		return fileSystem.MountDirectory("engine", executableDirectory, false).IsOk();
	}

	// Whether a pixel is dominated by one channel, which is how the two axis colours of
	// section 6.12.4 step 5 are told apart from the neutral grey of everything else.
	// Channel is 0 for red and 2 for blue; the neutral grey of the rest of the grid has
	// all three within a step of each other.
	bool Dominates(const Image& image, size_t pixel, uint32_t channel, uint32_t margin)
	{
		const uint8_t* found = &image.Pixels[pixel * 4];
		const uint32_t value = found[channel];
		if (value < margin)
		{
			return false;
		}
		for (uint32_t other = 0; other < 3; ++other)
		{
			if (other == channel)
			{
				continue;
			}
			if (found[other] + margin > value)
			{
				return false;
			}
		}
		return true;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: viewport grid")
	{
		GpuTestContext gpu;
		REQUIRE_MESSAGE(gpu.GetDevice() != nullptr, "no GPU");

		Basalt::VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));
		const Result<void> initialized = Basalt::Renderer::Initialize(gpu.GetGraphicsDevice(), fileSystem);
		if (initialized.IsError()) FAIL(initialized.GetError().Message);
		REQUIRE(initialized.IsOk());

		Basalt::ThreadPool pool(2);
		const Result<Ref<Basalt::Editor::Project>> project =
			Basalt::Editor::Project::New(gpu.GetTempDirectory() / "Project", "GridProject");
		if (project.IsError()) FAIL(project.GetError().Message);
		REQUIRE(project.IsOk());

		auto assets = std::make_unique<Basalt::Editor::EditorAssetManager>();
		const Result<void> assetsReady = assets->Initialize(*project.GetValue(), pool, &gpu.GetGraphicsDevice());
		if (assetsReady.IsError()) FAIL(assetsReady.GetError().Message);
		REQUIRE(assetsReady.IsOk());
		Basalt::BuiltinAssets::Register(*assets, &gpu.GetGraphicsDevice());

		Ref<Scene> scene = Basalt::CreateRef<Scene>("Grid");
		Basalt::SceneRendererSpecification specification;
		specification.OutputWidth = FrameWidth;
		specification.OutputHeight = FrameHeight;
		specification.DebugName = "GridTest";
		specification.PresentToBackbuffer = false;
		// The grid reads the frame's depth and nothing of the entity ID pass, so this view
		// does not render one.
		specification.EnableEntityIdPass = false;
		Basalt::SceneRenderer renderer(gpu.GetGraphicsDevice(), *assets, specification);
		ViewportGridPass& grid = *static_cast<ViewportGridPass*>(
			renderer.AddPassHook(Basalt::PassHookPoint::AfterTonemap, std::make_unique<ViewportGridPass>()));
		CHECK_MESSAGE(grid.IsVisible(), "a new grid starts out drawn, the way section 10.7.1's ShowGrid does");

		const float aspect = static_cast<float>(FrameWidth) / static_cast<float>(FrameHeight);
		const float fieldOfView = FieldOfView * 0.017453292519943295f;
		const glm::mat4 view = glm::lookAt(CameraEye, CameraTarget, glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::mat4 projection = Basalt::Math::PerspectiveReversedZ(fieldOfView, aspect, NearClip, FarClip);

		Basalt::RenderScene renderScene;
		// BuildRenderScene clears the frame it fills, the camera and the post chain
		// included, and this scene has no camera entity: both are therefore handed back
		// every frame, or the renderer draws with an identity camera.
		const auto renderFrame = [&]()
		{
			scene->BuildRenderScene(renderScene, assets.get(), FrameWidth, FrameHeight);
			renderScene.Camera.View = view;
			renderScene.Camera.Projection = projection;
			renderScene.Camera.Position = CameraEye;
			renderScene.Camera.AspectRatio = aspect;
			renderScene.Camera.VerticalFov = fieldOfView;
			renderScene.Camera.NearClip = NearClip;
			renderScene.Camera.FarClip = FarClip;
			// An empty scene is its own grey, and the automatic exposure of section 6.10.3
			// settles over the first frames: two frames captured apart would then differ
			// everywhere, which is exactly the difference the test reads the grid from.
			renderScene.PostProcess.Exposure = Basalt::ExposureMode::Manual;
			renderer.Render(renderScene);
		};
		// Each state is captured until two captures of it agree exactly: a frame read back
		// soon after a renderer is built can come back unread, and two frames captured apart
		// then differ over the whole frame, which is the difference this test reads the grid
		// from.
		const auto capture = [&]()
		{
			return gpu.CaptureSettledFrames(
				renderFrame, [&] { return renderer.GetOutput(); }, FrameWidth, FrameHeight, 6, nvrhi::ResourceStates::RenderTarget);
		};

		grid.SetVisible(false);
		const Image withoutGrid = capture();
		REQUIRE_MESSAGE(withoutGrid.Width == FrameWidth, "the frame did not come back at its own width");
		REQUIRE_MESSAGE(withoutGrid.Height == FrameHeight, "the frame did not come back at its own height");

		grid.SetVisible(true);
		const Image withGrid = capture();
		const size_t changed = CountChangedPixels(withoutGrid, withGrid);
		SUBCASE("the two axes are coloured")
		{
			// Section 6.12.4 step 5. The camera sits on the z axis, so the z axis runs up
			// the middle of the frame in blue and the x axis crosses it in red; the rest of
			// the grid is grey. The colours are given in sRGB and the frame is sRGB-encoded,
			// so the 1 m grid's 0.35 alpha over black lands near a third of each channel.
			size_t red = 0;
			size_t blue = 0;
			for (size_t pixel = 0; pixel < withGrid.Width * withGrid.Height; ++pixel)
			{
				red += Dominates(withGrid, pixel, 0, 40) ? 1u : 0u;
				blue += Dominates(withGrid, pixel, 2, 40) ? 1u : 0u;
			}
			CHECK_MESSAGE(red > 0u, "the x axis was not drawn in red");
			CHECK_MESSAGE(blue > 0u, "the z axis was not drawn in blue");
			// Grey dominates the frame's lines: both axes together are two of the plane's
			// many lines, so a frame that was all one colour would fail here too.
			CHECK_MESSAGE(red + blue < changed, "every drawn pixel was an axis pixel");
		}

		SUBCASE("the grid stops at scene geometry")
		{
			// A cube standing on the plane, between the camera and the ground behind it:
			// step 3's depth test discards those pixels, so the frame is the cube's own
			// shading with and without the grid. Both frames are captured here rather than
			// reused from above, because the cube did not exist then.
			Entity cubeEntity = scene->CreateEntity("Cube");
			TransformComponent& transform = cubeEntity.GetOrAddComponent<TransformComponent>();
			transform.Translation = glm::vec3(0.0f, 0.5f, 0.0f);
			Basalt::MeshComponent& mesh = cubeEntity.AddComponent<Basalt::MeshComponent>();
			mesh.Mesh = Basalt::AssetHandle(Basalt::BuiltinAssets::MeshCube);
			mesh.Materials = { Basalt::AssetHandle(Basalt::BuiltinAssets::MaterialDefaultLit) };
			Basalt::TransformSystem::Update(*scene);

			grid.SetVisible(false);
			const Image beforeCube = capture();
			grid.SetVisible(true);
			const Image afterCube = capture();

			const glm::vec4 clip = projection * view * glm::vec4(0.0f, 0.5f, 0.0f, 1.0f);
			const glm::vec2 ndc = glm::vec2(clip.x, clip.y) / clip.w;
			const size_t pixelX = static_cast<size_t>((ndc.x * 0.5f + 0.5f) * static_cast<float>(FrameWidth));
			const size_t pixelY = static_cast<size_t>((0.5f - ndc.y * 0.5f) * static_cast<float>(FrameHeight));
			REQUIRE_MESSAGE(pixelX > 2, "the cube does not project inside the frame");
			REQUIRE_MESSAGE(pixelY > 2, "the cube does not project inside the frame");
			REQUIRE_MESSAGE(pixelX + 2 < FrameWidth, "the cube does not project inside the frame");
			REQUIRE_MESSAGE(pixelY + 2 < FrameHeight, "the cube does not project inside the frame");

			for (size_t row = 0; row < 5; ++row)
			{
				for (size_t column = 0; column < 5; ++column)
				{
					const size_t offset = ((pixelY + row) * FrameWidth + (pixelX + column)) * 4;
					const bool same = beforeCube.Pixels[offset] == afterCube.Pixels[offset] &&
						beforeCube.Pixels[offset + 1] == afterCube.Pixels[offset + 1] &&
						beforeCube.Pixels[offset + 2] == afterCube.Pixels[offset + 2];
					CHECK_MESSAGE(same, "the grid was drawn over geometry standing in front of it");
				}
			}

			// And the rest of the frame is still drawn, so the check above is not passing
			// because the cube's arrival stopped the grid entirely.
			CHECK_MESSAGE(CountChangedPixels(beforeCube, afterCube) > 0u, "the cube hid the whole grid");
		}

		assets->Shutdown();
		Basalt::Renderer::Shutdown();
	}
}
