// Forward lighting tests (06-Renderer.md sections 6.5, 6.6.5, 6.6.7 and
// 13-Testing.md section 13.3.2).
//
// Three things are checked here.
//
// "Renderer: mirrored mesh" is the geometric one: an entity drawn with a
// negative X scale must produce the reference image mirrored, with no missing
// faces. A mesh whose winding is not handled shows up as holes in exactly the
// mirrored copy, so the test compares the two rather than looking at either.
//
// "Renderer: golden materials" is the shading one: a grid of metal/roughness
// pairs and a row of spheres, captured per 13 section 13.5.2 and compared with
// Tests/Goldens/Renderer_Materials.png.
//
// "Renderer: golden transparency" is pass 7: overlapping blended cubes over an
// opaque backdrop, compared with Tests/Goldens/Renderer_Transparency.png. The
// golden pins the blend and the back-to-front order together, because a pass
// that drew its items front to front would composite the overlaps differently.
//
// NOTE (spec divergence): 13-Testing.md section 13.3.2 names the Khronos
// models MetalRoughSpheres, TextureTransformTest, NormalTangentMirrorTest and
// AlphaBlendModeTest for this golden. Only the editor's glTF importer can read
// them and BasaltTests deliberately does not link the editor library
// (02-RepoAndBuild.md section 2.1), so the scene is built from the built-in
// meshes instead, which cover the same surface-evaluation axes: metallic and
// roughness extremes, emissive, an unlit material, a Mask material and a
// double-sided one. The models join the scene when a renderer-side importer
// exists.

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/BuiltinMeshes.h"
#include "Basalt/Asset/EnvironmentMap.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/IblGenerator.h"
#include "Basalt/Renderer/MeshGpu.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Common/EngineTestArgs.h"
#include "Common/GpuTestContext.h"

