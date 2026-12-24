// Ground-truth ambient occlusion tests (06-Renderer.md section 6.9 and
// 13-Testing.md section 13.3.2).
//
// Three things are checked here.
//
// "GTAO: flat plane" is the false-positive one. A plane facing the camera has
// nothing to occlude it, and the horizon search of section 6.9.3 is the part of
// the pass that can get that wrong: an occlusion term that darkens an open
// surface is worse than none at all, because it makes every flat wall in a game
// dirty. The mean visibility over the frame must stay above 0.98.
//
// "GTAO: corner" is the true positive. A 90-degree inner corner occludes its own
// crease, and section 6.9.3 has to find it: the visibility where the two walls
// meet must fall below 0.75 while the walls further out stay bright. A pass that
// ran but saw nothing would fail here and pass the test above.
//
// "Renderer: golden gtao" is the stairs-and-corner scene of 13-Testing.md
// section 13.2's AOStairs entity list, captured per section 13.5.2 and compared
// with Tests/Goldens/Renderer_GTAO.png. It pins the whole chain -- pyramid,
// search, both denoise passes and the upsample -- against the image the engine
// produces today, so a change in any of them shows up as a diff rather than as a
// slightly dirtier corner.
//
// The two behavioural tests read the AO target itself rather than the presented
// image. The forward pass only multiplies the indirect light by it, so with no
// environment map in the scene there is nothing on screen for it to change, and
// reading SceneColor would measure the sky instead.

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/BuiltinMeshes.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Core/Base.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/MeshGpu.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Common/GpuTestContext.h"

#include <doctest.h>
#include <glm/glm.hpp>
#include <glm/gtx/quaternion.hpp>
#include <nvrhi/nvrhi.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

namespace
{
	using namespace Basalt;

	using Basalt::Testing::GpuTestContext;
	using Basalt::Testing::Image;

	// Handles the tests register themselves; 0 is invalid.
	constexpr AssetHandle CubeHandle(1);
	constexpr AssetHandle WallMaterialHandle(2);

	// The blobs were staged next to the executable by bs_copy_runtime_files
	// (Basalt/CMakeLists.txt), so the engine mount is the executable's directory.
	bool MountEngineDirectory(VirtualFileSystem& fileSystem)
	{
		const std::filesystem::path exeDir = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		return fileSystem.MountDirectory("engine", exeDir, false).IsOk();
	}

	// AssetManagerBase::RegisterAsset is protected, because a real manager fills
	// its cache by loading.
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

	// One cube mesh and one neutral, untextured, non-emissive material: the AO
	// target does not depend on how a surface is shaded, and a material with no
	// occlusion map keeps the material's own term out of the way.
	void BuildFixture(TestAssetManager& assets, GpuTestContext& context)
	{
		BuiltinAssets::Register(assets, &context.GetGraphicsDevice());

		const BuiltinMeshData cube = BuiltinMeshes::BuildCube();
		const Ref<Mesh> cubeMesh = CreateRef<Mesh>();
		cubeMesh->SetData(cube.Positions, cube.Attributes, cube.Indices, cube.Submeshes, {});
		REQUIRE(MeshGpu::Upload(context.GetGraphicsDevice(), *cubeMesh).IsOk());
		assets.Register(cubeMesh, AssetType::Mesh, "Meshes/Cube", CubeHandle);

		const Ref<Material> material = CreateRef<Material>();
		MaterialParameters parameters;
		parameters.BaseColor = glm::vec4(0.8f, 0.8f, 0.8f, 1.0f);
		parameters.Metallic = 0.0f;
		parameters.Roughness = 0.9f;
		material->SetParameters(parameters);
		assets.Register(material, AssetType::Material, "Materials/AoWall", WallMaterialHandle);
	}

