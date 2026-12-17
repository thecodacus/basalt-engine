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
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/MeshGpu.h"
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
#include <glm/ext/quaternion_transform.hpp>
#include <glm/glm.hpp>
#include <glm/gtx/quaternion.hpp>
#include <nvrhi/nvrhi.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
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

TEST_SUITE("Renderer")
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

		// The row sits at the camera's own height, so it is centred in the frame.
		const float rowHeight = 0.6f;

		Scene scene;
		AddSun(scene, glm::normalize(glm::vec3(0.4f, 0.8f, 0.45f)));
		// A row of spheres, one per material, level with the camera. The row starts
		// at Metal: the two materials of the mirrored-mesh test are the default
		// pair and add nothing to this golden. The spacing is wider than the
		// spheres, so no two share a pixel column and a shading bug in one
		// material cannot hide behind its neighbour.
		constexpr float spacing = 1.25f;
		constexpr size_t firstMaterial = static_cast<size_t>(Metal);
		const size_t count = fixture.Materials.size() - firstMaterial;
		const float firstX = -spacing * (static_cast<float>(count) - 1.0f) * 0.5f;
		for (size_t offset = 0; offset < count; ++offset)
		{
			const size_t index = firstMaterial + offset;
			const float x = firstX + spacing * static_cast<float>(offset);
			// The built-in sphere has radius 0.5, so a scale of 1 gives a diameter
			// of 1 m: wide enough to shade and narrow enough that nine of them fit
			// the frame with a gap between them.
			AddMeshEntity(scene, "Sphere" + std::to_string(index), fixture.Sphere, fixture.Materials[index], glm::vec3(x, rowHeight, 0.0f),
				glm::vec3(1.0f));
		}

		const glm::vec3 cameraPosition{ 0.0f, rowHeight, 5.5f };
		AddCamera(scene, cameraPosition, glm::vec4(0.05f, 0.05f, 0.08f, 1.0f));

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
} // namespace Basalt