#include <doctest.h>
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/quaternion_transform.hpp>
#include <glm/glm.hpp>
#include <glm/gtx/quaternion.hpp>
#include <nvrhi/nvrhi.h>
#include <stb_image.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace
{
	using namespace Basalt;

	using Basalt::Testing::GpuTestContext;
	using Basalt::Testing::Image;

	// Handles the tests register themselves; 1 and 2 are free (0 is invalid).
	constexpr AssetHandle SphereHandle(1);
	constexpr AssetHandle CubeHandle(2);

	// The blobs were staged next to the executable by bs_copy_runtime_files
	// (Basalt/CMakeLists.txt), so the engine mount is the executable's
	// directory.
	bool MountEngineDirectory(VirtualFileSystem& fileSystem)
	{
		const std::filesystem::path exeDir = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		return fileSystem.MountDirectory("engine", exeDir, false).IsOk();
	}

	// AssetManagerBase::RegisterAsset is protected, because a real manager
	// fills its cache by loading (the same trick the prepass test uses).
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

	// The meshes and materials both tests need, registered once. Handles are
	// fixed, so a test can name the material it wants.
	struct Fixture
	{
		AssetHandle Sphere = AssetHandle(0);
		AssetHandle Cube = AssetHandle(0);
		// One material per entry of the names below, in order.
		std::vector<AssetHandle> Materials;
	};

	enum FixtureMaterial : size_t
	{
		MirrorReference,
		MirrorMirrored,
		Metal,
		Rough,
		MetalRoughMid,
		Emissive,
		Unlit,
		Masked,
		DoubleSided,
		FixtureMaterialCount
	};

	Fixture BuildFixture(TestAssetManager& assets, GpuTestContext& context)
	{
		BuiltinAssets::Register(assets, &context.GetGraphicsDevice());

		const BuiltinMeshData sphere = BuiltinMeshes::BuildSphere();
		const Ref<Mesh> sphereMesh = CreateRef<Mesh>();
		sphereMesh->SetData(sphere.Positions, sphere.Attributes, sphere.Indices, sphere.Submeshes, {});
		REQUIRE(MeshGpu::Upload(context.GetGraphicsDevice(), *sphereMesh).IsOk());
		assets.Register(sphereMesh, AssetType::Mesh, "Meshes/Sphere", SphereHandle);

		const BuiltinMeshData cube = BuiltinMeshes::BuildCube();
		const Ref<Mesh> cubeMesh = CreateRef<Mesh>();
		cubeMesh->SetData(cube.Positions, cube.Attributes, cube.Indices, cube.Submeshes, {});
		REQUIRE(MeshGpu::Upload(context.GetGraphicsDevice(), *cubeMesh).IsOk());
		assets.Register(cubeMesh, AssetType::Mesh, "Meshes/Cube", CubeHandle);

		Fixture fixture;
		fixture.Sphere = SphereHandle;
		fixture.Cube = CubeHandle;

		// The materials of 06-Renderer.md section 6.5.2: the two extremes of
		// metal and roughness, a mid pair, an emissive surface, the Unlit branch,
		// a Mask material and a double-sided one.
		const glm::vec4 neutral{ 0.8f, 0.8f, 0.8f, 1.0f };
		for (size_t index = 0; index < FixtureMaterialCount; ++index)
		{
			const Ref<Material> material = CreateRef<Material>();
			MaterialParameters parameters;
			parameters.BaseColor = neutral;
			switch (index)
			{
				case MirrorReference:
				case MirrorMirrored:
					parameters.Metallic = 0.0f;
					parameters.Roughness = 0.5f;
					break;
				case Metal:
					parameters.Metallic = 1.0f;
					parameters.Roughness = 0.1f;
					break;
				case Rough:
					parameters.Metallic = 0.0f;
					parameters.Roughness = 1.0f;
					break;
				case MetalRoughMid:
					parameters.Metallic = 0.5f;
					parameters.Roughness = 0.5f;
					break;
				case Emissive:
					parameters.Emissive = glm::vec3(4.0f, 1.0f, 0.5f);
					parameters.EmissiveStrength = 2.0f;
					break;
				case Unlit:
					parameters.Shading = ShadingModel::Unlit;
					parameters.BaseColor = glm::vec4(0.2f, 0.6f, 0.9f, 1.0f);
					break;
				case Masked:
					parameters.Alpha = AlphaMode::Mask;
					parameters.AlphaCutoff = 0.5f;
					break;
				case DoubleSided:
					parameters.DoubleSided = true;
					parameters.Roughness = 0.35f;
					break;
				default:
					break;
			}
			material->SetParameters(parameters);

			const std::string path = "Materials/Material" + std::to_string(index);
			fixture.Materials.push_back(
				assets.Register(material, AssetType::Material, path, AssetHandle(static_cast<uint32_t>(100 + index))));
		}
		return fixture;
	}

	// 06-Renderer.md section 6.4.4 takes the camera and the lights from the
	// scene, so both tests put them in the ECS. A camera looks down its own -Z
	// and the sun is +Z of its rotation, so the direction helpers below convert
	// the desired directions into entity rotations.
	void AddCamera(Scene& scene, const glm::vec3& position, const glm::vec4& clearColor, float fieldOfView = 50.0f)
	{
		Entity camera = scene.CreateEntity("Camera");
		CameraComponent& component = camera.AddComponent<CameraComponent>();
		component.FieldOfView = fieldOfView;
		component.ClearColor = clearColor;
		camera.GetOrAddComponent<TransformComponent>().Translation = position;
		scene.NotifyTransformChanged(camera);
	}

	void AddSun(Scene& scene, const glm::vec3& directionToLight, float intensity = 1.0f)
	{
		Entity sun = scene.CreateEntity("Sun");
		DirectionalLightComponent& component = sun.AddComponent<DirectionalLightComponent>();
		component.Color = glm::vec3(1.0f, 0.97f, 0.92f);
		component.Intensity = intensity;
		// The sun's direction is +Z of the entity's rotation.
		sun.GetOrAddComponent<TransformComponent>().Rotation = glm::quatLookAtLH(directionToLight, glm::vec3(0.0f, 1.0f, 0.0f));
		scene.NotifyTransformChanged(sun);
	}

	// One Blend material of 06-Renderer.md section 6.5.1: the base colour's alpha
	// is what the pass-7 blend state uses, so the colour carries it.
	AssetHandle AddBlendMaterial(TestAssetManager& assets, const glm::vec3& baseColor, float alpha, uint32_t index)
	{
		const Ref<Material> material = CreateRef<Material>();
		MaterialParameters parameters;
		parameters.Alpha = AlphaMode::Blend;
		parameters.BaseColor = glm::vec4(baseColor, alpha);
		parameters.Metallic = 0.0f;
		parameters.Roughness = 0.4f;
		material->SetParameters(parameters);
		const AssetHandle handle = AssetHandle(300 + index);
		return assets.Register(material, AssetType::Material, "Materials/Blend" + std::to_string(index), handle);
	}

	// Adds one mesh entity with one material.
	void AddMeshEntity(Scene& scene, const std::string& name, AssetHandle mesh, AssetHandle material, const glm::vec3& position,
		const glm::vec3& scale = glm::vec3(1.0f))
	{
		Entity entity = scene.CreateEntity(name);
		TransformComponent& transform = entity.GetOrAddComponent<TransformComponent>();
		transform.Translation = position;
		transform.Scale = scale;
		scene.NotifyTransformChanged(entity);

		MeshComponent& meshComponent = entity.AddComponent<MeshComponent>();
		meshComponent.Mesh = mesh;
		meshComponent.Materials = { material };
	}
} // namespace

