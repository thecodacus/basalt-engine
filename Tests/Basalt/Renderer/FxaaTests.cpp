// "Renderer: fxaa softens a hard edge" tests 06-Renderer.md section 6.10.7: the
// FXAA = 1 half of the anti-aliasing pass filters pixels with a visible edge and
// leaves the rest alone.
//
// The scene is the sharpest case there is -- two emissive half-planes, one at 0 and
// one at 1, meeting along a diagonal that crosses the whole frame -- so every pixel
// of that line is an aliased staircase with nothing else in the frame to distract
// the filter. The tonemapper is Linear and the exposure is 1, so the
// presented image holds those two numbers and nothing between them: any pixel with
// a value in between was written by the filter.
//
// What is measured is therefore a count. With FXAA off the pass is a bilinear copy
// at one-to-one resolution and the edge is a single-step jump, so the count is
// zero; with it on, the edge gains a ramp. The mean of the frame is compared too,
// because a filter that smeared the whole image would also produce intermediate
// pixels and would prove nothing about the edge.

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
#include <string>

namespace
{
	using namespace Basalt;

	using Basalt::Testing::GpuTestContext;
	using Basalt::Testing::Image;

	constexpr AssetHandle PlaneHandle(1);
	constexpr AssetHandle WhiteMaterialHandle(2);
	constexpr AssetHandle BlackMaterialHandle(3);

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

	// One cube mesh stretched into a plane, and two materials that emit 0 and 1 and
	// reflect nothing: a base colour of black means no light reaches the surface, so
	// a pixel of a plane is its emissive and nothing else.
	void BuildFixture(TestAssetManager& assets, GpuTestContext& context)
	{
		BuiltinAssets::Register(assets, &context.GetGraphicsDevice());

		const BuiltinMeshData cube = BuiltinMeshes::BuildCube();
		const Ref<Mesh> cubeMesh = CreateRef<Mesh>();
		cubeMesh->SetData(cube.Positions, cube.Attributes, cube.Indices, cube.Submeshes, {});
		REQUIRE(MeshGpu::Upload(context.GetGraphicsDevice(), *cubeMesh).IsOk());
		assets.Register(cubeMesh, AssetType::Mesh, "Meshes/Cube", PlaneHandle);

		const auto buildMaterial = [&](float emissive, const std::string& path, AssetHandle handle)
		{
			const Ref<Material> material = CreateRef<Material>();
			MaterialParameters parameters;
			parameters.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
			parameters.Metallic = 0.0f;
			parameters.Roughness = 1.0f;
			parameters.Emissive = glm::vec3(emissive);
			material->SetParameters(parameters);
			assets.Register(material, AssetType::Material, path, handle);
		};
		buildMaterial(1.0f, "Materials/FxaaWhite", WhiteMaterialHandle);
		buildMaterial(0.0f, "Materials/FxaaBlack", BlackMaterialHandle);
	}

	// A 50-degree lens looking straight down -Z at the plane z = 0, so the mapping
	// from the world to the frame is uniform in x and y and a line in the world is a
	// line of the same angle on the screen.
	void AddCamera(Scene& scene, const glm::vec3& position)
	{
		Entity camera = scene.CreateEntity("Camera");
		CameraComponent& component = camera.AddComponent<CameraComponent>();
		component.FieldOfView = 50.0f;
		// Black, so the background is the same number as the dark half-plane and
		// cannot be mistaken for a filtered pixel.
		component.ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);

		const glm::vec3 worldUp{ 0.0f, 1.0f, 0.0f };
		const glm::vec3 away = glm::vec3(0.0f, 0.0f, 1.0f);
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

	// One half-plane of the pair. The two are the same slab rotated by `angle` about
	// Z and pushed a slab-width apart along the rotated X, so together they cover the
	// plane in front of the camera and meet along the line through the origin at
	// `angle + 90` degrees.
	//
	// The angle is not free. FXAA finds an edge with the four diagonal neighbours, so
	// a boundary at exactly 45 degrees makes opposite pairs of them cancel: the
	// gradient is zero, no direction is found and nothing is filtered -- a weakness of
	// the method rather than of this pass. Sixty degrees is an ordinary diagonal, and
	// the frame is aliased just as hard there.
	void AddHalfPlane(Scene& scene, float side, AssetHandle material, float angleDegrees)
	{
		const float radians = glm::radians(angleDegrees);
		const glm::vec3 offsetDirection = glm::vec3(std::cos(radians), std::sin(radians), 0.0f);
		Entity half = scene.CreateEntity(side < 0.0f ? "HalfBlack" : "HalfWhite");
		TransformComponent& transform = half.GetOrAddComponent<TransformComponent>();
		transform.Translation = offsetDirection * (8.0f * side);
		transform.Rotation = glm::angleAxis(radians, glm::vec3(0.0f, 0.0f, 1.0f));
		transform.Scale = glm::vec3(16.0f, 16.0f, 0.2f);
		scene.NotifyTransformChanged(half);
		MeshComponent& mesh = half.AddComponent<MeshComponent>();
		mesh.Mesh = PlaneHandle;
		mesh.Materials = { material };
	}

