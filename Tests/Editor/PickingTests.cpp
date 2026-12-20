// Click picking, docs/design/06-Renderer.md section 6.12: the entity ID pass writes one
// PickId per texel and the picker reads the texel under the cursor back instead of
// tracing a ray against the triangles.
//
// The test is the row "Picking" of 13-Testing.md: three cubes with known UUIDs, and a
// background pixel. What it pins down is the whole path -- the pass draws the scene's
// batches with the pass's own depth state, the PickId of each instance reaches the pixel
// of that instance, and the picker turns the value into the entity the frame's
// PickIdToEntity table names.
//
// The three cubes sit on one horizontal line through the middle of the frame, so their
// pixels share a row and the assertions do not depend on which way up the ID buffer's
// rows are. Their columns are computed from the same view-projection the frame was
// rendered with.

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
#include "Editor/Gizmos/EntityPicker.h"

#include <doctest.h>
#include <glm/gtc/matrix_transform.hpp>
#include <nvrhi/nvrhi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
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
using Basalt::Editor::EntityPicker;
using Basalt::Testing::GpuTestContext;

namespace
{
	constexpr uint32_t FrameWidth = 160;
	constexpr uint32_t FrameHeight = 90;
	constexpr float FieldOfView = 50.0f;
	constexpr float NearClip = 0.1f;
	constexpr float FarClip = 100.0f;

	// The three cubes, left to right, on the line through the middle of the frame.
	const std::array<glm::vec3, 3> CubePositions{
		glm::vec3(-2.0f, 0.0f, 0.0f),
		glm::vec3(0.0f, 0.0f, 0.0f),
		glm::vec3(2.0f, 0.0f, 0.0f),
	};

	// One frame of the protocol of 06-Renderer.md section 6.2.7, which is what every
	// frame of a running game goes through and what GpuTestContext's own helpers do.
	//
	// Rendering without it is not a shorter frame, it is an unthrottled one: BeginFrame
	// is the step that waits on the fence, so a test that only calls Render submits as
	// many frames as the CPU can record. The volatile constant buffers of section
	// 6.4.7 are sized for two frames in flight, and NVRHI says so when that stops being
	// true -- which is exactly what happened here, on GTAOConstants, once this test had
	// rendered more than two frames between fences.
	void RenderFrame(Basalt::GraphicsDevice& device, Basalt::SceneRenderer& renderer, Basalt::RenderScene& scene)
	{
		REQUIRE_MESSAGE(device.BeginFrame(), "BeginFrame failed");
		renderer.Render(scene);
		device.EndFrame();
		device.Present();
	}

	// The engine scheme is mounted at the executable directory (03 section 3.8.3, X79),
	// which is where the shader blobs live.
	bool MountEngineDirectory(Basalt::VirtualFileSystem& fileSystem)
	{
		const std::filesystem::path executableDirectory = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		return fileSystem.MountDirectory("engine", executableDirectory, false).IsOk();
	}

	// The pixel a world point lands on, in the ID buffer's own coordinates: the origin at
	// the top left, as Vulkan's viewport and ImGui's mouse both use.
	// Section 6.12.2's whole path: ask, render the frame that records the copy, and poll
	// until the picker answers. Four frames is more than the two of latency it needs, so
	// running out of them is a failure rather than a slower answer.
	std::optional<UUID> PickAt(Basalt::GraphicsDevice& device, EntityPicker& picker, Basalt::SceneRenderer& renderer,
		Basalt::RenderScene& renderScene, uint32_t pixelX, uint32_t pixelY)
	{
		if (!picker.RequestPick(renderer, pixelX, pixelY))
		{
			return std::nullopt;
		}
		for (int frame = 0; frame < 4; ++frame)
		{
			RenderFrame(device, renderer, renderScene);
			if (std::optional<UUID> answer = picker.PollResult())
			{
				return answer;
			}
		}
		return std::nullopt;
	}