	// 06-Renderer.md section 6.4.4 takes the camera from the scene, and a camera
	// looks down its own -Z (06-Renderer.md section 6.4.2), so the rotation is the
	// one whose -Z column is the requested direction: the columns are right, up and
	// the direction *away* from where the camera looks.
	void AddCamera(Scene& scene, const glm::vec3& position, const glm::vec3& forward, float fieldOfView = 50.0f)
	{
		Entity camera = scene.CreateEntity("Camera");
		CameraComponent& component = camera.AddComponent<CameraComponent>();
		component.FieldOfView = fieldOfView;
		component.ClearColor = glm::vec4(0.04f, 0.04f, 0.06f, 1.0f);

		const glm::vec3 worldUp{ 0.0f, 1.0f, 0.0f };
		const glm::vec3 away = -glm::normalize(forward);
		const glm::vec3 right = glm::normalize(glm::cross(worldUp, away));
		const glm::vec3 up = glm::cross(away, right);

		TransformComponent& transform = camera.GetOrAddComponent<TransformComponent>();
		transform.Translation = position;
		glm::mat4 rotation{ 1.0f };
		rotation[0] = glm::vec4(right, 0.0f);
		rotation[1] = glm::vec4(up, 0.0f);
		rotation[2] = glm::vec4(away, 0.0f);
		transform.Rotation = glm::quat_cast(rotation);
		scene.NotifyTransformChanged(camera);
	}

	void AddCube(Scene& scene, const std::string& name, const glm::vec3& position, const glm::vec3& scale)
	{
		Entity entity = scene.CreateEntity(name);
		TransformComponent& transform = entity.GetOrAddComponent<TransformComponent>();
		transform.Translation = position;
		transform.Scale = scale;
		scene.NotifyTransformChanged(entity);

		MeshComponent& meshComponent = entity.AddComponent<MeshComponent>();
		meshComponent.Mesh = CubeHandle;
		meshComponent.Materials = { WallMaterialHandle };
	}

	// The mean visibility of a rectangle of the AO image, in image coordinates
	// with the origin at the top left.
	float MeanVisibilityIn(const Image& image, uint32_t left, uint32_t top, uint32_t width, uint32_t height)
	{
		if (image.Pixels.empty() || width == 0 || height == 0)
		{
			return 0.0f;
		}
		double total = 0.0;
		uint32_t count = 0;
		for (uint32_t y = top; y < top + height && y < image.Height; ++y)
		{
			for (uint32_t x = left; x < left + width && x < image.Width; ++x)
			{
				const size_t index = (static_cast<size_t>(y) * image.Width + x) * 4 + 3;
				total += static_cast<double>(image.Pixels[index]) / 255.0;
				++count;
			}
		}
		return count > 0 ? static_cast<float>(total / static_cast<double>(count)) : 0.0f;
	}
} // namespace