	// How many pixels of the presented image hold a value between the two emissive
	// numbers: the frame's own measure of how much of it the filter has touched. The
	// band excludes the top and bottom step so the section's dither, which is worth
	// half of one, cannot count as an edge.
	uint32_t CountIntermediatePixels(const Image& image)
	{
		uint32_t count = 0;
		for (uint32_t pixel = 0; pixel < image.Width * image.Height; ++pixel)
		{
			const double value = image.Pixels[static_cast<size_t>(pixel) * 4] / 255.0;
			const bool intermediate = value > 0.031 && value < 0.969;
			count += intermediate ? 1u : 0u;
		}
		return count;
	}

	double MeanOf(const Image& image)
	{
		uint64_t total = 0;
		for (uint32_t pixel = 0; pixel < image.Width * image.Height; ++pixel)
		{
			total += image.Pixels[static_cast<size_t>(pixel) * 4];
		}
		return static_cast<double>(total) / (static_cast<double>(image.Width * image.Height) * 255.0);
	}
} // namespace

TEST_SUITE("Gpu")
{
	TEST_CASE("Renderer: fxaa softens a hard edge")
	{
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		Basalt::VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());
		BuildFixture(assets, context);

		constexpr uint32_t width = 320;
		constexpr uint32_t height = 180;

		Scene scene;
		AddHalfPlane(scene, -1.0f, BlackMaterialHandle, 30.0f);
		AddHalfPlane(scene, 1.0f, WhiteMaterialHandle, 30.0f);
		AddCamera(scene, glm::vec3(0.0f, 0.0f, 4.0f));

		SceneRendererSpecification specification;
		specification.DebugName = "FxaaEdge";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		// Section 6.10.7's pass reads Ldr and writes Output, so the picture is
		// Output, and Output does not exist until a frame has run. One frame of the
		// SceneColor capture is that frame; the capture itself is not compared, the
		// count below is what the section is about.
		auto sceneOfFrame = [&](uint32_t)
		{
			RenderScene renderScene;
			Basalt::TransformSystem::Update(scene);
			scene.BuildRenderScene(renderScene, &assets, width, height);
			renderScene.DeltaTime = 1.0f / 60.0f;
			// Linear and an exposure of one: the frame holds exactly 0 and 1, so a
			// pixel in between can only have come from the filter. Bloom and the
			// vignette are pinned off for the same reason -- both would put a value
			// between the two everywhere.
			renderScene.PostProcess.ToneMapper = TonemapperType::Linear;
			renderScene.PostProcess.Exposure = ExposureMode::Manual;
			renderScene.PostProcess.ManualExposure = 0.0f;
			renderScene.PostProcess.ExposureCompensation = 0.0f;
			renderScene.PostProcess.Bloom = false;
			renderScene.PostProcess.Vignette = 0.0f;
			renderScene.PostProcess.AmbientOcclusion = false;
			renderScene.ResetTemporalState = true;
			return renderScene;
		};

		context.CaptureScene(sceneRenderer, sceneOfFrame, width, height, 1);

		const auto captureWith = [&](AntiAliasingMode mode)
		{
			AntiAliasingMode antiAliasing = mode;
			const auto frameOf = [&](uint32_t frameNumber)
			{
				RenderScene renderScene = sceneOfFrame(frameNumber);
				renderScene.PostProcess.AA = antiAliasing;
				return renderScene;
			};
			return context.CaptureRendererTexture(
				sceneRenderer, frameOf, sceneRenderer.GetOutput(), width, height, 3, nvrhi::ResourceStates::RenderTarget);
		};

		const Image unfiltered = captureWith(AntiAliasingMode::None);
		const Image filtered = captureWith(AntiAliasingMode::FXAA);

		const bool sizesMatch = unfiltered.Width == width && unfiltered.Height == height;
		REQUIRE_MESSAGE(sizesMatch, "the presented image is not the size of the frame");

		// The scene has to be the sharp case for the count to mean anything: a frame
		// that was already smooth would show no change without the filter having
		// done its work.
		const uint32_t unfilteredCount = CountIntermediatePixels(unfiltered);
		const uint32_t filteredCount = CountIntermediatePixels(filtered);
		CHECK_MESSAGE(unfilteredCount < 64,
			std::format("the unfiltered edge is already soft ({} intermediate pixels), so it shows nothing", unfilteredCount));

		CHECK_MESSAGE(filteredCount > unfilteredCount,
			std::format("FXAA changed no pixel of the edge: {} against {} intermediate", filteredCount, unfilteredCount));

		// One ramp of a few texels along an edge of a few hundred pixels: an order
		// of magnitude more than the unfiltered frame, and far fewer than the frame,
		// which would mean the whole image had been blurred.
		const bool edgeGainedARamp = filteredCount > unfilteredCount + 64 && filteredCount < (width * height) / 4;
		CHECK_MESSAGE(edgeGainedARamp, std::format("{} of {} pixels are intermediate with FXAA on", filteredCount, width * height));

		// The frame's average has to survive the filter: the two halves of it are
		// still half bright, so the mean is where the sharp frame put it.
		const double meanShift = std::abs(MeanOf(filtered) - MeanOf(unfiltered));
		CHECK_MESSAGE(meanShift < 4.0 / 255.0, std::format("FXAA moved the mean of the frame by {} of 255", meanShift * 255.0));

		Basalt::Renderer::Shutdown();
	}
}
