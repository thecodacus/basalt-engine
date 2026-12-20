// "Exposure: adaptation" is 13-Testing.md section 13.3.2's auto-exposure case and
// the second half of section 6.10.3: a scene of one constant luminance, adapted at
// AdaptationSpeed 1.5 over five seconds of simulated time, and then manual mode.
//
// The scene is one plane that fills the frame with an emissive 0.18 grey. That is
// not a stylistic choice, it is the only frame the pass can be asserted on: section
// 6.6.2 clears SceneColor to the clear colour *divided by the exposure*, so a
// sky-less background's luminance in the buffer the histogram reads moves with the
// exposure itself, and a frame made of nothing but that background has no fixed
// point at all -- every frame the target is above the current exposure by the ratio
// 0.18 / ClearColor. Geometry is not divided, so a frame of geometry has one.
//
// The exposure is read from RendererStats::Exposure, which is the staging copy of
// ExposureBuffer[0] two frames behind, rather than from the image: the tonemap
// multiplies the frame by the same number, so the image cannot distinguish an
// exposure of 1 from one of 2 on a scene of 0.5 grey, and the spec's assertion is
// on the exposure.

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

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>

namespace
{
	using namespace Basalt;

	using Basalt::Testing::GpuTestContext;

	constexpr AssetHandle PlaneHandle(1);
	constexpr AssetHandle GreyMaterialHandle(2);

	bool MountEngineDirectory(VirtualFileSystem& fileSystem)
	{
		const std::filesystem::path exeDir = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		return fileSystem.MountDirectory("engine", exeDir, false).IsOk();
	}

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

	// One cube mesh stretched into a plane and one material that emits `emissive` grey
	// and reflects nothing.
	void BuildFixture(TestAssetManager& assets, GpuTestContext& context, float emissive = 0.18f)
	{
		BuiltinAssets::Register(assets, &context.GetGraphicsDevice());

		const BuiltinMeshData cube = BuiltinMeshes::BuildCube();
		const Ref<Mesh> cubeMesh = CreateRef<Mesh>();
		cubeMesh->SetData(cube.Positions, cube.Attributes, cube.Indices, cube.Submeshes, {});
		REQUIRE(MeshGpu::Upload(context.GetGraphicsDevice(), *cubeMesh).IsOk());
		assets.Register(cubeMesh, AssetType::Mesh, "Meshes/Cube", PlaneHandle);

		const Ref<Material> grey = CreateRef<Material>();
		MaterialParameters parameters;
		parameters.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		parameters.Metallic = 0.0f;
		parameters.Roughness = 1.0f;
		// 0.18 is the key value section 6.10.3 adapts towards, so the converged
		// exposure is 1 and the frame it exposes is the frame the scene is.
		parameters.Emissive = glm::vec3(emissive);
		grey->SetParameters(parameters);
		assets.Register(grey, AssetType::Material, "Materials/ExposureGrey", GreyMaterialHandle);
	}

	void AddCamera(Scene& scene, const glm::vec3& position, const glm::vec3& forward)
	{
		Entity camera = scene.CreateEntity("Camera");
		CameraComponent& component = camera.AddComponent<CameraComponent>();
		component.FieldOfView = 50.0f;
		// Black, so that whatever the clear contributes is nothing and the frame the
		// histogram sees is the plane alone.
		component.ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);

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

	// Which bin of section 6.10.3's histogram a luminance lands in, on the CPU: bin 0
	// below the floor, otherwise 1 + floor(saturate((log2(l) + 10) / 30) * 254). The
	// test needs it because a frame of one constant luminance fills exactly one bin,
	// and the exposure the adaptation settles on is that bin's centre.
	float ExpectedBin(float luminance)
	{
		if (luminance < 9.765625e-07f)
		{
			return 0.0f;
		}
		const float scaled = std::clamp((std::log2(luminance) + 10.0f) / 30.0f, 0.0f, 1.0f);
		return 1.0f + std::floor(scaled * 254.0f);
	}

	// The exposure the renderer last read back, i.e. ExposureBuffer[0] of two frames
	// ago (section 6.15's read-back lag).
	float ExposureOf(const SceneRenderer& renderer)
	{
		return renderer.GetStats().Exposure;
	}
} // namespace