TEST_SUITE("Gpu")
{
	TEST_CASE("Renderer: mirrored mesh")
	{
		// 13-Testing.md section 13.3.2: an entity with scale (-1, 1, 1) and an
		// unmirrored reference, and the mirrored image is the reference mirrored
		// with no missing faces.
		//
		// For the two images to be mirror images of each other the whole scene
		// has to mirror: the geometry, the light and the camera. The camera at
		// (0, 0, 6) looking at the origin with +Y up is already invariant under
		// x -> -x, so only the light direction is negated in X. What is left to
		// differ is exactly what the test is about: a renderer that mishandles a
		// negative determinant culls the wrong faces (holes) or transforms the
		// normals with the transpose instead of the inverse transpose (wrong
		// shading), and either one breaks the mirror symmetry.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());

		const Fixture fixture = BuildFixture(assets, context);

		constexpr uint32_t width = 320;
		constexpr uint32_t height = 180;
		const glm::vec3 cameraPosition{ 0.0f, 0.0f, 6.0f };

		// The light of the reference, and its mirror under x -> -x.
		const glm::vec3 lightDirection{ 0.4f, 0.8f, 0.45f };
		const glm::vec3 mirroredLightDirection{ -lightDirection.x, lightDirection.y, lightDirection.z };

		Scene referenceScene;
		AddSun(referenceScene, lightDirection);
		AddCamera(referenceScene, cameraPosition, glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
		AddMeshEntity(referenceScene, "Cube", fixture.Cube, fixture.Materials[MirrorReference], glm::vec3(0.0f, 0.0f, 0.0f));

		Scene mirroredScene;
		AddSun(mirroredScene, mirroredLightDirection);
		AddCamera(mirroredScene, cameraPosition, glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
		AddMeshEntity(mirroredScene, "Cube", fixture.Cube, fixture.Materials[MirrorMirrored], glm::vec3(0.0f, 0.0f, 0.0f),
			glm::vec3(-1.0f, 1.0f, 1.0f));

		auto capture = [&](Scene& scene, const std::string& debugName)
		{
			SceneRendererSpecification specification;
			specification.DebugName = debugName;
			specification.OutputWidth = width;
			specification.OutputHeight = height;
			SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);
			return context.CaptureScene(
				sceneRenderer,
				[&](uint32_t)
				{
					RenderScene renderScene;
					Basalt::TransformSystem::Update(scene);
					scene.BuildRenderScene(renderScene, &assets, width, height);
					return renderScene;
				},
				width, height, 8);
		};

		const Image reference = capture(referenceScene, "MirroredMeshReference");
		const Image mirrored = capture(mirroredScene, "MirroredMeshActual");

		// A cube is centred on the camera axis, so mirroring it in X is a
		// horizontal flip of the whole image.
		uint32_t differing = 0;
		int largestChannelDifference = 0;
		uint32_t referenceCovered = 0;
		uint32_t mirroredCovered = 0;
		for (uint32_t row = 0; row < height; ++row)
		{
			for (uint32_t column = 0; column < width; ++column)
			{
				const size_t left = (static_cast<size_t>(row) * width + column) * 4;
				const size_t right = (static_cast<size_t>(row) * width + (width - 1 - column)) * 4;
				uint32_t worst = 0;
				for (uint32_t channel = 0; channel < 3; ++channel)
				{
					const int difference =
						static_cast<int>(mirrored.Pixels[left + channel]) - static_cast<int>(reference.Pixels[right + channel]);
					const uint32_t magnitude = difference < 0 ? static_cast<uint32_t>(-difference) : static_cast<uint32_t>(difference);
					worst = magnitude > worst ? magnitude : worst;
				}
				if (worst > 2)
				{
					++differing;
				}
				if (worst > static_cast<uint32_t>(largestChannelDifference))
				{
					largestChannelDifference = static_cast<int>(worst);
				}
				if (reference.Pixels[right] > 16)
				{
					++referenceCovered;
				}
				if (mirrored.Pixels[left] > 16)
				{
					++mirroredCovered;
				}
			}
		}

		CHECK_MESSAGE(differing == 0,
			"the mirrored cube differs from the flipped reference in " << differing << " of " << (width * height) << " pixels");
		CHECK_MESSAGE(largestChannelDifference <= 2, "largest channel difference is " << largestChannelDifference);

		// "No missing faces": both images cover the same amount of frame, and a
		// culled front face would show the black clear colour where the cube is.
		// The cube is lit, so "covered" is "brighter than the clear".
		CHECK(referenceCovered > 0);
		CHECK(mirroredCovered > 0);
		const int coverageDifference = std::abs(static_cast<int>(referenceCovered) - static_cast<int>(mirroredCovered));
		const int coverageAllowance = static_cast<int>(referenceCovered) / 50;
		CHECK_MESSAGE(coverageDifference <= coverageAllowance,
			"the mirrored cube covers " << mirroredCovered << " pixels against the reference's " << referenceCovered);

		Renderer::Shutdown();
	}

	// The `Renderer: golden materials` scene: a row of spheres, one per material, at
	// the camera's height under one sun. `Renderer: golden tonemappers` captures the
	// same scene once per tonemapper, so a difference between those four goldens is
	// the curve and nothing else.
	void AddMaterialsRow(Scene & scene, const Fixture& fixture)
	{
		// The row sits at the camera's own height, so it is centred in the frame.
		constexpr float rowHeight = 0.6f;
		AddSun(scene, glm::normalize(glm::vec3(0.4f, 0.8f, 0.45f)));
		// The row starts at Metal: the two materials of the mirrored-mesh test are the
		// default pair and add nothing to these goldens. The spacing is wider than the
		// spheres, so no two share a pixel column and a shading bug in one material
		// cannot hide behind its neighbour.
		constexpr float spacing = 1.25f;
		constexpr size_t firstMaterial = static_cast<size_t>(Metal);
		const size_t count = fixture.Materials.size() - firstMaterial;
		const float firstX = -spacing * (static_cast<float>(count) - 1.0f) * 0.5f;
		for (size_t offset = 0; offset < count; ++offset)
		{
			const size_t index = firstMaterial + offset;
			const float x = firstX + spacing * static_cast<float>(offset);
			// The built-in sphere has radius 0.5, so a scale of 1 gives a diameter of 1 m:
			// wide enough to shade and narrow enough that nine of them fit the frame with
			// a gap between them.
			AddMeshEntity(scene, "Sphere" + std::to_string(index), fixture.Sphere, fixture.Materials[index], glm::vec3(x, rowHeight, 0.0f),
				glm::vec3(1.0f));
		}
		AddCamera(scene, glm::vec3(0.0f, rowHeight, 5.5f), glm::vec4(0.05f, 0.05f, 0.08f, 1.0f));
	}

	TEST_CASE("Renderer: golden materials")
	{
		// 13-Testing.md sections 13.3.2 and 13.5.2: a metal/roughness scene,
		// captured at 640x360 on frame 60 and compared with the golden.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());

		const Fixture fixture = BuildFixture(assets, context);

		constexpr uint32_t width = 640;
		constexpr uint32_t height = 360;

		Scene scene;
		AddMaterialsRow(scene, fixture);

		SceneRendererSpecification specification;
		specification.DebugName = "MaterialsGolden";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		// 13 section 13.5.2 forces Manual exposure with the scene's
		// ManualExposure during capture. There is no exposure pass yet, so the
		// colour reaches SceneColor as it is; the capture encodes it instead.
		// NOTE (M5.7): the capture goes through the output pass, which applies
		// the tonemapper, once that pass exists.
		const Image image = context.CaptureScene(
			sceneRenderer,
			[&](uint32_t)
			{
				RenderScene renderScene;
				Basalt::TransformSystem::Update(scene);
				scene.BuildRenderScene(renderScene, &assets, width, height);
				return renderScene;
			},
			width, height, 60);

		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();

		context.CheckGolden(image, "Renderer_Materials");
	}

	// The fixture HDRI decoded and pushed through the engine's own IBL generator,
	// which is 06-Renderer.md section 6.7.2's GPU stage driven by hand: the
	// environment-map importer that normally does this lives in the editor
	// library, which BasaltTests does not link. Returns the registered handle, or
	// an invalid one when a step failed.
	AssetHandle BuildEnvironmentMap(GpuTestContext & context, VirtualFileSystem & fileSystem, TestAssetManager & assets)
	{
		constexpr uint32_t faceSize = 128;

		int width = 0;
		int height = 0;
		int channels = 0;
		const std::string path = std::string(BS_TEST_DATA_DIR) + "/HDRI/TestStudio_1k.hdr";
		// Owned here: every failure path below returns, and a leaked decode would
		// hide behind a passing test.
		const std::unique_ptr<float, void (*)(void*)> pixels(stbi_loadf(path.c_str(), &width, &height, &channels, 4), &stbi_image_free);
		if (pixels == nullptr)
		{
			FAIL_CHECK("could not decode {}: {}", path, stbi_failure_reason());
			return AssetHandle(0);
		}
		// Section 6.7.2 step 1 wants 2:1, and the fixture is 1024x512.
		const bool isEquirectangular = width == 2 * height && width > 0;
		if (!isEquirectangular)
		{
			FAIL_CHECK("{} is {}x{}, which section 6.7.2 step 1 does not accept", path, width, height);
			return AssetHandle(0);
		}
		// `channels` above is the *file's* channel count, which stb_image reports as
		// it found it; the buffer is always as wide as the fifth argument asked for,
		// so an RGBE file decodes to 4-wide rows with alpha 1 and needs no expansion.
		// Section 6.7.2 step 1's source is RGBA32_FLOAT, which is exactly that.

		Basalt::ShaderLibrary shaders(context.GetDevice(), &fileSystem);
		Basalt::IblGenerator generator(context.GetDevice(), &shaders);

		nvrhi::IDevice* device = context.GetDevice();
		nvrhi::TextureDesc sourceDescription;
		sourceDescription.setDebugName("IblGoldenSource");
		sourceDescription.setWidth(static_cast<uint32_t>(width));
		sourceDescription.setHeight(static_cast<uint32_t>(height));
		sourceDescription.setFormat(nvrhi::Format::RGBA32_FLOAT);
		nvrhi::TextureHandle source = device->createTexture(sourceDescription);
		if (source == nullptr)
		{
			FAIL_CHECK("could not create the equirectangular source");
			return AssetHandle(0);
		}

		nvrhi::CommandListHandle commandList = device->createCommandList();
		if (commandList == nullptr)
		{
			FAIL_CHECK("could not create the IBL command list");
			return AssetHandle(0);
		}
		commandList->open();
		// A fresh image has no state nvrhi knows (section 6.2.3).
		commandList->beginTrackingTextureState(source.Get(), nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::Common);
		commandList->writeTexture(source.Get(), 0, 0, pixels.get(), static_cast<size_t>(width) * 4u * sizeof(float));

		nvrhi::TextureHandle radiance;
		{
			const Basalt::Result<nvrhi::TextureHandle> cube = generator.GenerateRadianceCube(*commandList, source, faceSize);
			if (cube.IsError())
			{
				FAIL_CHECK("the radiance cube failed: {}", cube.GetError().Message);
				return AssetHandle(0);
			}
			radiance = cube.GetValue();
		}

		nvrhi::TextureHandle prefiltered;
		nvrhi::BufferHandle projection;
		{
			const Basalt::Result<nvrhi::BufferHandle> coefficients = generator.GenerateShCoefficients(*commandList, radiance);
			if (coefficients.IsError())
			{
				FAIL_CHECK("the SH projection failed: {}", coefficients.GetError().Message);
				return AssetHandle(0);
			}
			projection = coefficients.GetValue();
		}
		{
			const Basalt::Result<nvrhi::TextureHandle> cube = generator.GeneratePrefilteredCube(*commandList, radiance, faceSize);
			if (cube.IsError())
			{
				FAIL_CHECK("the prefiltered cube failed: {}", cube.GetError().Message);
				return AssetHandle(0);
			}
			prefiltered = cube.GetValue();
		}
		commandList->close();
		device->executeCommandList(commandList);

		std::array<glm::vec3, 9> coefficients{};
		{
			// Section 6.7.2 step 6: the result is CPU readable, so mapping it is the
			// readback. nvrhi's map only orders the mapping against the queue the
			// buffer was last used in, and the device submits lazily, so the list
			// that wrote these coefficients may not have run yet; without the wait
			// below the readback races the projection and returns whatever the
			// allocator left behind.
			device->waitForIdle();
			const float* mapped = static_cast<const float*>(device->mapBuffer(projection, nvrhi::CpuAccessMode::Read));
			if (mapped == nullptr)
			{
				FAIL_CHECK("the SH coefficients could not be mapped");
				return AssetHandle(0);
			}
			for (uint32_t index = 0; index < 9; ++index)
			{
				coefficients[index] = glm::vec3(mapped[index * 4 + 0], mapped[index * 4 + 1], mapped[index * 4 + 2]);
			}
			device->unmapBuffer(projection);
		}

		// Both cubes are sampled and never written again, so their state is fixed for
		// the lifetime of the device exactly like the built-in textures and the
		// BrdfLut (section 6.2.4). Declaring it permanent is what lets the renderer's
		// command lists bind them without declaring a prior state; the importer's GPU
		// stage does the same when it owns the asset.
		{
			nvrhi::CommandListHandle states = device->createCommandList();
			states->open();
			const nvrhi::TextureHandle cubes[] = { radiance, prefiltered };
			for (const nvrhi::TextureHandle& cube : cubes)
			{
				// The whole mip chain and all six faces, not the default set of one
				// subresource: a sky samples every mip of the prefiltered cube.
				const nvrhi::TextureDesc& description = cube->getDesc();
				const nvrhi::TextureSubresourceSet entire(0, description.mipLevels, 0, description.arraySize);
				states->beginTrackingTextureState(cube.Get(), entire, nvrhi::ResourceStates::ShaderResource);
				states->setPermanentTextureState(cube.Get(), nvrhi::ResourceStates::ShaderResource);
			}
			states->close();
			device->executeCommandList(states);
		}

		const Ref<EnvironmentMap> map = CreateRef<EnvironmentMap>();
		map->SetSizes(faceSize, faceSize);
		map->SetSH9(coefficients);
		map->SetCubes(radiance.Get(), prefiltered.Get());
		// The two cube handles are the asset's; keeping them alive here as well is
		// harmless and keeps the readback above from dangling.
		return assets.Register(map, AssetType::EnvironmentMap, "HDRIs/TestStudio_1k", AssetHandle(50));
	}

	TEST_CASE("Renderer: golden tonemappers")
	{
		// 13-Testing.md section 13.3.2's tonemapper row: the materials scene, captured
		// once per tonemapper, four goldens that differ by nothing but the curve.
		//
		// What is captured is the presented image, not SceneColor. The tonemapper lives
		// in the pass between the two, so a capture of SceneColor would return the same
		// image four times and assert nothing; the presented image is the frame the user
		// sees, sRGB-encoded by the pass that applies the curve.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());

		const Fixture fixture = BuildFixture(assets, context);

		constexpr uint32_t width = 640;
		constexpr uint32_t height = 360;

		Scene scene;
		AddMaterialsRow(scene, fixture);

		const TonemapperType tonemappers[4] = { TonemapperType::ACES, TonemapperType::AgX, TonemapperType::KhronosNeutral,
			TonemapperType::Linear };
		const char* goldenNames[4] = { "Renderer_Tonemap_ACES", "Renderer_Tonemap_AgX", "Renderer_Tonemap_KhronosNeutral",
			"Renderer_Tonemap_Linear" };

		// One renderer takes all four, so the permutation it selects is the only thing
		// that changes between the captures.
		SceneRendererSpecification specification;
		specification.DebugName = "TonemapperGoldens";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		for (uint32_t index = 0; index < 4; ++index)
		{
			CAPTURE(goldenNames[index]);
			const TonemapperType tonemapper = tonemappers[index];
			const auto sceneOfFrame = [&](uint32_t)
			{
				RenderScene renderScene;
				Basalt::TransformSystem::Update(scene);
				scene.BuildRenderScene(renderScene, &assets, width, height);
				// The exposure adapts on the frames' own DeltaTime, which the capture
				// leaves at zero, so every capture starts from the same snapped frame
				// and stays there.
				renderScene.PostProcess.ToneMapper = tonemapper;
				// Read back from Output, whose last writer is section 6.10.7's pass:
				// the filter softens the materials' edges, and a golden of one
				// tonemapper should not depend on the other.
				renderScene.PostProcess.AA = AntiAliasingMode::None;
				return renderScene;
			};

			// The frame resources do not exist until a frame has run, so the output
			// texture cannot be named before the renderer has drawn one.
			context.CaptureScene(sceneRenderer, sceneOfFrame, width, height, 1);

			const Image image = context.CaptureRendererTexture(
				sceneRenderer, sceneOfFrame, sceneRenderer.GetOutput(), width, height, 60, nvrhi::ResourceStates::RenderTarget);

			context.CheckGolden(image, goldenNames[index]);
		}

		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();
	}

	TEST_CASE("Renderer: golden debug views")
	{
		// 13-Testing.md section 13.3.2's debug-view row: the materials scene, captured
		// once per DebugViewMode, six goldens of which five are deliberately not
		// pictures of the frame.
		//
		// What they pin is the *branch*, not the maths: Normals is the shading normal
		// remapped, AmbientOcclusion is the visibility the ambient term would have
		// used, ShadowCascades is the lit frame multiplied by the cascade's colour,
		// Overdraw is a count and Wireframe is lines. Each of them would also look
		// plausible if the pass it came from never ran -- a wireframe frame full of
		// lines over a black clear colour is a wireframe view, and a grey frame is an
		// ambient-occlusion view too. Comparing the whole image with a golden is what
		// separates the views that differ by nothing but their source.
		//
		// Ambient occlusion is on for all six so that one setting explains all of them
		// and the AmbientOcclusion view is not a capture of an off switch.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());

		const Fixture fixture = BuildFixture(assets, context);

		constexpr uint32_t width = 640;
		constexpr uint32_t height = 360;

		Scene scene;
		AddMaterialsRow(scene, fixture);

		// The order is the enum's, so a view added without a golden fails the coverage
		// test below rather than silently missing from this one.
		const DebugViewMode views[6] = { DebugViewMode::Lit, DebugViewMode::Normals, DebugViewMode::AmbientOcclusion,
			DebugViewMode::ShadowCascades, DebugViewMode::Overdraw, DebugViewMode::Wireframe };
		const char* goldenNames[6] = { "Renderer_DebugView_Lit", "Renderer_DebugView_Normals", "Renderer_DebugView_AmbientOcclusion",
			"Renderer_DebugView_ShadowCascades", "Renderer_DebugView_Overdraw", "Renderer_DebugView_Wireframe" };

		SceneRendererSpecification specification;
		specification.DebugName = "DebugViewGoldens";
		specification.OutputWidth = width;
		specification.OutputHeight = height;

		for (uint32_t index = 0; index < 6; ++index)
		{
			CAPTURE(goldenNames[index]);
			const DebugViewMode view = views[index];
			const auto sceneOfFrame = [&](uint32_t)
			{
				RenderScene renderScene;
				Basalt::TransformSystem::Update(scene);
				scene.BuildRenderScene(renderScene, &assets, width, height);
				renderScene.DebugView = view;
				renderScene.PostProcess.AmbientOcclusion = true;
				// The exposure pinned rather than adapted. These views are answers to
				// "what is in the frame", and an exposure still climbing over the
				// capture's 60 frames would answer with a different brightness every
				// time the scene behind them changed: a wireframe of white lines over a
				// blown-out frame is a white frame. Manual at zero stops is 2^0 = 1.
				renderScene.PostProcess.Exposure = ExposureMode::Manual;
				renderScene.PostProcess.ManualExposure = 0.0f;
				renderScene.PostProcess.ExposureCompensation = 0.0f;
				// X72: a golden that measures pixels of the presented image must not
				// depend on the filter of 6.10.7.
				renderScene.PostProcess.AA = AntiAliasingMode::None;
				return renderScene;
			};

			// One renderer per view rather than one renderer for all six. The exposure
			// of section 6.10.3 adapts over the frames a renderer draws, and these six
			// views differ in brightness by two orders of magnitude: an overdraw frame
			// is almost entirely black, so a renderer that had just drawn one would
			// hand the next view an exposure adapted to it and display its frame blown
			// out. A renderer of its own adapts from the same starting point every time,
			// which is what makes the goldens comparable with each other.
			SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

			// The warm-up frame exists so the frame resources are there to read from.
			context.CaptureScene(sceneRenderer, sceneOfFrame, width, height, 1);

			const Image image = context.CaptureRendererTexture(
				sceneRenderer, sceneOfFrame, sceneRenderer.GetOutput(), width, height, 60, nvrhi::ResourceStates::RenderTarget);

			context.CheckGolden(image, goldenNames[index]);
		}

		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();
	}

	TEST_CASE("Renderer: golden transparency")
	{
		// 13-Testing.md section 13.3.2: overlapping blended cubes, captured and
		// compared with Tests/Goldens/Renderer_Transparency.png.
		//
		// Three translucent cubes at three depths overlap in screen space over an
		// opaque backdrop. Pass 7 draws them one at a time, back to front
		// (section 6.6.7), so every overlap is a composite of the cubes behind it:
		// draw the same three front to front and the two nearest overlaps change,
		// because premultiplied blending is not commutative.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());

		const Fixture fixture = BuildFixture(assets, context);

		// The backdrop is opaque and lit, so the translucent cubes have something
		// to blend over that is not the clear colour; without it a pass that drew
		// nothing at all would still produce a plausible frame.
		// The backdrop's own material, and the three blends below, are registered
		// here rather than in BuildFixture: the materials golden walks the fixture's
		// list and must not grow a sphere.
		constexpr uint32_t backdropIndex = 200;
		const AssetHandle backdrop = [&]
		{
			const Ref<Material> material = CreateRef<Material>();
			MaterialParameters parameters;
			parameters.BaseColor = glm::vec4(0.35f, 0.35f, 0.4f, 1.0f);
			parameters.Roughness = 0.7f;
			material->SetParameters(parameters);
			return assets.Register(material, AssetType::Material, "Materials/Backdrop", AssetHandle(backdropIndex));
		}();

		// Farthest first, so the test writes them in the order the pass has to
		// undo. The camera sits 9, 6.5 and 3.6 units from them and each cube's
		// nearest face covers a quarter of the frame's half-width, so the three
		// silhouettes are the same size on screen and differ only in depth. Their
		// centres step left by an eighth of the half-width each, which leaves a
		// blue-over-green overlap, a green-over-red one and a small triple
		// overlap between them, while still showing every cube on its own.
		struct Glass
		{
			glm::vec3 Position;
			glm::vec3 Scale;
			AssetHandle Material;
		};
		const Glass glasses[] = {
			{ { 1.2f, 0.0f, -3.0f }, glm::vec3(3.6f),  AddBlendMaterial(assets, glm::vec3(0.9f,  0.15f, 0.15f), 0.55f, 0) },
			{ { 0.0f, 0.0f, -0.5f }, glm::vec3(2.08f), AddBlendMaterial(assets, glm::vec3(0.15f, 0.8f,  0.25f), 0.55f, 1) },
			{ { -1.0f, 0.0f, 2.0f }, glm::vec3(1.6f),  AddBlendMaterial(assets, glm::vec3(0.2f,  0.35f, 0.9f),  0.55f, 2) }
		};

		constexpr uint32_t width = 640;
		constexpr uint32_t height = 360;

		Scene scene;
		// A stronger sun than the materials golden uses, so the translucent surfaces
		// read clearly against the backdrop in the golden.
		AddSun(scene, glm::normalize(glm::vec3(0.4f, 0.8f, 0.45f)), 3.0f);
		AddMeshEntity(scene, "Backdrop", fixture.Cube, backdrop, glm::vec3(0.0f, 0.0f, -8.0f), glm::vec3(30.0f, 18.0f, 1.0f));
		for (size_t index = 0; index < 3; ++index)
		{
			AddMeshEntity(scene, "Glass" + std::to_string(index), fixture.Cube, glasses[index].Material, glasses[index].Position,
				glasses[index].Scale);
		}
		AddCamera(scene, glm::vec3(0.0f, 0.0f, 6.0f), glm::vec4(0.04f, 0.04f, 0.06f, 1.0f));

		SceneRendererSpecification specification;
		specification.DebugName = "TransparencyGolden";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		const Image image = context.CaptureScene(
			sceneRenderer,
			[&](uint32_t)
			{
				RenderScene renderScene;
				Basalt::TransformSystem::Update(scene);
				scene.BuildRenderScene(renderScene, &assets, width, height);
				return renderScene;
			},
			width, height, 60);

		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();

		context.CheckGolden(image, "Renderer_Transparency");
	}

	TEST_CASE("Renderer: golden ibl")
	{
		// 13-Testing.md section 13.3.2: the split-sum IBL of 06-Renderer.md
		// section 6.5.5 and the skybox of section 6.6.6, captured and compared with
		// Tests/Goldens/Renderer_IBL.png.
		//
		// The scene is deliberately made of surfaces whose IBL response differs
		// enough that a wrong term shows: a mirror (roughness 0, so the sharpest mip
		// and the whole specular lobe), a rough metal, a dielectric and a near-black
		// one whose only light is the sky. They stand on a ground plane under an open
		// sky, so the skybox of 06-Renderer.md section 6.6.6 fills the upper half of
		// the frame and the ground the lower half: a pass that never ran, or one that
		// drew its triangle at the wrong depth, changes most of the frame rather than
		// a few pixels, and the ground still gives the depth test something to reject
		// the sky against.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());

		const Fixture fixture = BuildFixture(assets, context);
		const AssetHandle environment = BuildEnvironmentMap(context, fileSystem, assets);
		REQUIRE(environment != AssetHandle(0));

		// Four surfaces: mirror, rough metal, dielectric, and a dark one. Their
		// materials are registered here rather than in BuildFixture, which the
		// materials golden walks and must not grow.
		struct Surface
		{
			const char* Name;
			glm::vec4 BaseColor;
			float Metallic;
			float Roughness;
		};
		constexpr size_t surfaceCount = 4;
		const Surface surfaces[surfaceCount] = {
			{ "Mirror",       glm::vec4(0.95f, 0.95f, 0.95f, 1.0f), 1.0f, 0.0f  },
			{ "BrushedMetal", glm::vec4(0.85f, 0.75f, 0.55f, 1.0f), 1.0f, 0.45f },
			{ "Dielectric",   glm::vec4(0.7f,  0.2f,  0.25f, 1.0f), 0.0f, 0.3f  },
			{ "Dark",         glm::vec4(0.05f, 0.05f, 0.06f, 1.0f), 0.0f, 0.9f  },
		};

		std::vector<AssetHandle> materialHandles;
		for (size_t index = 0; index < surfaceCount; ++index)
		{
			const Surface& surface = surfaces[index];
			const Ref<Material> material = CreateRef<Material>();
			MaterialParameters parameters;
			parameters.BaseColor = surface.BaseColor;
			parameters.Metallic = surface.Metallic;
			parameters.Roughness = surface.Roughness;
			material->SetParameters(parameters);
			materialHandles.push_back(assets.Register(
				material, AssetType::Material, std::string("Materials/") + surface.Name, AssetHandle(static_cast<uint32_t>(130 + index))));
		}

		constexpr uint32_t width = 640;
		constexpr uint32_t height = 360;
		// The spheres' centres sit at the camera's eye height, so the horizon runs
		// through them and each one occludes sky above and ground below.
		const float rowHeight = 0.5f;

		Scene scene;
		// The sky, with a rotation that is not zero: a sky whose rotation was dropped
		// or negated lands the studio's bright panels somewhere else, which moves
		// every reflection in the row and the whole skybox.
		Entity sky = scene.CreateEntity("Sky");
		SkyLightComponent& skyLight = sky.AddComponent<SkyLightComponent>();
		skyLight.Environment = environment;
		skyLight.Intensity = 1.0f;
		skyLight.Rotation = 35.0f;
		skyLight.ShowSkybox = true;
		skyLight.SkyboxBlur = 0.0f;

		// No sun: every photon in the frame comes from the environment map, so the
		// golden pins the IBL and nothing else. A directional light would dominate
		// the dielectric's specular and hide a wrong diffuse irradiance.
		const float spacing = 1.3f;
		const float firstX = -spacing * (static_cast<float>(surfaceCount) - 1.0f) * 0.5f;
		for (size_t index = 0; index < surfaceCount; ++index)
		{
			const float x = firstX + spacing * static_cast<float>(index);
			AddMeshEntity(scene, std::string("Sphere") + surfaces[index].Name, fixture.Sphere, materialHandles[index],
				glm::vec3(x, rowHeight, 0.0f), glm::vec3(1.0f));
		}

		// A ground plane whose top surface is at y = 0, so the spheres rest on it.
		// It is deliberately not a wall filling the frame: a wall at this distance
		// covers every pixel and the skybox would never be sampled at all.
		const Ref<Material> groundMaterial = CreateRef<Material>();
		MaterialParameters groundParameters;
		groundParameters.BaseColor = glm::vec4(0.3f, 0.3f, 0.34f, 1.0f);
		groundParameters.Roughness = 0.8f;
		groundMaterial->SetParameters(groundParameters);
		const AssetHandle ground = assets.Register(groundMaterial, AssetType::Material, "Materials/IblGround", AssetHandle(140));
		AddMeshEntity(scene, "Ground", fixture.Cube, ground, glm::vec3(0.0f, -0.5f, 0.0f), glm::vec3(60.0f, 1.0f, 60.0f));

		AddCamera(scene, glm::vec3(0.0f, rowHeight, 5.5f), glm::vec4(0.02f, 0.02f, 0.03f, 1.0f));

		SceneRendererSpecification specification;
		specification.DebugName = "IblGolden";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		const Image image = context.CaptureScene(
			sceneRenderer,
			[&](uint32_t)
			{
				RenderScene renderScene;
				Basalt::TransformSystem::Update(scene);
				scene.BuildRenderScene(renderScene, &assets, width, height);
				return renderScene;
			},
			width, height, 60);

		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();

		context.CheckGolden(image, "Renderer_IBL");
	}
} // namespace Basalt
