// The selection outline, docs/design/06-Renderer.md section 6.12.3: a ring drawn over
// the frame around whatever the selection covers, orange for a selected entity's own
// silhouette and yellow where only a descendant's is.
//
// What the test pins down is the two things the shader cannot be checked for by eye:
// that the ring lands *outside* the selected entity rather than over it, and that the
// mask the editor builds marks a descendant differently from the entity it belongs to.
// Both are read back from the frame's Output, which is what the user sees, so a pass
// that drew into the wrong target or in the wrong order fails here.

#include "Editor/Gizmos/SelectionOutline.h"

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
#include "Editor/Gizmos/EntityIdPass.h"
#include "Editor/Project/Project.h"
#include "Editor/Selection.h"

#include <doctest.h>
#include <glm/gtc/matrix_transform.hpp>
#include <nvrhi/nvrhi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

using Basalt::AssetHandle;
using Basalt::Entity;
using Basalt::MeshComponent;
using Basalt::Ref;
using Basalt::Result;
using Basalt::Scene;
using Basalt::TransformComponent;
using Basalt::UUID;
using Basalt::Editor::EntityIdPass;
using Basalt::Editor::Selection;
using Basalt::Editor::SelectionOutlinePass;
using Basalt::Testing::GpuTestContext;
using Basalt::Testing::Image;

namespace
{
	constexpr uint32_t FrameWidth = 200;
	constexpr uint32_t FrameHeight = 120;
	constexpr float FieldOfView = 50.0f;
	constexpr float NearClip = 0.1f;
	constexpr float FarClip = 100.0f;

	// The engine scheme is mounted at the executable directory (03 section 3.8.3, X79),
	// which is where the shader blobs live.
	bool MountEngineDirectory(Basalt::VirtualFileSystem& fileSystem)
	{
		const std::filesystem::path executableDirectory = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		return fileSystem.MountDirectory("engine", executableDirectory, false).IsOk();
	}

	// Section 6.12.3's two colours, as the frame stores them: Output is RGBA8 with
	// sRGB-encoded values, so the shader's 0.5 is 128 and the yellow's 0.8 alpha has
	// already been blended with the black the scene clears to.
	const uint8_t Orange[3] = { 255, 128, 0 };
	const uint8_t Yellow[3] = { 204, 173, 41 };

	// How many pixels of the frame are within `tolerance` of a colour. The ring is a
	// handful of pixels wide, so a count is a sturdier assertion than a coordinate:
	// the projected silhouette moves with the projection, the count does not disappear.
	size_t CountColour(const Image& image, const uint8_t colour[3], int tolerance)
	{
		size_t count = 0;
		for (size_t pixel = 0; pixel < image.Width * image.Height; ++pixel)
		{
			const uint8_t* found = &image.Pixels[pixel * 4];
			const bool near = std::abs(static_cast<int>(found[0]) - colour[0]) <= tolerance &&
				std::abs(static_cast<int>(found[1]) - colour[1]) <= tolerance &&
				std::abs(static_cast<int>(found[2]) - colour[2]) <= tolerance;
			count += near ? 1u : 0u;
		}
		return count;
	}

	glm::ivec2 PixelOf(const glm::mat4& viewProjection, glm::vec3 world)
	{
		const glm::vec4 clip = viewProjection * glm::vec4(world, 1.0f);
		const glm::vec2 ndc = glm::vec2(clip.x, clip.y) / clip.w;
		const float pixelX = (ndc.x * 0.5f + 0.5f) * static_cast<float>(FrameWidth);
		const float pixelY = (0.5f - ndc.y * 0.5f) * static_cast<float>(FrameHeight);
		return glm::ivec2(static_cast<int>(pixelX), static_cast<int>(pixelY));
	}