TEST_SUITE("Gpu")
{
	TEST_CASE("Exposure: adaptation")
	{
		// 13-Testing.md section 13.3.2: a constant 0.18-luminance scene, auto exposure
		// at AdaptationSpeed 1.5, five seconds of simulated time; then manual mode.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());
		BuildFixture(assets, context);

		constexpr uint32_t width = 320;
		constexpr uint32_t height = 180;

		Scene scene;
		// A 40 x 40 m plane 4 m from a 50-degree lens: every pixel of the frame is
		// one surface at one luminance, which is what makes the average log luminance
		// one number rather than a distribution.
		Entity plane = scene.CreateEntity("Plane");
		TransformComponent& planeTransform = plane.GetOrAddComponent<TransformComponent>();
		planeTransform.Translation = glm::vec3(0.0f, 0.0f, 0.0f);
		planeTransform.Scale = glm::vec3(40.0f, 40.0f, 0.2f);
		scene.NotifyTransformChanged(plane);
		MeshComponent& planeMesh = plane.AddComponent<MeshComponent>();
		planeMesh.Mesh = PlaneHandle;
		planeMesh.Materials = { GreyMaterialHandle };
		AddCamera(scene, glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f, 0.0f, -1.0f));

		SceneRendererSpecification specification;
		specification.DebugName = "ExposureAdaptation";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		// Section 6.10.3's adaptation is driven by RenderScene::DeltaTime, so the test
		// sets the simulated time itself: 300 frames of 1/60 s are the five seconds the
		// row asks for, and the run takes milliseconds rather than five seconds.
		constexpr float kDeltaTime = 1.0f / 60.0f;

		const auto buildAutoScene = [&](uint32_t frame)
		{
			RenderScene renderScene;
			Basalt::TransformSystem::Update(scene);
			scene.BuildRenderScene(renderScene, &assets, width, height);
			renderScene.DeltaTime = kDeltaTime;
			renderScene.PostProcess.Exposure = ExposureMode::Auto;
			renderScene.PostProcess.AdaptationSpeed = 1.5f;
			// The first frame snaps (section 6.10.3), the rest adapt from it.
			renderScene.ResetTemporalState = frame == 1;
			return renderScene;
		};

		// 300 frames: one to snap and 299 to adapt, which is 4.98 s of simulated time.
		context.CaptureScene(sceneRenderer, buildAutoScene, width, height, 300);

		const float adapted = ExposureOf(sceneRenderer);
		printf("exposure after 5 s: %f\n", static_cast<double>(adapted));
		fflush(stdout);
		// One bin of quantisation is worth about 1.8% at this luminance -- the frame
		// is one 0.18 patch, so the histogram is a single bin whose centre is
		// log2(0.18) rounded to a 30/254 grid step -- which is why the row's tolerance
		// is 2% and not a rounding error.
		CHECK(std::abs(adapted - 1.0f) < 0.02f);

		// A pass that never wrote anything leaves the neutral 1, which is inside that
		// tolerance, so the frame also has to have moved off it. The value it moves to
		// is derived here from the scene's own input rather than remembered: the whole
		// frame is one patch, so it fills one bin of section 6.10.3's histogram and
		// the average log luminance is that bin's centre.
		const float expectedBinCentre = -10.0f + ((ExpectedBin(0.18f) - 1.0f + 0.5f) / 254.0f) * 30.0f;
		const float expectedExposure = std::exp2(std::log2(0.18f) - expectedBinCentre);
		printf("expected exposure from one bin: %f\n", static_cast<double>(expectedExposure));
		fflush(stdout);
		const bool onTheBinCentre = std::abs(adapted - expectedExposure) < 0.002f;
		CHECK_MESSAGE(onTheBinCentre, "the exposure is not where the histogram's one bin puts it");

		// Manual mode: the multiplier is exactly 2^(Compensation - Manual), with no
		// adaptation and no histogram involved.
		const auto buildManualScene = [&](uint32_t)
		{
			RenderScene renderScene;
			Basalt::TransformSystem::Update(scene);
			scene.BuildRenderScene(renderScene, &assets, width, height);
			renderScene.DeltaTime = kDeltaTime;
			renderScene.PostProcess.Exposure = ExposureMode::Manual;
			renderScene.PostProcess.ExposureCompensation = 0.5f;
			renderScene.PostProcess.ManualExposure = 1.5f;
			renderScene.ResetTemporalState = true;
			return renderScene;
		};
		context.CaptureScene(sceneRenderer, buildManualScene, width, height, 5);

		const float manual = ExposureOf(sceneRenderer);
		printf("exposure manual: %f\n", static_cast<double>(manual));
		fflush(stdout);
		// exp2(-1) is exactly 0.5 in binary floating point, so this is exact rather
		// than close: a manual exposure that is not exact has a bug in the mode.
		CHECK(manual == 0.5f);

		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();
	}

	// The case above cannot see an adaptation that never ran: a frame of exactly the
	// key value is the one frame whose correct exposure *is* 1, so "converged to the
	// histogram" and "stuck on the buffer's initial {1, 0, 0, 0}" are the same number.
	// This one emits 1.0 instead, where the two answers are 0.18 and 1.0, so a pass
	// that writes nothing at all fails here.
	TEST_CASE("Exposure: a frame brighter than the key value is exposed down")
	{
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());
		BuildFixture(assets, context, /*emissive =*/1.0f);

		constexpr uint32_t width = 320;
		constexpr uint32_t height = 180;

		Scene scene;
		Entity plane = scene.CreateEntity("Plane");
		TransformComponent& planeTransform = plane.GetOrAddComponent<TransformComponent>();
		planeTransform.Translation = glm::vec3(0.0f, 0.0f, 0.0f);
		planeTransform.Scale = glm::vec3(40.0f, 40.0f, 0.2f);
		scene.NotifyTransformChanged(plane);
		MeshComponent& planeMesh = plane.AddComponent<MeshComponent>();
		planeMesh.Mesh = PlaneHandle;
		planeMesh.Materials = { GreyMaterialHandle };
		AddCamera(scene, glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f, 0.0f, -1.0f));

		SceneRendererSpecification specification;
		specification.DebugName = "ExposureDown";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		const auto buildScene = [&](uint32_t frame)
		{
			RenderScene renderScene;
			Basalt::TransformSystem::Update(scene);
			scene.BuildRenderScene(renderScene, &assets, width, height);
			renderScene.DeltaTime = 1.0f / 60.0f;
			renderScene.PostProcess.Exposure = ExposureMode::Auto;
			renderScene.PostProcess.AdaptationSpeed = 1.5f;
			renderScene.ResetTemporalState = frame == 1;
			return renderScene;
		};

		context.CaptureScene(sceneRenderer, buildScene, width, height, 300);

		const float adapted = ExposureOf(sceneRenderer);
		printf("exposure of a 1.0 frame: %f\n", static_cast<double>(adapted));
		fflush(stdout);

		// One constant luminance fills one bin, and the adaptation settles on that
		// bin's centre: exp2(log2(0.18) - centre(1.0)) = 0.183.
		const float binCentre = -10.0f + ((ExpectedBin(1.0f) - 1.0f + 0.5f) / 254.0f) * 30.0f;
		const float expected = std::exp2(std::log2(0.18f) - binCentre);
		printf("expected: %f\n", static_cast<double>(expected));
		fflush(stdout);

		CHECK_MESSAGE(adapted < 0.5f,
			"the exposure of a frame 5.5x brighter than the key value is " << adapted << ", so the adaptation never left the initial 1");
		CHECK_MESSAGE(
			std::abs(adapted - expected) < 0.01f, "the exposure is " << adapted << ", not the " << expected << " of the histogram");

		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();
	}

	// The exposure the pass writes is read back through a staging buffer with two
	// frames in flight, and only the slot of the frame in flight is fenced: the one
	// the frame before it wrote. A read-back counter that picked the slot on its own
	// mapped the busy slot on half the frames -- and, before any frame had written
	// either, a slot no frame had ever filled. The renderer then divided the frame by
	// what that memory held: 1.5e-05 in practice, which section 6.6.2's clear turns
	// into a black frame with a bloomed cube in it. The viewport capture test met
	// that on a loaded machine and could not say why.
	TEST_CASE("Exposure: the read-back reads a copy that has landed")
	{
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());
		BuildFixture(assets, context);

		constexpr uint32_t width = 320;
		constexpr uint32_t height = 180;

		Scene scene;
		Entity plane = scene.CreateEntity("Plane");
		TransformComponent& planeTransform = plane.GetOrAddComponent<TransformComponent>();
		planeTransform.Translation = glm::vec3(0.0f, 0.0f, 0.0f);
		planeTransform.Scale = glm::vec3(40.0f, 40.0f, 0.2f);
		scene.NotifyTransformChanged(plane);
		MeshComponent& planeMesh = plane.AddComponent<MeshComponent>();
		planeMesh.Mesh = PlaneHandle;
		planeMesh.Materials = { GreyMaterialHandle };
		AddCamera(scene, glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f, 0.0f, -1.0f));

		SceneRendererSpecification specification;
		specification.DebugName = "ExposureReadBack";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		const auto buildScene = [&](uint32_t frame)
		{
			RenderScene renderScene;
			Basalt::TransformSystem::Update(scene);
			scene.BuildRenderScene(renderScene, &assets, width, height);
			renderScene.DeltaTime = 1.0f / 60.0f;
			renderScene.PostProcess.Exposure = ExposureMode::Auto;
			renderScene.PostProcess.AdaptationSpeed = 1.5f;
			renderScene.ResetTemporalState = frame == 1;
			return renderScene;
		};

		// GraphicsDevice::FramesInFlight frames have to go by before any copy has
		// been fenced, and the stats keep their neutral 1 until then: reading a
		// staging buffer no frame has written is how a frame comes out black.
		for (uint32_t frame = 1; frame <= GraphicsDevice::FramesInFlight; ++frame)
		{
			context.CaptureScene(sceneRenderer, buildScene, width, height, 1);
			CHECK_MESSAGE(ExposureOf(sceneRenderer) == 1.0f,
				"frame " << frame << " took its exposure from a copy that had not landed: " << ExposureOf(sceneRenderer));
		}

		// And once copies have landed the read-back still works: the same 0.18 patch
		// as the adaptation case, converging on the same bin centre.
		context.CaptureScene(sceneRenderer, buildScene, width, height, 300);
		const float adapted = ExposureOf(sceneRenderer);
		const float binCentre = -10.0f + ((ExpectedBin(0.18f) - 1.0f + 0.5f) / 254.0f) * 30.0f;
		const float expected = std::exp2(std::log2(0.18f) - binCentre);
		CHECK_MESSAGE(
			std::abs(adapted - expected) < 0.01f, "the exposure is " << adapted << ", not the " << expected << " of the histogram");

		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();
	}
}
