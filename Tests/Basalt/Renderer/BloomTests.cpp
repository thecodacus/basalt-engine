// Bloom tests (06-Renderer.md section 6.10.2 and 13-Testing.md section 13.3.2).
//
// "Bloom: emissive glow spreads" is the whole pass in one comparison. A dark frame
// with one small emissive cube is rendered twice, once with PostProcess.Bloom off
// and once on, and the two images are compared around the cube: just outside it the
// glow has to be brighter, and far from it nothing may change.
//
// Both halves matter. The first fails a pass that ran but produced nothing, and the
// second fails one that brightened the frame uniformly -- a composite that added a
// constant, or a chain whose levels all point at the same texture, would pass the
// first half alone.
//
// The measurement is on the presented image rather than on the chain, because the
// chain is not observable from a test: the composite of section 6.10.4 step 2 is the
// only place the tonemap reads it, and the image is what a game shows.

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

	constexpr AssetHandle CubeHandle(1);
	constexpr AssetHandle DimMaterialHandle(2);
	constexpr AssetHandle GlowMaterialHandle(3);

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

	// One cube mesh, one dim material for the walls and one strongly emissive
	// material for the light source the glow comes from.
	void BuildFixture(TestAssetManager& assets, GpuTestContext& context)
	{
		BuiltinAssets::Register(assets, &context.GetGraphicsDevice());

		const BuiltinMeshData cube = BuiltinMeshes::BuildCube();
		const Ref<Mesh> cubeMesh = CreateRef<Mesh>();
		cubeMesh->SetData(cube.Positions, cube.Attributes, cube.Indices, cube.Submeshes, {});
		REQUIRE(MeshGpu::Upload(context.GetGraphicsDevice(), *cubeMesh).IsOk());
		assets.Register(cubeMesh, AssetType::Mesh, "Meshes/Cube", CubeHandle);

		const Ref<Material> dim = CreateRef<Material>();
		MaterialParameters dimParameters;
		dimParameters.BaseColor = glm::vec4(0.05f, 0.05f, 0.06f, 1.0f);
		dimParameters.Metallic = 0.0f;
		dimParameters.Roughness = 0.9f;
		dim->SetParameters(dimParameters);
		assets.Register(dim, AssetType::Material, "Materials/BloomWall", DimMaterialHandle);

		const Ref<Material> glow = CreateRef<Material>();
		MaterialParameters glowParameters;
		glowParameters.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		glowParameters.Metallic = 0.0f;
		glowParameters.Roughness = 0.9f;
		glowParameters.Emissive = glm::vec3(8.0f);
		glow->SetParameters(glowParameters);
		assets.Register(glow, AssetType::Material, "Materials/BloomGlow", GlowMaterialHandle);
	}

	// 06-Renderer.md section 6.4.4 takes the camera from the scene, and a camera
	// looks down its own -Z, so the rotation is built from the direction away from
	// where it looks.
	void AddCamera(Scene& scene, const glm::vec3& position, const glm::vec3& forward, float fieldOfView = 50.0f)
	{
		Entity camera = scene.CreateEntity("Camera");
		CameraComponent& component = camera.AddComponent<CameraComponent>();
		component.FieldOfView = fieldOfView;
		// Black: the only light in the frame is the emissive cube, so every pixel of
		// the background is a pixel the bloom chain has to put there itself.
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

	void AddCube(Scene& scene, const std::string& name, const glm::vec3& position, const glm::vec3& scale, AssetHandle material)
	{
		Entity entity = scene.CreateEntity(name);
		TransformComponent& transform = entity.GetOrAddComponent<TransformComponent>();
		transform.Translation = position;
		transform.Scale = scale;
		scene.NotifyTransformChanged(entity);

		MeshComponent& meshComponent = entity.AddComponent<MeshComponent>();
		meshComponent.Mesh = CubeHandle;
		meshComponent.Materials = { material };
	}

	// The mean luma of a rectangle of the presented image, in image coordinates with
	// the origin at the top left.
	float MeanLumaIn(const Image& image, uint32_t left, uint32_t top, uint32_t width, uint32_t height)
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
				const size_t index = (static_cast<size_t>(y) * image.Width + x) * 4;
				const float r = static_cast<float>(image.Pixels[index]) / 255.0f;
				const float g = static_cast<float>(image.Pixels[index + 1]) / 255.0f;
				const float b = static_cast<float>(image.Pixels[index + 2]) / 255.0f;
				total += static_cast<double>(0.2126f * r + 0.7152f * g + 0.0722f * b);
				++count;
			}
		}
		return count > 0 ? static_cast<float>(total / static_cast<double>(count)) : 0.0f;
	}

	// The mean luma of a square annulus around a point: the pixels whose distance to
	// the point falls in [inner, outer], measured as a Chebyshev distance so the ring
	// is a square frame rather than a disc of ragged edges.
	float MeanLumaInRing(const Image& image, uint32_t centreX, uint32_t centreY, uint32_t inner, uint32_t outer)
	{
		if (image.Pixels.empty() || outer <= inner)
		{
			return 0.0f;
		}
		double total = 0.0;
		uint32_t count = 0;
		const int left = static_cast<int>(centreX) - static_cast<int>(outer);
		const int top = static_cast<int>(centreY) - static_cast<int>(outer);
		const int span = static_cast<int>(outer) * 2 + 1;
		for (int y = 0; y < span; ++y)
		{
			for (int x = 0; x < span; ++x)
			{
				const int distance = std::max(std::abs(x - static_cast<int>(outer)), std::abs(y - static_cast<int>(outer)));
				if (distance < static_cast<int>(inner) || distance >= static_cast<int>(outer))
				{
					continue;
				}
				const int pixelX = left + x;
				const int pixelY = top + y;
				if (pixelX < 0 || pixelY < 0 || static_cast<uint32_t>(pixelX) >= image.Width ||
					static_cast<uint32_t>(pixelY) >= image.Height)
				{
					continue;
				}
				const size_t index = (static_cast<size_t>(pixelY) * image.Width + static_cast<size_t>(pixelX)) * 4;
				const float r = static_cast<float>(image.Pixels[index]) / 255.0f;
				const float g = static_cast<float>(image.Pixels[index + 1]) / 255.0f;
				const float b = static_cast<float>(image.Pixels[index + 2]) / 255.0f;
				total += static_cast<double>(0.2126f * r + 0.7152f * g + 0.0722f * b);
				++count;
			}
		}
		return count > 0 ? static_cast<float>(total / static_cast<double>(count)) : 0.0f;
	}
} // namespace