	glm::ivec2 PixelOf(const glm::mat4& viewProjection, glm::vec3 world)
	{
		const glm::vec4 clip = viewProjection * glm::vec4(world, 1.0f);
		REQUIRE_MESSAGE(clip.w > 0.0f, "the point is behind the camera");
		const glm::vec2 ndc = glm::vec2(clip.x, clip.y) / clip.w;
		const float pixelX = (ndc.x * 0.5f + 0.5f) * static_cast<float>(FrameWidth);
		const float pixelY = (0.5f - ndc.y * 0.5f) * static_cast<float>(FrameHeight);
		return glm::ivec2(static_cast<int>(pixelX), static_cast<int>(pixelY));
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Picking")
	{
		GpuTestContext gpu;
		REQUIRE_MESSAGE(gpu.GetDevice() != nullptr, "no GPU");

		Basalt::VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));
		const Result<void> initialized = Basalt::Renderer::Initialize(gpu.GetGraphicsDevice(), fileSystem);
		if (initialized.IsError()) FAIL(initialized.GetError().Message);
		REQUIRE(initialized.IsOk());

		Basalt::ThreadPool pool(2);
		const Result<Basalt::Ref<Basalt::Editor::Project>> project =
			Basalt::Editor::Project::New(gpu.GetTempDirectory() / "Project", "PickingProject");
		if (project.IsError()) FAIL(project.GetError().Message);
		REQUIRE(project.IsOk());

		auto assets = std::make_unique<Basalt::Editor::EditorAssetManager>();
		const Result<void> initialised = assets->Initialize(*project.GetValue(), pool, &gpu.GetGraphicsDevice());
		if (initialised.IsError()) FAIL(initialised.GetError().Message);
		REQUIRE(initialised.IsOk());
		Basalt::BuiltinAssets::Register(*assets, &gpu.GetGraphicsDevice());

		Ref<Scene> scene = Basalt::CreateRef<Scene>("Picking");
		std::array<UUID, 3> cubes;
		for (size_t index = 0; index < CubePositions.size(); ++index)
		{
			Entity cube = scene->CreateEntity("Cube" + std::to_string(index));
			cubes[index] = cube.GetUUID();
			TransformComponent& transform = cube.GetOrAddComponent<TransformComponent>();
			transform.Translation = CubePositions[index];
			MeshComponent& mesh = cube.AddComponent<MeshComponent>();
			mesh.Mesh = AssetHandle(Basalt::BuiltinAssets::MeshCube);
			mesh.Materials = { AssetHandle(Basalt::BuiltinAssets::MaterialDefaultLit) };
			scene->NotifyTransformChanged(cube);
		}
		Basalt::TransformSystem::Update(*scene);

		// Section 6.12.1: the editor's view renders an entity ID buffer, and the pass that
		// fills it is the editor's own, registered at the point of the frame after the
		// prepass.
		Basalt::SceneRendererSpecification specification;
		specification.OutputWidth = FrameWidth;
		specification.OutputHeight = FrameHeight;
		specification.DebugName = "PickingTest";
		specification.PresentToBackbuffer = false;
		specification.EnableEntityIdPass = true;
		Basalt::SceneRenderer renderer(gpu.GetGraphicsDevice(), *assets, specification);
		static_cast<void>(renderer.AddPassHook(Basalt::PassHookPoint::AfterPrepass, std::make_unique<EntityIdPass>()));