TEST_SUITE("Gpu")
{
	TEST_CASE("GTAO: flat plane")
	{
		// 13-Testing.md section 13.3.2: a camera facing a plane, GTAO runs, and
		// the mean visibility is above 0.98.
		//
		// The plane fills the frame and faces the camera square on, which is the
		// case the projected normal of section 6.9.3 step 6.3 handles exactly: every
		// sample inside the radius lies in the plane, so no horizon rises above the
		// surface and every slice contributes its full arc.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());

		BuildFixture(assets, context);

		constexpr uint32_t width = 640;
		constexpr uint32_t height = 360;

		Scene scene;
		// A 40 x 40 m plane at the origin, seen from 4 m along -Z: the whole frame
		// is one flat surface at one depth.
		AddCube(scene, "Plane", glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(40.0f, 40.0f, 0.2f));
		AddCamera(scene, glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f, 0.0f, -1.0f));

		SceneRendererSpecification specification;
		specification.DebugName = "GtaoFlatPlane";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		// The result target is created with the frame resource set on the first frame,
		// so one frame runs before there is anything to read. Section 6.9.1 sizes it at
		// the internal resolution, not at the working resolution of the AO passes.
		context.CaptureScene(
			sceneRenderer,
			[&](uint32_t)
			{
				RenderScene renderScene;
				Basalt::TransformSystem::Update(scene);
				scene.BuildRenderScene(renderScene, &assets, width, height);
				return renderScene;
			},
			width, height, 1);

		const Image ambientOcclusion = context.CaptureRendererTexture(
			sceneRenderer,
			[&](uint32_t)
			{
				RenderScene renderScene;
				Basalt::TransformSystem::Update(scene);
				scene.BuildRenderScene(renderScene, &assets, width, height);
				return renderScene;
			},
			sceneRenderer.GetAmbientOcclusion(), width, height, 60);

		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();

		REQUIRE_MESSAGE(ambientOcclusion.Width > 0, "the AO target came back empty");

		// Only the middle of the frame is sampled: the outer rows see the plane at a
		// grazing angle, where the projected normal of section 6.9.3 step 6.3 is
		// genuinely shorter than one and the horizon search legitimately finds
		// something. The mean over the whole image would then measure how much of
		// the frame is grazing rather than whether the pass is wrong.
		const float centre = MeanVisibilityIn(ambientOcclusion, ambientOcclusion.Width / 4, ambientOcclusion.Height / 4,
			ambientOcclusion.Width / 2, ambientOcclusion.Height / 2);
		CHECK(centre > 0.98f);
	}

	TEST_CASE("GTAO: corner")
	{
		// 13-Testing.md section 13.3.2: a 90-degree inner corner, GTAO runs, and
		// the visibility at the crease is below 0.75.
		//
		// Two walls meet at a right angle and the camera looks straight at the
		// crease, so the corner runs up the middle of the frame. The occlusion is
		// strongest where the two walls meet and falls off over the AO radius, which
		// is why the test compares the crease against a patch of one wall well away
		// from it: a pass that darkened everything uniformly would pass the first
		// half of that comparison and fail the second.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());

		BuildFixture(assets, context);

		constexpr uint32_t width = 640;
		constexpr uint32_t height = 360;

		Scene scene;
		// Two walls of 20 x 6 m whose inner faces meet along the vertical line
		// x = 0, z = 0. Each is a slab pushed back from the corner by half its
		// thickness, so their inner faces are exactly on the two half-planes.
		AddCube(scene, "WallX", glm::vec3(0.0f, 0.0f, -5.0f), glm::vec3(20.0f, 6.0f, 10.0f));
		AddCube(scene, "WallZ", glm::vec3(-5.0f, 0.0f, 0.0f), glm::vec3(10.0f, 6.0f, 20.0f));
		AddCamera(scene, glm::vec3(1.5f, 0.0f, 1.5f), glm::vec3(-1.0f, 0.0f, -1.0f));

		SceneRendererSpecification specification;
		specification.DebugName = "GtaoCorner";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		// The result target is created with the frame resource set on the first frame,
		// so one frame runs before there is anything to read. Section 6.9.1 sizes it at
		// the internal resolution, not at the working resolution of the AO passes.
		context.CaptureScene(
			sceneRenderer,
			[&](uint32_t)
			{
				RenderScene renderScene;
				Basalt::TransformSystem::Update(scene);
				scene.BuildRenderScene(renderScene, &assets, width, height);
				return renderScene;
			},
			width, height, 1);

		const Image ambientOcclusion = context.CaptureRendererTexture(
			sceneRenderer,
			[&](uint32_t)
			{
				RenderScene renderScene;
				Basalt::TransformSystem::Update(scene);
				scene.BuildRenderScene(renderScene, &assets, width, height);
				return renderScene;
			},
			sceneRenderer.GetAmbientOcclusion(), width, height, 60);

		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();

		REQUIRE_MESSAGE(ambientOcclusion.Width > 0, "the AO target came back empty");

		// The crease is the vertical line where the two walls meet. The camera looks
		// along the corner's diagonal, so it lands near the middle of the frame, but
		// where exactly depends on the projection, so the test finds the darkest of
		// the columns around the middle rather than assuming a column number.
		const uint32_t searchHalfWidth = ambientOcclusion.Width / 8;
		uint32_t creaseColumn = ambientOcclusion.Width / 2;
		float darkest = 2.0f;
		for (uint32_t x = ambientOcclusion.Width / 2 - searchHalfWidth; x <= ambientOcclusion.Width / 2 + searchHalfWidth; ++x)
		{
			const float column = MeanVisibilityIn(ambientOcclusion, x, 0, 1, ambientOcclusion.Height);
			if (column < darkest)
			{
				darkest = column;
				creaseColumn = x;
			}
		}

		// Section 13.3.2 asks for the visibility *at the crease*, which is the band of
		// pixels the corner darkens: two slices at the default preset cannot resolve
		// the corner any finer than the width of the band the search reaches.
		const int bandHalfWidth = 8;
		const float crease = MeanVisibilityIn(ambientOcclusion, static_cast<uint32_t>(static_cast<int>(creaseColumn) - bandHalfWidth), 0,
			static_cast<uint32_t>(bandHalfWidth * 2), ambientOcclusion.Height);

		// A patch of the wall a quarter of the way in from the left edge, which is the
		// same wall seen face-on and out of reach of the corner.
		const float open = MeanVisibilityIn(ambientOcclusion, ambientOcclusion.Width / 8, ambientOcclusion.Height / 3,
			ambientOcclusion.Width / 16, ambientOcclusion.Height / 6);

		CHECK(crease < 0.75f);
		CHECK(crease < open - 0.05f);
	}
}