TEST_SUITE("Gpu")
{
	TEST_CASE("Bloom: emissive glow spreads")
	{
		// 13-Testing.md section 13.3.2: a dark frame with one emissive cube, rendered
		// with and without PostProcess.Bloom, and the glow is brighter just outside
		// the cube while the far frame is unchanged.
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
		// A 0.15 m emissive cube at the origin, seen from 6 m with a 50-degree lens:
		// about a dozen pixels wide, so almost the whole frame is background the chain
		// has to light up.
		AddCube(scene, "Glow", glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.15f, 0.15f, 0.15f), GlowMaterialHandle);
		// A dim wall behind it, so the frame is not empty and the tonemap has something
		// of its own to show. It is 5% grey with no light at all on it and a black
		// clear colour behind, so every dark pixel of the frame is a pixel the chain has
		// to have put there itself.
		AddCube(scene, "WallBack", glm::vec3(0.0f, 0.0f, -6.0f), glm::vec3(20.0f, 12.0f, 0.5f), DimMaterialHandle);
		AddCamera(scene, glm::vec3(0.0f, 0.0f, 6.0f), glm::vec3(0.0f, 0.0f, -1.0f));

		SceneRendererSpecification specification;
		specification.DebugName = "BloomGlow";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		const auto buildRenderScene = [&](uint32_t)
		{
			RenderScene renderScene;
			Basalt::TransformSystem::Update(scene);
			scene.BuildRenderScene(renderScene, &assets, width, height);
			// No ambient light: the only light in the frame is the emissive cube, so
			// the two frames differ in the bloom term and in nothing else.
			renderScene.Environment.AmbientColor = glm::vec3(0.0f);
			return renderScene;
		};

		// One renderer serves both frames: the bloom setting travels in the RenderScene
		// a frame is built from, so the two images differ in that setting and in nothing
		// else -- the same resources, the same pipelines and the same resolution.
		//
		// Both are read back from Output, the target of pass 12, and not with
		// CaptureScene: that reads SceneColor, which the chain is written *from* and is
		// therefore the same with the pass on and off. Output is what pass 11 and pass
		// 12 leave behind, and it is what a screenshot copies.
		//
		// One frame runs first, because the resource set -- and with it Output -- is
		// created by the first Render and a capture needs its texture as an argument.
		context.CaptureScene(sceneRenderer, [&](uint32_t) { return buildRenderScene(0); }, width, height, 1);

		const Image withoutBloom = context.CaptureRendererTexture(
			sceneRenderer,
			[&](uint32_t)
			{
				RenderScene frame = buildRenderScene(0);
				frame.PostProcess.Bloom = false;
				return frame;
			},
			sceneRenderer.GetOutput(), width, height, 4, nvrhi::ResourceStates::RenderTarget);

		const Image withBloom = context.CaptureRendererTexture(
			sceneRenderer,
			[&](uint32_t)
			{
				RenderScene frame = buildRenderScene(0);
				frame.PostProcess.Bloom = true;
				// Full intensity: the composite of section 6.10.4 step 2 is a lerp towards
				// the bloom, so 1.0 gives a pixel its own glow and the difference between
				// the two images is the chain rather than 4% of it.
				frame.PostProcess.BloomIntensity = 1.0f;
				return frame;
			},
			sceneRenderer.GetOutput(), width, height, 4, nvrhi::ResourceStates::RenderTarget);

		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();

		REQUIRE(withoutBloom.Width > 0);
		REQUIRE(withBloom.Width > 0);

		// The cube sits at the origin and the camera looks straight at it from +Z, so
		// it lands in the middle of the frame. Where exactly depends on the
		// projection, so the ring is centred on the brightest pixel of the frame
		// without bloom rather than on a computed column.
		uint32_t brightestX = width / 2;
		uint32_t brightestY = height / 2;
		float brightest = -1.0f;
		for (uint32_t y = 0; y < withoutBloom.Height; y += 2)
		{
			for (uint32_t x = 0; x < withoutBloom.Width; x += 2)
			{
				const size_t index = (static_cast<size_t>(y) * withoutBloom.Width + x) * 4;
				const float luma = 0.2126f * static_cast<float>(withoutBloom.Pixels[index]) +
					0.7152f * static_cast<float>(withoutBloom.Pixels[index + 1]) +
					0.0722f * static_cast<float>(withoutBloom.Pixels[index + 2]);
				if (luma > brightest)
				{
					brightest = luma;
					brightestX = x;
					brightestY = y;
				}
			}
		}

		// Just outside the cube: the chain's finest level is half the internal
		// resolution and the six levels together reach a large fraction of the frame,
		// so a ring of 12 to 28 pixels is well inside the glow and clear of the cube's
		// own dozen pixels.
		const float nearOff = MeanLumaInRing(withoutBloom, brightestX, brightestY, 12, 28);
		const float nearOn = MeanLumaInRing(withBloom, brightestX, brightestY, 12, 28);
		CHECK_MESSAGE(nearOn > nearOff + 0.02f, std::format("the glow did not spread: off {} on {}", nearOff, nearOn));

		// Far from the cube: the top-left corner is more than 100 pixels away, which
		// the chain reaches only weakly, and the walls there are dark in both frames.
		// A composite that brightened the frame by a constant, or that sampled one
		// level everywhere, would fail here.
		const float cornerOff = MeanLumaIn(withoutBloom, 0, 0, 24, 24);
		const float cornerOn = MeanLumaIn(withBloom, 0, 0, 24, 24);
		const float cornerDifference = std::abs(cornerOn - cornerOff);
		CHECK_MESSAGE(cornerDifference < 0.02f, std::format("the bloom reached the far corner: off {} on {}", cornerOff, cornerOn));
	}

	// Section 6.10.2's chain is an average and not a gain, and that is exactly checkable:
	// on a frame that is one colour everywhere, every box average of every downsample is
	// that colour, the tent of section 6.10.2's upsample sums to one, so U(L-1) = C and
	// each step up adds another C -- U(0) = L * C, and "bloom = U(0) / L" is C. The chain
	// has to hand a uniform frame back unchanged.
	//
	// A chain that multiplied instead of averaging fails this by a factor that grows with
	// the level count -- one box whose divisor was left out makes every level four times
	// the one under it -- and it is the one failure the comparison above cannot see,
	// because that one only ever asks whether the glow got brighter, never by how much.
	//
	// The frame is the clear colour with nothing in front of it, the exposure is manual so
	// the two frames cannot drift apart, and the composite runs at full intensity: step 2
	// of section 6.10.4 is a lerp, so at 1.0 the presented image is the chain itself.
	TEST_CASE("Bloom: a uniform frame is unchanged by the chain")
	{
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
		AddCamera(scene, glm::vec3(0.0f, 0.0f, 6.0f), glm::vec3(0.0f, 0.0f, -1.0f));

		SceneRendererSpecification specification;
		specification.DebugName = "BloomUniform";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		const auto buildFrame = [&](float intensity)
		{
			RenderScene renderScene;
			Basalt::TransformSystem::Update(scene);
			scene.BuildRenderScene(renderScene, &assets, width, height);
			// Nothing in front of the clear colour: no sky, no ambient, and no entity but
			// the camera, so every pixel of the frame is the clear colour.
			renderScene.Environment.ShowSkybox = false;
			renderScene.Environment.AmbientColor = glm::vec3(0.0f);
			renderScene.Camera.ClearColor = glm::vec4(0.5f, 0.5f, 0.5f, 1.0f);
			// Manual, because a frame whose exposure adapts to its own image would make
			// the two captures differ in the exposure as well as in the bloom.
			renderScene.PostProcess.Exposure = ExposureMode::Manual;
			renderScene.PostProcess.ManualExposure = 0.0f;
			renderScene.PostProcess.Bloom = true;
			renderScene.PostProcess.BloomIntensity = intensity;
			return renderScene;
		};

		// One frame runs first: the resource set -- and with it Output -- is created by
		// the first Render, and a capture needs its texture as an argument.
		context.CaptureScene(sceneRenderer, [&](uint32_t) { return buildFrame(0.0f); }, width, height, 1);

		const Image plain = context.CaptureRendererTexture(
			sceneRenderer, [&](uint32_t) { return buildFrame(0.0f); }, sceneRenderer.GetOutput(), width, height, 4,
			nvrhi::ResourceStates::RenderTarget);
		const Image throughBloom = context.CaptureRendererTexture(
			sceneRenderer, [&](uint32_t) { return buildFrame(1.0f); }, sceneRenderer.GetOutput(), width, height, 4,
			nvrhi::ResourceStates::RenderTarget);

		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();

		REQUIRE(plain.Width > 0);
		REQUIRE(throughBloom.Width > 0);

		// The whole frame rather than a patch: a uniform frame has no interior, and the
		// chain clamps to edge, so the border taps read the same colour as the middle.
		const float reference = MeanLumaIn(plain, 0, 0, plain.Width, plain.Height);
		const float composited = MeanLumaIn(throughBloom, 0, 0, throughBloom.Width, throughBloom.Height);
		CHECK_MESSAGE(std::abs(composited - reference) < 0.02f,
			std::format("the chain did not hand back a uniform frame: {} -> {}", reference, composited));
	}
} // namespace