	uint8_t PixelAt(const Image& image, glm::ivec2 pixel)
	{
		return image.Pixels[(static_cast<size_t>(pixel.y) * image.Width + static_cast<size_t>(pixel.x)) * 4];
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: selection outline")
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
			Basalt::Editor::Project::New(gpu.GetTempDirectory() / "Project", "OutlineProject");
		if (project.IsError()) FAIL(project.GetError().Message);
		REQUIRE(project.IsOk());

		auto assets = std::make_unique<Basalt::Editor::EditorAssetManager>();
		const Result<void> assetsReady = assets->Initialize(*project.GetValue(), pool, &gpu.GetGraphicsDevice());
		if (assetsReady.IsError()) FAIL(assetsReady.GetError().Message);
		REQUIRE(assetsReady.IsOk());
		Basalt::BuiltinAssets::Register(*assets, &gpu.GetGraphicsDevice());

		// A cube in the middle of the frame, under an empty middle entity, under an empty
		// parent: neither parent has a mesh of its own, so selecting the top one outlines
		// only the cube, in yellow -- and the walk has to go two levels down to find it.
		Ref<Scene> scene = Basalt::CreateRef<Scene>("Outline");
		Entity cubeEntity = scene->CreateEntity("Cube");
		TransformComponent& cubeTransform = cubeEntity.GetOrAddComponent<TransformComponent>();
		cubeTransform.Translation = glm::vec3(0.0f, 0.0f, 0.0f);
		Basalt::MeshComponent& mesh = cubeEntity.AddComponent<Basalt::MeshComponent>();
		mesh.Mesh = AssetHandle(Basalt::BuiltinAssets::MeshCube);
		mesh.Materials = { AssetHandle(Basalt::BuiltinAssets::MaterialDefaultLit) };
		const Entity parent = scene->CreateEntity("Parent");
		const Entity middle = scene->CreateEntity("Middle");
		static_cast<void>(scene->SetParent(cubeEntity, middle));
		static_cast<void>(scene->SetParent(middle, parent));
		scene->NotifyTransformChanged(cubeEntity);
		Basalt::TransformSystem::Update(*scene);

		Basalt::SceneRendererSpecification specification;
		specification.OutputWidth = FrameWidth;
		specification.OutputHeight = FrameHeight;
		specification.DebugName = "OutlineTest";
		specification.PresentToBackbuffer = false;
		// The outline reads the entity ID buffer, so the view has to render one.
		specification.EnableEntityIdPass = true;
		Basalt::SceneRenderer renderer(gpu.GetGraphicsDevice(), *assets, specification);
		static_cast<void>(renderer.AddPassHook(Basalt::PassHookPoint::AfterPrepass, std::make_unique<EntityIdPass>()));
		SelectionOutlinePass& outline = *static_cast<SelectionOutlinePass*>(
			renderer.AddPassHook(Basalt::PassHookPoint::AfterTonemap, std::make_unique<SelectionOutlinePass>()));

		const float aspect = static_cast<float>(FrameWidth) / static_cast<float>(FrameHeight);
		const float fieldOfView = FieldOfView * 0.017453292519943295f;
		Basalt::RenderScene renderScene;
		const glm::vec3 cameraEye(0.0f, 0.0f, 6.0f);
		const glm::mat4 view = glm::lookAt(cameraEye, glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::mat4 projection = Basalt::Math::PerspectiveReversedZ(fieldOfView, aspect, NearClip, FarClip);

		// BuildRenderScene clears the frame it fills -- the camera and the post chain
		// included -- and this scene has no camera entity, so the camera is handed back
		// every frame. Without it the renderer draws with an identity one and the cube
		// fills a quarter of the frame instead of standing in it.
		const auto renderFrame = [&](const Selection& selection)
		{
			scene->BuildRenderScene(renderScene, assets.get(), FrameWidth, FrameHeight);
			renderScene.Camera.View = view;
			renderScene.Camera.Projection = projection;
			renderScene.Camera.Position = cameraEye;
			renderScene.Camera.AspectRatio = aspect;
			renderScene.Camera.VerticalFov = fieldOfView;
			renderScene.Camera.NearClip = NearClip;
			renderScene.Camera.FarClip = FarClip;
			// An empty scene is its own grey, and section 6.10.3's automatic exposure
			// settles over the first frames; a manual one keeps two frames captured apart
			// comparable.
			renderScene.PostProcess.Exposure = Basalt::ExposureMode::Manual;
			outline.Update(*scene, renderScene, selection);
			renderer.Render(renderScene);
		};
		// Each state is captured until two captures of it agree exactly: a frame read back
		// soon after a renderer is built can come back unread, and two frames captured apart
		// then differ over the whole frame, which has nothing to do with the outline.
		const auto capture = [&](const Selection& selection)
		{
			return gpu.CaptureSettledFrames([&] { renderFrame(selection); }, [&] { return renderer.GetOutput(); }, FrameWidth, FrameHeight,
				6, nvrhi::ResourceStates::RenderTarget);
		};

		const glm::ivec2 centre = PixelOf(projection * view, glm::vec3(0.0f, 0.0f, 0.0f));
		REQUIRE_MESSAGE(centre.x > 4, "the cube does not project inside the frame");
		REQUIRE_MESSAGE(centre.y > 4, "the cube does not project inside the frame");
		// The cube's half-width in pixels, from its own projection: a unit cube seen from
		// 6 m with a 50 degree field of view is a small square in the middle of the frame.
		const glm::ivec2 edge = PixelOf(projection * view, glm::vec3(0.5f, 0.0f, 0.0f));
		const int halfWidth = edge.x - centre.x;
		REQUIRE_MESSAGE(halfWidth > 6, "the cube projects to fewer pixels than the ring needs");

		// Nothing selected: the frame is drawn without a ring, and the pixel in the middle
		// of the cube is the cube's own shading.
		const Selection empty;
		const Image plain = capture(empty);
		REQUIRE_MESSAGE(plain.Width == FrameWidth, "the frame did not come back at its own width");
		REQUIRE_MESSAGE(plain.Height == FrameHeight, "the frame did not come back at its own height");
		const size_t plainOrange = CountColour(plain, Orange, 12);
		CHECK_MESSAGE(plainOrange == 0u, "a frame with nothing selected grew an outline");
		const uint8_t cubeRed = PixelAt(plain, centre);

		SUBCASE("a selected entity is ringed from outside")
		{
			Selection selected;
			selected.Select(cubeEntity.GetUUID());
			const Image ringed = capture(selected);

			// The ring: a few pixels wide, all of them orange.
			const size_t ring = CountColour(ringed, Orange, 12);
			CHECK_MESSAGE(ring > 0u, "a selected entity grew no outline");
			CHECK_MESSAGE(ring < FrameWidth * FrameHeight / 10, "the outline covered the frame rather than the silhouette");
			// Section 6.12.3: the ring is drawn *around* the selection, so the pixel under
			// the cursor keeps the entity's own shading.
			CHECK_MESSAGE(PixelAt(ringed, centre) == cubeRed, "the outline was drawn over the selected entity");
		}

		SUBCASE("a descendant of the selection is ringed in yellow")
		{
			Selection selected;
			// The empty parent, two levels above the cube: it has no silhouette of its own,
			// and neither does the entity between them, so only the cube gets a ring, and in
			// yellow.
			selected.Select(parent.GetUUID());
			const Image ringed = capture(selected);

			const size_t yellow = CountColour(ringed, Yellow, 20);
			CHECK_MESSAGE(yellow > 0u, "a descendant of the selection grew no outline");
			CHECK_MESSAGE(yellow < FrameWidth * FrameHeight / 10, "the descendant's outline covered the frame");
			CHECK_MESSAGE(CountColour(ringed, Orange, 12) == 0u, "a descendant was outlined as if it were selected");
		}

		assets->Shutdown();
		Basalt::Renderer::Shutdown();
	}
}