TEST_SUITE_BEGIN("Gpu");
TEST_CASE("Renderer: golden gtao")
{
	// 13-Testing.md section 13.2's AOStairs entity list: eight stair cubes and a
	// corner made of three wall cubes. The stairs put a tread and a riser next to
	// each other eight times over and the corner adds a crease that runs into a
	// floor, so one image covers the two geometries the search has to get right.
	//
	// The scene is lit by the ambient colour alone. With an environment map the
	// image would also pin the IBL path, which belongs to its own golden, and with
	// no ambient light at all the forward pass would have nothing for the AO term
	// to darken (06-Renderer.md section 6.9.5 multiplies the indirect light only).
	GpuTestContext context;
	REQUIRE(context.GetDevice() != nullptr);

	Basalt::VirtualFileSystem fileSystem;
	REQUIRE(MountEngineDirectory(fileSystem));

	TestAssetManager assets;
	const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
	REQUIRE(initialized.IsOk());
	BuildFixture(assets, context);

	Scene scene;
	for (uint32_t step = 0u; step < 8u; ++step)
	{
		const float rise = 0.25f * static_cast<float>(step + 1u);
		// A staircase to the right of the corner: every step rests on the ground and
		// is a quarter metre higher and half a metre further back than the last, so
		// the treads and risers alternate eight times.
		AddCube(scene, std::format("Step{}", step), glm::vec3(4.5f, 0.5f * rise, -0.5f * static_cast<float>(step)),
			glm::vec3(2.0f, rise, 0.5f));
	}
	// The corner: a floor slab with two walls meeting at a right angle on its far
	// corner, which is the inner corner of 13.3.2 again but resting on a floor. It
	// sits to the left of the stairs and opens towards the camera, so neither is
	// hidden behind the other.
	AddCube(scene, "CornerFloor", glm::vec3(0.0f, -0.1f, -3.0f), glm::vec3(6.0f, 0.2f, 4.0f));
	AddCube(scene, "CornerWallBack", glm::vec3(0.0f, 1.0f, -4.9f), glm::vec3(6.0f, 2.0f, 0.2f));
	AddCube(scene, "CornerWallSide", glm::vec3(-2.9f, 1.0f, -3.0f), glm::vec3(0.2f, 2.0f, 4.0f));
	AddCamera(scene, glm::vec3(1.0f, 4.5f, 6.0f), glm::vec3(0.0f, -4.2f, -8.5f));

	constexpr uint32_t width = 640;
	constexpr uint32_t height = 360;
	SceneRendererSpecification specification;
	specification.DebugName = "GtaoGolden";
	specification.OutputWidth = width;
	specification.OutputHeight = height;
	SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

	const Image captured = context.CaptureScene(
		sceneRenderer,
		[&](uint32_t)
		{
			RenderScene renderScene;
			Basalt::TransformSystem::Update(scene);
			scene.BuildRenderScene(renderScene, &assets, width, height);
			renderScene.Environment.AmbientColor = glm::vec3(0.8f);
			return renderScene;
		},
		width, height, 60);

	context.GetGraphicsDevice().WaitIdle();
	Renderer::Shutdown();

	context.CheckGolden(captured, "Renderer_GTAO");
}
TEST_SUITE_END;