		Basalt::RenderScene renderScene;
		scene->BuildRenderScene(renderScene, assets.get(), FrameWidth, FrameHeight);
		const float aspect = static_cast<float>(FrameWidth) / static_cast<float>(FrameHeight);
		renderScene.Camera.View = glm::lookAt(glm::vec3(0.0f, 0.0f, 6.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		renderScene.Camera.Projection = Basalt::Math::PerspectiveReversedZ(FieldOfView * 0.017453292519943295f, aspect, NearClip, FarClip);
		renderScene.Camera.Position = glm::vec3(0.0f, 0.0f, 6.0f);
		renderScene.Camera.AspectRatio = aspect;
		renderScene.Camera.VerticalFov = FieldOfView * 0.017453292519943295f;
		renderScene.Camera.NearClip = NearClip;
		renderScene.Camera.FarClip = FarClip;

		// The table the answers resolve through has to name the three cubes: an id is its
		// index in it (section 6.12.1).
		REQUIRE_MESSAGE(renderScene.PickIdToEntity.size() >= 4u, "the scene built no pick table");
		for (size_t index = 0; index < cubes.size(); ++index)
		{
			const bool named = std::find(renderScene.PickIdToEntity.begin(), renderScene.PickIdToEntity.end(), cubes[index]) !=
				renderScene.PickIdToEntity.end();
			CHECK_MESSAGE(named, "a cube is not in the frame's pick table");
		}

		const glm::mat4 viewProjection = renderScene.Camera.Projection * renderScene.Camera.View;
		const std::array<glm::ivec2, 3> pixels = [&]
		{
			std::array<glm::ivec2, 3> result;
			for (size_t index = 0; index < CubePositions.size(); ++index)
			{
				result[index] = PixelOf(viewProjection, CubePositions[index]);
			}
			return result;
		}();

		// One frame, so the frame textures exist: the entity ID target is made by the first
		// Render. Section 6.12.2's readback is a hook of its own, registered after the pass it
		// copies out of.
		RenderFrame(gpu.GetGraphicsDevice(), renderer, renderScene);
		REQUIRE_MESSAGE(renderer.GetEntityId() != nullptr, "the renderer made no entity ID target");
		EntityPicker& picker =
			*static_cast<EntityPicker*>(renderer.AddPassHook(Basalt::PassHookPoint::AfterPrepass, std::make_unique<EntityPicker>()));

		SUBCASE("every cube is picked at its own pixel")
		{
			for (size_t index = 0; index < cubes.size(); ++index)
			{
				const std::optional<UUID> picked = PickAt(gpu.GetGraphicsDevice(), picker, renderer, renderScene,
					static_cast<uint32_t>(pixels[index].x), static_cast<uint32_t>(pixels[index].y));
				// An answer is always an answer: the null UUID would mean the pixel was empty
				// space, and no pick ran out of frames.
				REQUIRE_MESSAGE(picked.has_value(), "the pick of a cube's pixel did not answer");
				CHECK_MESSAGE(*picked == cubes[index], "the pixel of a cube picked another entity");
			}
		}

		SUBCASE("a background pixel picks nothing")
		{
			// The top-left corner: no cube reaches it, and the scene has no sky.
			const std::optional<UUID> picked = PickAt(gpu.GetGraphicsDevice(), picker, renderer, renderScene, 1, 1);
			REQUIRE_MESSAGE(picked.has_value(), "the pick of a background pixel did not answer");
			// Section 6.12.2: empty space is the null UUID, and the caller clears the
			// selection on it.
			CHECK_FALSE(picked->IsValid());
		}

		SUBCASE("the answer arrives two frames after the click")
		{
			const glm::ivec2 pixel = pixels[1];
			CHECK(picker.RequestPick(renderer, static_cast<uint32_t>(pixel.x), static_cast<uint32_t>(pixel.y)));
			// Section 6.12.2: a second click while one is in flight is dropped.
			CHECK_FALSE(picker.RequestPick(renderer, static_cast<uint32_t>(pixel.x), static_cast<uint32_t>(pixel.y)));

			// The frame that records the copy is the one the click landed on, and the readback
			// costs one more frame on top of it: section 6.12.2 asks for at least two.
			RenderFrame(gpu.GetGraphicsDevice(), renderer, renderScene);
			CHECK_FALSE(picker.PollResult().has_value());
			RenderFrame(gpu.GetGraphicsDevice(), renderer, renderScene);
			const std::optional<UUID> picked = picker.PollResult();
			REQUIRE_MESSAGE(picked.has_value(), "the pick never answered");
			CHECK(*picked == cubes[1]);
			// The answer comes exactly once: the pick is no longer in flight.
			CHECK_FALSE(picker.IsPending());
		}

		SUBCASE("the synchronous path answers within the call")
		{
			// Section 6.12.2's `viewport.pick`: the caller renders nothing and gets an answer
			// out of the call, so the picker renders the frame itself.
			const glm::ivec2 pixel = pixels[2];
			const UUID picked = picker.PickImmediate(renderer, renderScene, static_cast<uint32_t>(pixel.x), static_cast<uint32_t>(pixel.y));
			CHECK_MESSAGE(picked == cubes[2], "the synchronous pick of a cube's pixel returned another entity");
			CHECK_FALSE(picker.IsPending());

			const UUID background = picker.PickImmediate(renderer, renderScene, 1, 1);
			// Section 6.12.2: UUID 0 is empty space.
			CHECK_FALSE(background.IsValid());
		}

		assets->Shutdown();
		Basalt::Renderer::Shutdown();
	}
}
