// "Shadows: cascade fit", docs/design/13-Testing.md section 13.3.2: the cascade
// fitting of 06-Renderer.md section 6.8.3 is checked against that section's own
// formulas -- the split scheme, the bounding sphere, the 100 m extension, the
// texel snapping -- and against the two properties the section says they are for:
// that the sphere's size does not change when the camera rotates, and that the
// snapped grid does not move when the camera translates.
//
// CPU-only arithmetic, so this lives in the Unit suite even though the test name
// is documented under the Renderer rows of 13-Testing.md, as "Math: cube face
// basis" does. The rendered half of the same claim is "Shadows: stabilisation",
// which compares two shadow maps rather than two matrices and so lives in the Gpu
// suite further down this file.
//
// "Shadows: stabilisation" is 13-Testing.md section 13.3.2's row: a scene with a
// directional light, the camera moved by 0.3 texel-world-sizes, the frame
// re-rendered, and the cascade-0 map byte-identical. Two things about that row
// are worth stating before the code, because both decide how the test is built.
//
// First, which direction the camera moves. A translation moves the slice's eight
// corners rigidly, so the bounding sphere's radius -- the corner spread about
// their mean -- does not change at all, in any direction; that is why the test
// does not have to worry about the 1/16 m quantisation of section 6.8.3 step 3.
// What does depend on the direction is the light's *depth* axis: the eye sits a
// fixed distance beyond the sphere along the light, so moving the camera along
// the light moves every stored depth by a constant. Section 6.8.3 step 6 snaps
// only the two axes shimmer shows in, so the test moves the camera across the
// light instead, which is the case a first-person camera spends its time in.
//
// Second, how much the move may change the snap. Step 6 rounds the world
// origin's texel position, so a move changes the map only when that rounding
// flips -- and then it shifts the whole map by one texel, which is the world
// grid sliding, not the shadow moving. The test therefore picks the sign of the
// move so that the origin moves towards the texel boundary it is nearest to,
// which cannot flip the rounding. Without that the test would pass or fail
// depending on where the camera happened to start.

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/BuiltinMeshes.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Core/Base.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Math/Projection.h"
#include "Basalt/Renderer/Cascades.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/MeshGpu.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Renderer/SpotShadows.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Common/EngineTestArgs.h"
#include "Common/GpuTestContext.h"

#include <doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtx/quaternion.hpp>
#include <nvrhi/nvrhi.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <map>
#include <numeric>
#include <optional>
#include <string>
#include <vector>

namespace
{
	constexpr float Epsilon = 1e-5f;

	// A camera looking down -Z from 10 m back, at a light that comes from above
	// and to one side. Nothing about it is special; it is just a configuration
	// where no slice is degenerate and no cascade is empty.
	glm::vec3 const DefaultEye{ 0.0f, 2.0f, 10.0f };
	glm::vec3 const DefaultTarget{ 0.0f, 2.0f, 0.0f };
	glm::vec3 const DefaultDirectionToLight = glm::normalize(glm::vec3{ 0.4f, 0.8f, 0.45f });

	Basalt::CascadeFitInput MakeInput(
		glm::vec3 eye = DefaultEye, glm::vec3 target = DefaultTarget, glm::vec3 direction = DefaultDirectionToLight)
	{
		Basalt::CascadeFitInput input;
		input.View = Basalt::Math::LookAt(eye, target, glm::vec3{ 0.0f, 1.0f, 0.0f });
		input.IsOrthographic = false;
		input.VerticalFov = 1.0471976f;
		input.AspectRatio = 16.0f / 9.0f;
		input.NearClip = 0.5f;
		input.FarClip = 500.0f;
		input.DirectionToLight = direction;
		input.ShadowDistance = 100.0f;
		input.CascadeCount = Basalt::MaxCascadeCount;
		input.CascadeResolution = 2048u;
		return input;
	}

	// The eight corners of the slice [near, far] of a perspective camera, in
	// world space. Section 6.8.3 step 2's formula written out again here, because
	// "the sphere contains the slice" is only a statement about a shape both the
	// implementation and this agree on.
	std::array<glm::vec3, 8u> SliceCorners(const Basalt::CascadeFitInput& input, float nearDepth, float farDepth)
	{
		const glm::mat4 inverseView = glm::inverse(input.View);
		const float halfFov = std::tan(input.VerticalFov * 0.5f);
		static constexpr glm::vec2 Quadrants[4] = {
			{ -1.0f, -1.0f },
            { 1.0f,  -1.0f },
            { -1.0f, 1.0f  },
            { 1.0f,  1.0f  }
		};
		std::array<glm::vec3, 8u> corners{};
		uint32_t index = 0u;
		// The near slice first, then the far one, in that order: the array's order
		// is what the sphere-fitting argument below reads.
		for (const float depth : { nearDepth, farDepth })
		{
			const float halfHeight = halfFov * depth;
			const float halfWidth = halfHeight * input.AspectRatio;
			for (uint32_t quadrant = 0u; quadrant < 4u; ++quadrant)
			{
				const glm::vec4 view{ Quadrants[quadrant].x * halfWidth, Quadrants[quadrant].y * halfHeight, -depth, 1.0f };
				corners[index++] = glm::vec3(inverseView * view);
			}
		}
		return corners;
	}

	// Component-wise, because doctest's Approx has no notion of a vector.
	bool NearlyEqual(const glm::vec3& left, const glm::vec3& right, float epsilon)
	{
		return std::abs(left.x - right.x) <= epsilon && std::abs(left.y - right.y) <= epsilon && std::abs(left.z - right.z) <= epsilon;
	}

	// A world point's position in shadow-map texels: texel size is 1, so texel
	// boundaries sit at integers and texel centres at half-integers.
	glm::vec2 TexelPosition(const glm::mat4& viewProjection, float resolution, const glm::vec3& worldPosition)
	{
		const glm::vec4 clip = viewProjection * glm::vec4(worldPosition, 1.0f);
		return glm::vec2{ clip.x, clip.y } / clip.w * 0.5f * resolution;
	}

	// True when a world point is inside the cascade's clip volume: NDC xy in
	// [-1, 1] and reversed-Z depth in [0, 1] (section 6.1.2).
	bool InsideCascade(const glm::mat4& viewProjection, const glm::vec3& worldPosition)
	{
		const glm::vec4 clip = viewProjection * glm::vec4(worldPosition, 1.0f);
		const glm::vec3 ndc{ clip.x / clip.w, clip.y / clip.w, clip.z / clip.w };
		return std::abs(ndc.x) <= 1.0f && std::abs(ndc.y) <= 1.0f && ndc.z >= 0.0f && ndc.z <= 1.0f;
	}

	// The light view's basis vectors in world space, so a test can move the camera
	// along the axes the shadow map is aligned to. Column-major: the view's rows
	// are its axes.
	glm::vec3 LightAxis(const Basalt::CascadeFitInput& input, uint32_t axis)
	{
		// The light view looks from the sphere's centre towards the light, so its
		// axes are those of a view along -DirectionToLight with the same up rule
		// section 6.8.3 step 4 uses.
		const glm::vec3 lightForward = -glm::normalize(input.DirectionToLight);
		const glm::vec3 lightRight = glm::normalize(glm::cross(lightForward, glm::vec3{ 0.0f, 1.0f, 0.0f }));
		const glm::vec3 lightUp = glm::cross(lightRight, lightForward);
		if (axis == 0u)
		{
			return lightRight;
		}
		return lightUp;
	}
} // namespace

namespace
{
	using Basalt::Testing::GpuTestContext;

	// One opaque cube: the shadow pass of 06-Renderer.md section 6.8.2 draws the
	// Opaque row with the position-only layout and no pixel shader, so the material
	// only has to be opaque.
	constexpr Basalt::AssetHandle StabilisationCube(1);
	constexpr Basalt::AssetHandle StabilisationMaterial(2);

	bool MountEngineDirectory(Basalt::VirtualFileSystem& fileSystem)
	{
		const std::filesystem::path exeDir = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		return fileSystem.MountDirectory("engine", exeDir, false).IsOk();
	}

	// AssetManagerBase::RegisterAsset is protected, because a real manager fills
	// its cache by loading (the same trick the prepass and forward-lighting tests
	// use).
	class TestAssetManager final : public Basalt::RuntimeAssetManager
	{
	public:
		using Basalt::RuntimeAssetManager::RuntimeAssetManager;

		template<typename T>
		Basalt::AssetHandle Register(
			const Basalt::Ref<T>& asset, Basalt::AssetType type, const std::string& path, Basalt::AssetHandle handle)
		{
			Basalt::AssetMetadata metadata;
			metadata.Handle = handle;
			metadata.Type = type;
			metadata.Path = path;
			RegisterAsset(asset, metadata);
			return handle;
		}
	};

	// One layer of the cascade map, as the bytes the GPU wrote. Copied out through a
	// staging texture rather than a staging buffer, because a copy out of a texture
	// into a buffer has to name a row pitch and a format the two agree on, and
	// nvrhi's staging texture does that (the read-back of Tests' IBL tests works the
	// same way).
	//
	// The result is the raw 4 bytes of every texel, in the texture's own row order
	// and pitch: the test compares bytes, so nothing about the depth encoding may
	// be applied here.
	std::vector<uint8_t> ReadBackCascadeLayer(nvrhi::IDevice* device, nvrhi::ITexture* map, uint32_t layer, uint32_t resolution)
	{
		std::vector<uint8_t> bytes;
		nvrhi::TextureDesc stagingDescription;
		stagingDescription.setDebugName("ShadowsTestsCascadeReadback");
		stagingDescription.setWidth(resolution);
		stagingDescription.setHeight(resolution);
		// The map's own format: a copy may not change format.
		stagingDescription.setFormat(nvrhi::Format::D32);
		nvrhi::StagingTextureHandle staging = device->createStagingTexture(stagingDescription, nvrhi::CpuAccessMode::Read);
		REQUIRE_MESSAGE(staging != nullptr, "could not create the cascade readback staging texture");

		nvrhi::CommandListHandle commandList = device->createCommandList(nvrhi::CommandListParameters());
		REQUIRE_MESSAGE(commandList != nullptr, "could not create the readback command list");
		commandList->open();
		// nvrhi tracks resource states per command list, so this list has to declare
		// the layer before copying out of it.
		commandList->beginTrackingTextureState(map, nvrhi::TextureSubresourceSet(0, 1, layer, 1), nvrhi::ResourceStates::Common);
		nvrhi::TextureSlice source;
		source.arraySlice = layer;
		commandList->copyTexture(staging, nvrhi::TextureSlice(), map, source);
		commandList->close();
		device->executeCommandList(commandList);
		// The staging texture is released when its handle dies below, so the device
		// must be idle first.
		device->waitForIdle();

		size_t rowPitch = 0;
		const float* mapped =
			static_cast<const float*>(device->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch));
		if (mapped != nullptr)
		{
			const size_t rowBytes = static_cast<size_t>(resolution) * sizeof(float);
			const size_t mappedRowBytes = rowPitch < rowBytes ? rowPitch : rowBytes;
			bytes.resize(rowBytes * resolution, 0);
			for (uint32_t row = 0; row < resolution; ++row)
			{
				std::memcpy(&bytes[static_cast<size_t>(row) * rowBytes], mapped + static_cast<size_t>(row) * (rowPitch / sizeof(float)),
					mappedRowBytes);
			}
		}
		device->unmapStagingTexture(staging);
		return bytes;
	}

	// How many texels of a cascade layer are not the clear value. Section 6.6.2
	// clears the map to 0.0, which under reversed-Z is the far plane, so a texel
	// still holding 0.0 is one nothing cast on: the check that keeps the
	// byte-identity assertion from passing on two empty maps.
	uint32_t CountDepthTexels(std::span<const uint8_t> layer)
	{
		uint32_t written = 0;
		for (size_t offset = 0; offset + sizeof(float) <= layer.size(); offset += sizeof(float))
		{
			float value = 0.0f;
			std::memcpy(&value, layer.data() + offset, sizeof(value));
			if (value != 0.0f)
			{
				++written;
			}
		}
		return written;
	}

	// The assets the two shadow goldens share: one unit cube, one sphere and one
	// opaque grey material, registered under fixed handles so the scenes below only
	// have to name them.
	struct ShadowAssets
	{
		Basalt::AssetHandle Cube = Basalt::UUID::Invalid();
		Basalt::AssetHandle Sphere = Basalt::UUID::Invalid();
		Basalt::AssetHandle Material = Basalt::UUID::Invalid();
	};

	ShadowAssets RegisterShadowAssets(TestAssetManager& assets)
	{
		// The engine's own primitives (04 section 4.9): a shadow test has no reason
		// to invent meshes of its own.
		ShadowAssets result;
		result.Cube = Basalt::AssetHandle(Basalt::BuiltinAssets::MeshCube);
		result.Sphere = Basalt::AssetHandle(Basalt::BuiltinAssets::MeshSphere);

		const Basalt::Ref<Basalt::Material> material = Basalt::CreateRef<Basalt::Material>();
		Basalt::MaterialParameters parameters;
		parameters.BaseColor = glm::vec4(0.75f, 0.75f, 0.75f, 1.0f);
		parameters.Metallic = 0.0f;
		parameters.Roughness = 0.8f;
		material->SetParameters(parameters);
		assets.Register(material, Basalt::AssetType::Material, "Materials/Grey", result.Material = Basalt::AssetHandle(140));
		return result;
	}

	// The camera's basis: the camera looks down its own -Z with +Y as up, which is
	// what SceneExtraction turns a TransformComponent's rotation into.
	glm::mat3 CameraRotation(glm::vec3 eye, glm::vec3 target)
	{
		const glm::vec3 forward = glm::normalize(target - eye);
		glm::vec3 right = glm::cross(forward, glm::vec3{ 0.0f, 1.0f, 0.0f });
		if (glm::length2(right) < 1e-6f)
		{
			// Looking straight down or up: any horizontal axis will do, but pick the
			// same one every time so the test is deterministic.
			right = glm::vec3{ 1.0f, 0.0f, 0.0f };
		}
		right = glm::normalize(right);
		const glm::vec3 up = glm::cross(right, forward);
		return glm::mat3{ right, up, -forward };
	}

	// A sun: a directional light whose +Z is the direction towards the light, which
	// is how SceneExtraction reads a DirectionalLightComponent's rotation.
	Basalt::Entity AddSun(
		Basalt::Scene& scene, const std::string& name, glm::vec3 directionToLight, float sizeDegrees, float shadowDistance)
	{
		Basalt::Entity sun = scene.CreateEntity(name);
		Basalt::DirectionalLightComponent& light = sun.AddComponent<Basalt::DirectionalLightComponent>();
		light.CastShadows = true;
		light.LightSize = sizeDegrees;
		light.ShadowDistance = shadowDistance;
		light.CascadeCount = 4;
		sun.GetOrAddComponent<Basalt::TransformComponent>().Rotation =
			glm::quatLookAtLH(glm::normalize(directionToLight), glm::vec3{ 0.0f, 1.0f, 0.0f });
		scene.NotifyTransformChanged(sun);
		return sun;
	}

	Basalt::Entity AddBox(Basalt::Scene& scene, const std::string& name, const ShadowAssets& assets, glm::vec3 position, glm::vec3 scale,
		Basalt::AssetHandle mesh = Basalt::UUID::Invalid())
	{
		Basalt::Entity entity = scene.CreateEntity(name);
		Basalt::TransformComponent& transform = entity.GetOrAddComponent<Basalt::TransformComponent>();
		transform.Translation = position;
		transform.Scale = scale;
		scene.NotifyTransformChanged(entity);
		Basalt::MeshComponent& meshComponent = entity.AddComponent<Basalt::MeshComponent>();
		meshComponent.Mesh = mesh.IsValid() ? mesh : assets.Cube;
		meshComponent.Materials = { assets.Material };
		return entity;
	}

	// 13-Testing.md 13.3.2's "the shadow test scene", shared by the golden of M7.2
	// and the per-preset goldens of M7.6, so that the two measure the same picture:
	// casters at three distances, so the penumbra of the nearest one is wide and the
	// far one's nearly sharp; a low side-on sun, so the shadows run across the frame
	// rather than away from it; a shadow distance of 54 m, which puts the third of
	// four cascade splits at 18.5 m, exactly where the middle caster's shadow crosses
	// the ground. A blend band (06-Renderer.md 6.8.5 step 3) only changes pixels where
	// two neighbouring cascades disagree, so a scene whose shadows never reach a split
	// would not show one.
	//
	// One ground plane and nothing else: the shadows are the subject, and a wall
	// behind them would face away from the sun and render as a black void.
	void AddShadowGoldenScene(Basalt::Scene& scene, const ShadowAssets& assets)
	{
		AddSun(scene, "Sun", glm::normalize(glm::vec3{ -1.0f, 0.52f, 0.12f }), 14.0f, 54.0f);
		Basalt::Entity camera = scene.CreateEntity("Camera");
		Basalt::CameraComponent& cameraComponent = camera.AddComponent<Basalt::CameraComponent>();
		cameraComponent.FieldOfView = 50.0f;
		cameraComponent.NearClip = 0.1f;
		cameraComponent.FarClip = 200.0f;
		cameraComponent.ClearColor = glm::vec4(0.04f, 0.04f, 0.06f, 1.0f);
		Basalt::TransformComponent& cameraTransform = camera.GetOrAddComponent<Basalt::TransformComponent>();
		cameraTransform.Translation = glm::vec3{ 0.0f, 6.0f, 12.0f };
		cameraTransform.Rotation = glm::quat(CameraRotation(cameraTransform.Translation, glm::vec3{ 0.0f, 0.5f, -6.0f }));
		scene.NotifyTransformChanged(camera);

		AddBox(scene, "Ground", assets, glm::vec3{ 0.0f, -0.5f, -6.0f }, glm::vec3{ 20.0f, 1.0f, 20.0f });
		// Three casters, from three metres to thirteen metres from the camera, so the
		// shadows differ in size and in how far along the cascades they fall.
		AddBox(scene, "Near", assets, glm::vec3{ -4.0f, 1.0f, -1.0f }, glm::vec3{ 2.0f, 2.0f, 2.0f });
		AddBox(scene, "Middle", assets, glm::vec3{ 0.0f, 1.2f, -5.0f }, glm::vec3{ 2.4f, 2.4f, 2.4f }, assets.Sphere);
		AddBox(scene, "Far", assets, glm::vec3{ 4.0f, 1.5f, -9.0f }, glm::vec3{ 3.0f, 3.0f, 3.0f });
	}

	// `mesh` defaults to the cube; the sentinel has to be UUID::Invalid(), because a
	// default-constructed Basalt::UUID is a fresh random one (03 section 3.1.2), so
	// `AssetHandle{}` never compares equal to another default-constructed handle and
	// every mesh would silently fall back to the engine's error asset.

	// The linear colour of an sRGB-encoded pixel, and its luminance. The capture is
	// encoded by the sRGB OETF (13 section 13.2.2), so a test that measures how much
	// light landed has to decode first.
	float DecodeChannel(uint8_t encoded)
	{
		const float value = static_cast<float>(encoded) / 255.0f;
		return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
	}

	float Luminance(const Basalt::Testing::Image& image, uint32_t column, uint32_t row)
	{
		const size_t offset = (static_cast<size_t>(row) * image.Width + column) * 4u;
		return 0.2126f * DecodeChannel(image.Pixels[offset]) + 0.7152f * DecodeChannel(image.Pixels[offset + 1u]) +
			0.0722f * DecodeChannel(image.Pixels[offset + 2u]);
	}
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Shadows: cascade fit")
	{
		SUBCASE("the splits follow section 6.8.3 step 1")
		{
			const Basalt::CascadeFitInput input = MakeInput();
			Basalt::CascadeFitOutput output;
			Basalt::FitCascades(input, output);

			const float nearClip = input.NearClip;
			const float shadowDistance = input.ShadowDistance;
			REQUIRE_MESSAGE(output.CascadeCount == Basalt::MaxCascadeCount, "four cascades were fitted, got ", output.CascadeCount);
			CHECK(output.ShadowDistance == doctest::Approx(shadowDistance).epsilon(Epsilon));

			float previous = nearClip;
			for (uint32_t index = 0u; index < Basalt::MaxCascadeCount; ++index)
			{
				const float fraction = static_cast<float>(index + 1u) / static_cast<float>(Basalt::MaxCascadeCount);
				const float logarithmic = nearClip * std::pow(shadowDistance / nearClip, fraction);
				const float uniform = nearClip + (shadowDistance - nearClip) * fraction;
				const float expected = 0.75f * logarithmic + 0.25f * uniform;
				CHECK_MESSAGE(output.Splits[index] == doctest::Approx(expected).epsilon(Epsilon), "cascade ", index, " splits at ",
					output.Splits[index], ", step 1 gives ", expected);
				// Each cascade starts where the previous one ends, and the last one
				// ends at s. Nothing overlaps and nothing is skipped.
				CHECK(output.Splits[index] > previous);
				previous = output.Splits[index];
			}
			CHECK(output.Splits[Basalt::MaxCascadeCount - 1u] == doctest::Approx(shadowDistance).epsilon(Epsilon));
		}

		SUBCASE("unused cascade entries hold s")
		{
			Basalt::CascadeFitInput input = MakeInput();
			input.CascadeCount = 2u;
			Basalt::CascadeFitOutput output;
			Basalt::FitCascades(input, output);

			REQUIRE_MESSAGE(output.CascadeCount == 2u, "two cascades were fitted, got ", output.CascadeCount);
			CHECK(output.Splits[2] == doctest::Approx(input.ShadowDistance).epsilon(Epsilon));
			CHECK(output.Splits[3] == doctest::Approx(input.ShadowDistance).epsilon(Epsilon));
			// An unused cascade describes no volume, so a caller that copied the
			// whole array would be copying zeros rather than the previous frame's
			// matrices.
			CHECK(output.ViewProjection[2] == glm::mat4(0.0f));
			CHECK(output.TexelWorldSize[2] == doctest::Approx(0.0f).epsilon(Epsilon));
			CHECK(output.DepthRange[3] == doctest::Approx(0.0f).epsilon(Epsilon));
			CHECK(output.SphereRadii[0] > 0.0f);
			CHECK(output.SphereRadii[1] > 0.0f);
		}

		SUBCASE("the bounding sphere contains its slice and is quantised")
		{
			const Basalt::CascadeFitInput input = MakeInput();
			Basalt::CascadeFitOutput output;
			Basalt::FitCascades(input, output);

			float previousSplit = input.NearClip;
			for (uint32_t index = 0u; index < output.CascadeCount; ++index)
			{
				const std::array<glm::vec3, 8u> corners = SliceCorners(input, previousSplit, output.Splits[index]);
				glm::vec3 sum{ 0.0f };
				for (const glm::vec3& corner : corners)
				{
					sum += corner;
				}
				const glm::vec3 mean = sum / 8.0f;
				float farthest = 0.0f;
				for (const glm::vec3& corner : corners)
				{
					farthest = std::max(farthest, glm::length(corner - mean));
				}

				// Step 3's centre is the mean of the corners, and the radius covers
				// every corner -- so the whole slice is inside the sphere -- and is
				// the smallest such radius rounded up to 1/16 m.
				CHECK_MESSAGE(NearlyEqual(output.SphereCenters[index], mean, 1e-3f), "cascade ", index, " centres its sphere at ",
					output.SphereCenters[index], ", the slice mean is ", mean);
				CHECK_MESSAGE(output.SphereRadii[index] >= farthest - Epsilon, "cascade ", index, "'s radius ", output.SphereRadii[index],
					" does not reach its farthest corner at ", farthest);
				CHECK_MESSAGE(output.SphereRadii[index] < farthest + 1.0f / 16.0f, "cascade ", index, "'s radius ",
					output.SphereRadii[index], " is more than one quantum past ", farthest);

				const float quanta = output.SphereRadii[index] * 16.0f;
				CHECK_MESSAGE(std::abs(quanta - std::round(quanta)) < 1e-3f, "cascade ", index, "'s radius ", output.SphereRadii[index],
					" is not a multiple of 1/16 m");

				// Step 5's two derived quantities. The depth range is the sphere's
				// diameter plus the extension, which is what makes the extension
				// visible in the numbers a shader reads.
				const float expectedRange = 2.0f * output.SphereRadii[index] + 100.0f;
				CHECK(output.DepthRange[index] == doctest::Approx(expectedRange).epsilon(Epsilon));
				CHECK(output.TexelWorldSize[index] == doctest::Approx(2.0f * output.SphereRadii[index] / 2048.0f).epsilon(Epsilon));

				previousSplit = output.Splits[index];
			}
		}

		SUBCASE("the sphere does not change size as the camera rotates")
		{
			// Section 6.8.3 step 3: "Being rotation-invariant, its size doesn't
			// change when the camera rotates." The corners rotate with the camera,
			// so their distances from their mean are unchanged and the quantised
			// radius is the same number.
			Basalt::CascadeFitOutput reference;
			Basalt::FitCascades(MakeInput(), reference);

			// The unrotated camera reproduces itself exactly, so the comparison
			// below is not passing because of a tolerance wide enough to hide anything.
			Basalt::CascadeFitOutput identical;
			Basalt::FitCascades(MakeInput(), identical);
			for (uint32_t index = 0u; index < identical.CascadeCount; ++index)
			{
				CHECK(identical.ViewProjection[index] == reference.ViewProjection[index]);
			}

			for (int32_t degrees = 37; degrees < 360; degrees += 37)
			{
				const float angle = glm::radians(static_cast<float>(degrees));
				const glm::vec3 forward = glm::normalize(DefaultTarget - DefaultEye);
				const glm::vec3 rotated{ forward.x * std::cos(angle) + forward.z * std::sin(angle), forward.y,
					-forward.x * std::sin(angle) + forward.z * std::cos(angle) };
				Basalt::CascadeFitOutput output;
				Basalt::FitCascades(MakeInput(DefaultEye, DefaultEye + rotated), output);
				for (uint32_t index = 0u; index < output.CascadeCount; ++index)
				{
					CHECK_MESSAGE(output.SphereRadii[index] == doctest::Approx(reference.SphereRadii[index]).epsilon(1e-3f), "at ", degrees,
						" degrees, cascade ", index, " has radius ", output.SphereRadii[index], " where the unrotated camera gives ",
						reference.SphereRadii[index]);
					// The centres do move, or the whole claim would be vacuous: the
					// camera turns about its own position, so the slice it sees turns
					// with it and only the sphere's size is left alone.
					const bool centreMoved = glm::length(output.SphereCenters[index] - reference.SphereCenters[index]) > 0.1f;
					CHECK_MESSAGE(centreMoved, "at ", degrees, " degrees, cascade ", index, "'s sphere centre did not move from ",
						reference.SphereCenters[index]);
				}
			}
		}

		SUBCASE("the light eye sits 100 m beyond the sphere")
		{
			const Basalt::CascadeFitInput input = MakeInput();
			Basalt::CascadeFitOutput output;
			Basalt::FitCascades(input, output);

			for (uint32_t index = 0u; index < output.CascadeCount; ++index)
			{
				const float radius = output.SphereRadii[index];
				const glm::vec3& center = output.SphereCenters[index];

				// Section 6.8.3 step 4's extension. A caster 90 m towards the light
				// from the sphere's centre -- outside the slice, on the near side of
				// the sphere as seen from the camera -- is inside the cascade's
				// volume, which is the whole point of the 100 m: it casts a shadow
				// without a depth clamp.
				const glm::vec3 towardsLight = center + glm::normalize(input.DirectionToLight) * (radius + 90.0f);
				CHECK_MESSAGE(InsideCascade(output.ViewProjection[index], towardsLight), "cascade ", index,
					": a caster 90 m towards the light is outside the volume");

				// The slice's centre is 100 m from the near plane, and the far plane
				// is one sphere diameter beyond that, so the centre's reversed-Z
				// depth is 1 - (radius + 100) / (2 * radius + 100).
				const glm::vec4 clip = output.ViewProjection[index] * glm::vec4(center, 1.0f);
				const float expectedDepth = 1.0f - (radius + 100.0f) / output.DepthRange[index];
				CHECK_MESSAGE(clip.z / clip.w == doctest::Approx(expectedDepth).epsilon(1e-3f), "cascade ", index,
					": the slice centre is at depth ", clip.z / clip.w, ", expected ", expectedDepth);

				// And the whole slice is inside, corners included, so nothing the
				// camera can see in this cascade falls outside the volume it is
				// shadowed by. The sphere's own far surface is exactly on the far
				// plane by construction and so is not a good probe of that.
				const std::array<glm::vec3, 8u> corners =
					SliceCorners(input, index == 0u ? input.NearClip : output.Splits[index - 1u], output.Splits[index]);
				for (uint32_t corner = 0u; corner < corners.size(); ++corner)
				{
					const bool inside = InsideCascade(output.ViewProjection[index], corners[corner]);
					CHECK_MESSAGE(
						inside, "cascade ", index, ": slice corner ", corner, " at ", corners[corner], " is outside the cascade's volume");
				}
			}
		}

		SUBCASE("texel snapping puts the world origin on a texel boundary")
		{
			// Step 6's guarantee, stated the way the shader sees it: after snapping,
			// the world origin's texel coordinate is a whole number, so the light
			// grid is pinned to the world rather than to wherever the camera
			// happened to be. Without the snap the fraction is whatever the camera
			// position gives it.
			const glm::vec3 lights[4] = {
				glm::vec3{ 0.0f,  1.0f,  0.0f },
                DefaultDirectionToLight, glm::vec3{ -0.7f, 0.2f,  0.7f },
                glm::vec3{ 0.1f,  -0.9f, 0.4f }
			};
			const glm::vec3 eyes[4] = {
				DefaultEye, glm::vec3{ 12.5f,   0.25f, -7.75f },
                 glm::vec3{ -3.125f, 44.0f, 2.5f   },
                 glm::vec3{ 100.0f,  1.0f,  100.0f }
			};
			for (uint32_t lightIndex = 0u; lightIndex < 4u; ++lightIndex)
			{
				for (uint32_t eyeIndex = 0u; eyeIndex < 4u; ++eyeIndex)
				{
					Basalt::CascadeFitOutput output;
					Basalt::FitCascades(
						MakeInput(eyes[eyeIndex], eyes[eyeIndex] + glm::vec3{ 0.0f, 0.0f, -1.0f }, lights[lightIndex]), output);
					for (uint32_t index = 0u; index < output.CascadeCount; ++index)
					{
						const glm::vec2 origin = TexelPosition(output.ViewProjection[index], 2048.0f, glm::vec3{ 0.0f });
						const bool onBoundary =
							std::abs(origin.x - std::round(origin.x)) < 1e-2f && std::abs(origin.y - std::round(origin.y)) < 1e-2f;
						CHECK_MESSAGE(onBoundary, "light ", lightIndex, " eye ", eyeIndex, " cascade ", index, ": the origin is at texel (",
							origin.x, ", ", origin.y, "), which is not on a boundary");
					}
				}
			}
		}

		SUBCASE("a camera translation shifts the map by whole texels")
		{
			// Section 6.8.3 step 6's guarantee, and the reason it exists.
			//
			// A world point's texel offset from the origin cannot depend on where
			// the camera is: translating the camera translates the light view, an
			// orthographic projection is affine, and the sphere's size is quantised
			// to 1/16 m. Snapping then puts the origin on a texel boundary, so any
			// two fits agree on that offset and a fixed world point's texel
			// coordinate moves by a whole number of texels no matter how far or how
			// fractionally the camera moved. The map is the same picture shifted by
			// whole texels, so a sample never lands differently between two texels
			// from one frame to the next -- which is what shimmering is.
			const Basalt::CascadeFitInput input = MakeInput();
			Basalt::CascadeFitOutput reference;
			Basalt::FitCascades(input, reference);

			// Whole texels, fractions, and one far enough that the sphere is likely
			// to have been re-quantised anyway.
			for (float texels : { 1.0f, -1.0f, 3.0f, 0.5f, -0.5f, 0.25f, 17.25f })
			{
				for (uint32_t axis = 0u; axis < 2u; ++axis)
				{
					const glm::vec3 direction = LightAxis(input, axis);
					const glm::vec3 delta = direction * reference.TexelWorldSize[0] * texels;
					Basalt::CascadeFitOutput output;
					Basalt::FitCascades(MakeInput(DefaultEye + delta, DefaultTarget + delta), output);

					// The premise of the comparison: the camera moved by less than a
					// quantum of the sphere, so the sphere kept its quantised size
					// and the two maps have the same texel world size. If that ever
					// stops holding, the texel counts below are meaningless, so it is
					// checked rather than assumed.
					const bool sameSize = output.SphereRadii[0] == doctest::Approx(reference.SphereRadii[0]).epsilon(Epsilon);
					CHECK_MESSAGE(sameSize, "axis ", axis, " at ", texels, " texels: the sphere changed size under a camera move of ",
						output.SphereRadii[0], " from ", reference.SphereRadii[0]);

					const glm::vec3 sample{ 3.25f, 1.5f, -4.75f };
					const glm::vec2 before = TexelPosition(reference.ViewProjection[0], 2048.0f, sample);
					const glm::vec2 after = TexelPosition(output.ViewProjection[0], 2048.0f, sample);
					const glm::vec2 shift = after - before;
					const bool wholeTexels =
						std::abs(shift.x - std::round(shift.x)) < 1e-2f && std::abs(shift.y - std::round(shift.y)) < 1e-2f;
					CHECK_MESSAGE(wholeTexels, "axis ", axis, " at ", texels, " texels: the map shifted by (", shift.x, ", ", shift.y,
						") texels, which is not whole");

					// A whole-texel move really does move the map by that many texels,
					// in the direction the camera moved away from, so the check above
					// is not passing because both fits landed on the same grid.
					const bool isWhole = std::abs(texels - std::round(texels)) < Epsilon;
					if (isWhole)
					{
						const float expected = -texels;
						const glm::vec2 expectedShift = axis == 0u ? glm::vec2{ expected, 0.0f } : glm::vec2{ 0.0f, expected };
						const bool asExpected = std::abs(shift.x - expectedShift.x) < 1e-2f && std::abs(shift.y - expectedShift.y) < 1e-2f;
						CHECK_MESSAGE(asExpected, "axis ", axis, " at ", texels, " texels: the map shifted by (", shift.x, ", ", shift.y,
							") texels, expected (", expectedShift.x, ", ", expectedShift.y, ")");
					}

					// A fractional move cannot be predicted without knowing where the
					// origin's unsnapped texel coordinate was -- that is the fraction
					// the rounding discards -- but it cannot travel further than the
					// camera did, rounded up to a whole texel. Rounding 0.25 to a whole
					// texel is the point: a quarter-texel camera move produces a whole
					// texel of map movement rather than a resample.
					const float bound = std::ceil(std::abs(texels)) + 1e-3f;
					const bool withinBound = std::abs(shift.x) <= bound && std::abs(shift.y) <= bound;
					CHECK_MESSAGE(withinBound, "axis ", axis, " at ", texels, " texels: the map shifted by (", shift.x, ", ", shift.y,
						") texels, more than the camera moved");
				}
			}
		}

		SUBCASE("a shadow distance inside the near clip fits nothing")
		{
			Basalt::CascadeFitInput input = MakeInput();
			input.ShadowDistance = 0.25f; // inside NearClip of 0.5
			Basalt::CascadeFitOutput output;
			Basalt::FitCascades(input, output);

			// The frame has no directional shadows instead of four degenerate ones:
			// the caller leaves ShadowIndex at NoShadowIndex and section 6.8.5 step 1
			// reports every pixel lit, which is the same answer.
			CHECK(output.CascadeCount == 0u);
			CHECK(output.ShadowDistance == doctest::Approx(0.0f).epsilon(Epsilon));
			CHECK(output.TexelWorldSize[0] == doctest::Approx(0.0f).epsilon(Epsilon));
			CHECK(output.ViewProjection[0] == glm::mat4(0.0f));

			// A shadow distance beyond the far clip is clamped to it rather than
			// fitting a volume nothing can reach.
			input.ShadowDistance = 5000.0f;
			Basalt::FitCascades(input, output);
			CHECK(output.CascadeCount == Basalt::MaxCascadeCount);
			CHECK(output.ShadowDistance == doctest::Approx(input.FarClip).epsilon(Epsilon));
			CHECK(output.Splits[Basalt::MaxCascadeCount - 1u] == doctest::Approx(input.FarClip).epsilon(Epsilon));
		}

		SUBCASE("an orthographic camera fits the same rectangle at every depth")
		{
			Basalt::CascadeFitInput input = MakeInput();
			input.IsOrthographic = true;
			input.OrthographicHeight = 20.0f;
			input.NearClip = 1.0f;
			Basalt::CascadeFitOutput output;
			Basalt::FitCascades(input, output);

			// Every slice has the same half extents, so the bounding spheres differ
			// only in where they are centred, and cascade 0 -- whose slice is the
			// thinnest -- gets the smallest sphere.
			CHECK(output.CascadeCount == Basalt::MaxCascadeCount);
			CHECK(output.SphereRadii[0] <= output.SphereRadii[1]);
			CHECK(output.SphereRadii[1] <= output.SphereRadii[2]);
			CHECK(output.SphereRadii[2] <= output.SphereRadii[3]);
			for (uint32_t index = 0u; index < output.CascadeCount; ++index)
			{
				// The rectangle is 20 m tall and 20 * 16/9 wide, so no sphere can be
				// smaller than half its diagonal.
				const float halfDiagonal = 0.5f * std::sqrt(20.0f * 20.0f + (20.0f * 16.0f / 9.0f) * (20.0f * 16.0f / 9.0f));
				CHECK(output.SphereRadii[index] >= halfDiagonal - Epsilon);
				CHECK(InsideCascade(output.ViewProjection[index], output.SphereCenters[index]));
			}
		}
	}

	TEST_CASE("Shadows: quality preset table")
	{
		// Section 6.10.6's table is a contract: the golden `Renderer: golden quality
		// presets` shows what the shadow rows look like, but only this test says which
		// number each cell holds, and it holds without a GPU. A cell that drifts would
		// otherwise be caught only by a golden changing, which reads as noise.
		//
		// The rows are written out per preset rather than as four arrays, so that a
		// reader comparing this with the table of 6.10.6 can read a column.
		SUBCASE("Low")
		{
			const Basalt::ShadowPreset preset = Basalt::GetShadowPreset(Basalt::FrameQuality::Low);
			CHECK(preset.CascadeResolution == 1024u);
			CHECK(preset.CascadeCap == 2u);
			CHECK(preset.ShadowQuality == 0u);
			CHECK(preset.SpotAtlasResolution == 1024u);
			CHECK(preset.SpotShadowCap == 4u);
			CHECK(preset.PointResolution == 256u);
			CHECK(preset.PointShadowCap == 1u);
		}

		SUBCASE("Medium, the default")
		{
			const Basalt::ShadowPreset preset = Basalt::GetShadowPreset(Basalt::FrameQuality::Medium);
			CHECK(preset.CascadeResolution == 2048u);
			CHECK(preset.CascadeCap == 4u);
			CHECK(preset.ShadowQuality == 1u);
			CHECK(preset.BlockerSampleCount == 16u);
			CHECK(preset.FilterSampleCount == 16u);
			CHECK(preset.MaxPenumbraTexels == 16u);
			CHECK(preset.SpotAtlasResolution == 2048u);
			CHECK(preset.SpotShadowCap == 8u);
			CHECK(preset.PointResolution == 512u);
			CHECK(preset.PointShadowCap == 2u);

			// The default of section 6.10.6 and of the specification are the same
			// preset, so a renderer that was never told a quality draws Medium.
			Basalt::SceneRendererSpecification specification;
			CHECK(specification.Quality == Basalt::FrameQuality::Medium);
		}

		SUBCASE("High")
		{
			const Basalt::ShadowPreset preset = Basalt::GetShadowPreset(Basalt::FrameQuality::High);
			// High changes only the penumbra: the cascade map stays at Medium's size
			// and only the filter search widens, which is why the golden pair
			// High -> Ultra moves the most after Low -> Medium.
			CHECK(preset.CascadeResolution == 2048u);
			CHECK(preset.CascadeCap == 4u);
			CHECK(preset.ShadowQuality == 1u);
			CHECK(preset.BlockerSampleCount == 16u);
			CHECK(preset.FilterSampleCount == 32u);
			CHECK(preset.MaxPenumbraTexels == 16u);
			CHECK(preset.SpotAtlasResolution == 4096u);
			CHECK(preset.SpotShadowCap == 16u);
			CHECK(preset.PointResolution == 512u);
			CHECK(preset.PointShadowCap == 4u);
		}

		SUBCASE("Ultra")
		{
			const Basalt::ShadowPreset preset = Basalt::GetShadowPreset(Basalt::FrameQuality::Ultra);
			CHECK(preset.CascadeResolution == 4096u);
			CHECK(preset.CascadeCap == 4u);
			CHECK(preset.ShadowQuality == 1u);
			CHECK(preset.BlockerSampleCount == 32u);
			CHECK(preset.FilterSampleCount == 48u);
			CHECK(preset.MaxPenumbraTexels == 16u);
			CHECK(preset.SpotAtlasResolution == 4096u);
			CHECK(preset.SpotShadowCap == 16u);
			CHECK(preset.PointResolution == 1024u);
			CHECK(preset.PointShadowCap == 4u);
		}

		SUBCASE("every preset runs no more shadowed lights than the caps allow")
		{
			// Section 6.8.1's textures are sized by the preset and never by the
			// scene, so a cap above the texture would be a light drawing into a layer
			// that does not exist. Four cascade layers and four point cubes are all
			// the frame resources ever make, whatever the preset says.
			for (const Basalt::FrameQuality quality :
				{ Basalt::FrameQuality::Low, Basalt::FrameQuality::Medium, Basalt::FrameQuality::High, Basalt::FrameQuality::Ultra })
			{
				const Basalt::ShadowPreset preset = Basalt::GetShadowPreset(quality);
				CHECK(preset.CascadeCap <= Basalt::CascadeShadowLayerCount);
				CHECK(preset.PointShadowCap <= Basalt::PointShadowCubeCount);
				CHECK(preset.ShadowQuality <= 1u);
				CHECK(preset.CascadeResolution > 0u);
				CHECK(preset.SpotAtlasResolution > 0u);
				CHECK(preset.PointResolution > 0u);
			}
		}
	}

	TEST_CASE("Shadows: spot atlas allocation")
	{
		// Section 6.8.6's allocator is pure arithmetic over a 64-leaf quadtree, so it
		// is tested without a device: what it decides is which light gets how much of
		// the atlas, and a wrong answer there is a shadow in the wrong place rather
		// than a crash.
		const uint32_t atlas = 1024;
		// Section 6.8.6's deepest level is a sixteenth of the atlas, so a sixteenth is
		// the allocator's unit and every tile below it is a whole multiple of it.
		const uint32_t leaf = atlas / 16u;

		SUBCASE("importance picks the tile size")
		{
			// Section 6.8.6's table: 0.5 and above is a quarter, 0.15 and above an
			// eighth, everything below a sixteenth. The two boundaries are the ones
			// worth testing, because >= rather than > is what makes them exclusive.
			CHECK(Basalt::SpotTileLevelForImportance(0.5f) == Basalt::SpotTileLevel::Large);
			CHECK(Basalt::SpotTileLevelForImportance(0.499f) == Basalt::SpotTileLevel::Medium);
			CHECK(Basalt::SpotTileLevelForImportance(0.15f) == Basalt::SpotTileLevel::Medium);
			CHECK(Basalt::SpotTileLevelForImportance(0.149f) == Basalt::SpotTileLevel::Small);
			CHECK(Basalt::SpotTileLevelForImportance(0.0f) == Basalt::SpotTileLevel::Small);

			Basalt::SpotShadowRequest large;
			large.Importance = 0.9f;
			Basalt::SpotShadowRequest medium;
			medium.Importance = 0.2f;
			Basalt::SpotShadowRequest small;
			small.Importance = 0.01f;
			const std::vector<Basalt::SpotShadowRequest> requests{ large, medium, small };
			const Basalt::SpotShadowLayout layout = Basalt::LayoutSpotShadows(requests, atlas, 8);

			REQUIRE_MESSAGE(layout.Allocations.size() == 3u, "three requests, got ", layout.Allocations.size());
			CHECK_MESSAGE(
				layout.Allocations[0].Size == leaf * 4u, "a quarter of the screen asks for A/4, got ", layout.Allocations[0].Size);
			CHECK_MESSAGE(layout.Allocations[1].Size == leaf * 2u, "a sixth of the screen asks for A/8, got ", layout.Allocations[1].Size);
			CHECK_MESSAGE(layout.Allocations[2].Size == leaf, "everything else asks for A/16, got ", layout.Allocations[2].Size);
			CHECK(layout.Unshadowed.empty());
		}

		SUBCASE("tiles never overlap and stay inside the atlas")
		{
			// 16 x 16 sixteenths fill the atlas, so 257 small requests ask for one more
			// tile than exists. Overlaps would show up as two lights' shadows bleeding
			// into each other's tile, which is the failure mode worth ruling out.
			std::vector<Basalt::SpotShadowRequest> requests;
			for (uint32_t index = 0u; index < 257u; ++index)
			{
				Basalt::SpotShadowRequest request;
				request.Importance = 0.01f;
				request.LightIndex = index;
				requests.push_back(request);
			}
			const Basalt::SpotShadowLayout layout = Basalt::LayoutSpotShadows(requests, atlas, 257);

			CHECK_MESSAGE(
				layout.Allocations.size() == Basalt::SpotAtlasLeafCount, "256 sixteenths fill the atlas, got ", layout.Allocations.size());
			REQUIRE_MESSAGE(layout.Unshadowed.size() == 1u, "the 257th light is unshadowed, got ", layout.Unshadowed.size());
			CHECK(layout.Unshadowed[0] == 256u);

			// Every leaf of the atlas is claimed at most once, and all of them are.
			std::vector<uint32_t> claims(atlas * atlas, 0u);
			for (const Basalt::SpotAtlasAllocation& allocation : layout.Allocations)
			{
				CHECK_MESSAGE(allocation.Left + allocation.Size <= atlas, "tile (", allocation.Left, ", ", allocation.Top, ") runs ",
					allocation.Size, " texels wide past the atlas");
				CHECK_MESSAGE(allocation.Top + allocation.Size <= atlas, "tile (", allocation.Left, ", ", allocation.Top, ") runs ",
					allocation.Size, " texels down past the atlas");
				for (uint32_t y = allocation.Top; y < allocation.Top + allocation.Size; ++y)
				{
					for (uint32_t x = allocation.Left; x < allocation.Left + allocation.Size; ++x)
					{
						++claims[y * atlas + x];
					}
				}
			}
			uint32_t claimed = 0u;
			for (uint32_t index = 0u; index < claims.size(); ++index)
			{
				CHECK_MESSAGE(
					claims[index] <= 1u, "atlas texel ", index % atlas, ", ", index / atlas, " belongs to ", claims[index], " tiles");
				claimed += claims[index] == 1u ? 1u : 0u;
			}
			CHECK_MESSAGE(claimed == atlas * atlas, "every texel of the atlas was claimed exactly once, got ", claimed);
		}

		SUBCASE("a request whose level is full retries one level down")
		{
			// Section 6.8.6's allocator: "take a free node at level L; else split the
			// smallest free node above L; else retry at level L+1 (smaller)". Reaching
			// that third step needs an atlas that is fragmented rather than merely full,
			// so this builds one: sixteen sixteenths fill the atlas's first leaf row,
			// which blocks every quarter that touches it; twelve quarters fill the other
			// twelve, which blocks the remaining four. The thirteenth quarter has no
			// room at its own level, and no eighth in the first two leaf rows either, so
			// it takes the first eighth one row below -- a smaller shadow rather than
			// none.
			std::vector<Basalt::SpotShadowRequest> requests;
			for (uint32_t index = 0u; index < 16u; ++index)
			{
				Basalt::SpotShadowRequest small;
				small.Importance = 0.01f;
				requests.push_back(small);
			}
			for (uint32_t index = 0u; index < 12u; ++index)
			{
				Basalt::SpotShadowRequest large;
				large.Importance = 0.9f;
				requests.push_back(large);
			}
			Basalt::SpotShadowRequest thirteenth;
			thirteenth.Importance = 0.9f;
			requests.push_back(thirteenth);

			const Basalt::SpotShadowLayout layout = Basalt::LayoutSpotShadows(requests, atlas, 29);
			REQUIRE_MESSAGE(layout.Allocations.size() == 29u, "every light was shadowed, got ", layout.Allocations.size());
			CHECK(layout.Allocations[0].Size == leaf);
			CHECK(layout.Allocations[16].Size == leaf * 4u);
			CHECK_MESSAGE(layout.Allocations[28].Size == leaf * 2u, "the thirteenth quarter settled for an eighth, got ",
				layout.Allocations[28].Size);
			CHECK_MESSAGE(layout.Allocations[28].Top == 2u * leaf, "and it is the first eighth below the full leaf row, at ",
				layout.Allocations[28].Top);
			CHECK(layout.Allocations[28].Left == 0u);
		}

		SUBCASE("the preset's cap is the ceiling")
		{
			std::vector<Basalt::SpotShadowRequest> requests;
			for (uint32_t index = 0u; index < 20u; ++index)
			{
				Basalt::SpotShadowRequest request;
				request.Importance = static_cast<float>(index) / 20.0f;
				requests.push_back(request);
			}
			const Basalt::SpotShadowLayout layout = Basalt::LayoutSpotShadows(requests, atlas, 4);

			CHECK_MESSAGE(layout.Allocations.size() == 4u, "the cap of 4 was honoured, got ", layout.Allocations.size());
			CHECK_MESSAGE(layout.Unshadowed.size() == 16u, "the other 16 are unshadowed, got ", layout.Unshadowed.size());
		}

		SUBCASE("the caller's order decides, not the scene's")
		{
			// Section 6.8.6 sorts by importance and allocates in that order, so the
			// allocator has to take them as given. Reversed here: the first request is
			// the least important, and it still gets the corner.
			Basalt::SpotShadowRequest weak;
			weak.Importance = 0.01f;
			Basalt::SpotShadowRequest strong;
			strong.Importance = 0.9f;
			const std::vector<Basalt::SpotShadowRequest> requests{ weak, strong };
			const Basalt::SpotShadowLayout layout = Basalt::LayoutSpotShadows(requests, atlas, 8);

			REQUIRE_MESSAGE(layout.Allocations.size() == 2u, "both were shadowed, got ", layout.Allocations.size());
			CHECK_MESSAGE(
				layout.Allocations[0].Size == leaf, "the first request in the list is served first, got ", layout.Allocations[0].Size);
			CHECK(layout.Allocations[0].RequestIndex == 0u);
			CHECK(layout.Allocations[1].RequestIndex == 1u);
		}

		SUBCASE("the light's index travels with its tile")
		{
			// The allocation is what WriteLights turns into a spot's ShadowIndex, so a
			// tile that points at the wrong light shadows one light with another's map.
			Basalt::SpotShadowRequest request;
			request.Importance = 0.2f;
			request.LightIndex = 7u;
			const Basalt::SpotShadowLayout layout = Basalt::LayoutSpotShadows({ request }, atlas, 8);

			REQUIRE_MESSAGE(layout.Allocations.size() == 1u, "one tile, got ", layout.Allocations.size());
			CHECK(layout.Allocations[0].LightIndex == 7u);
			CHECK(layout.Allocations[0].RequestIndex == 0u);
			CHECK(layout.AtlasResolution == atlas);
		}
	}
}

TEST_SUITE("Gpu")
{
	TEST_CASE("Shadows: stabilisation")
	{
		// 13-Testing.md section 13.3.2: a scene with a directional light, the camera
		// moved by 0.3 texel-world-sizes, the frame re-rendered, and cascade 0's map
		// byte-identical.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		Basalt::VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		REQUIRE(Basalt::Renderer::Initialize(context.GetGraphicsDevice(), fileSystem).IsOk());

		Basalt::BuiltinAssets::Register(assets, &context.GetGraphicsDevice());
		const Basalt::BuiltinMeshData cube = Basalt::BuiltinMeshes::BuildCube();
		const Basalt::Ref<Basalt::Mesh> cubeMesh = Basalt::CreateRef<Basalt::Mesh>();
		cubeMesh->SetData(cube.Positions, cube.Attributes, cube.Indices, cube.Submeshes, {});
		REQUIRE(Basalt::MeshGpu::Upload(context.GetGraphicsDevice(), *cubeMesh).IsOk());
		assets.Register(cubeMesh, Basalt::AssetType::Mesh, "Meshes/Cube", StabilisationCube);

		const Basalt::Ref<Basalt::Material> material = Basalt::CreateRef<Basalt::Material>();
		Basalt::MaterialParameters parameters;
		parameters.BaseColor = glm::vec4(0.8f, 0.8f, 0.8f, 1.0f);
		parameters.Metallic = 0.0f;
		parameters.Roughness = 0.6f;
		material->SetParameters(parameters);
		assets.Register(material, Basalt::AssetType::Material, "Materials/Opaque", StabilisationMaterial);

		// A camera and a sun over a few cubes. The light comes from above and to one
		// side, so no cascade of the fit is degenerate and the casters' shadows fall
		// across the map rather than straight under them.
		const glm::vec3 directionToLight = glm::normalize(glm::vec3{ 0.4f, 0.8f, 0.45f });
		const glm::vec3 cameraPosition{ 0.0f, 0.0f, 6.0f };

		Basalt::Scene scene;
		Basalt::Entity sun = scene.CreateEntity("Sun");
		Basalt::DirectionalLightComponent& sunlight = sun.AddComponent<Basalt::DirectionalLightComponent>();
		sunlight.CastShadows = true;
		sunlight.ShadowDistance = 50.0f;
		sunlight.CascadeCount = 4;
		// The sun's direction is +Z of the entity's rotation.
		sun.GetOrAddComponent<Basalt::TransformComponent>().Rotation = glm::quatLookAtLH(directionToLight, glm::vec3{ 0.0f, 1.0f, 0.0f });
		scene.NotifyTransformChanged(sun);

		Basalt::Entity camera = scene.CreateEntity("Camera");
		Basalt::CameraComponent& cameraComponent = camera.AddComponent<Basalt::CameraComponent>();
		cameraComponent.FieldOfView = 50.0f;
		cameraComponent.ClearColor = glm::vec4(0.05f, 0.05f, 0.08f, 1.0f);
		camera.GetOrAddComponent<Basalt::TransformComponent>().Translation = cameraPosition;
		scene.NotifyTransformChanged(camera);

		const std::array<glm::vec3, 3u> cubePositions{
			glm::vec3{ 0.0f,  0.0f, 0.0f  },
			glm::vec3{ 2.0f,  0.0f, -1.0f },
			glm::vec3{ -2.0f, 1.0f, 1.0f  },
		};
		for (uint32_t index = 0; index < cubePositions.size(); ++index)
		{
			Basalt::Entity entity = scene.CreateEntity("Cube" + std::to_string(index));
			Basalt::TransformComponent& transform = entity.GetOrAddComponent<Basalt::TransformComponent>();
			transform.Translation = cubePositions[index];
			scene.NotifyTransformChanged(entity);
			Basalt::MeshComponent& meshComponent = entity.AddComponent<Basalt::MeshComponent>();
			meshComponent.Mesh = StabilisationCube;
			meshComponent.Materials = { StabilisationMaterial };
		}

		constexpr uint32_t width = 320;
		constexpr uint32_t height = 180;
		Basalt::SceneRendererSpecification specification;
		specification.DebugName = "ShadowStabilisation";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		Basalt::SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		auto render = [&]()
		{
			Basalt::RenderScene renderScene;
			Basalt::TransformSystem::Update(scene);
			scene.BuildRenderScene(renderScene, &assets, width, height);
			sceneRenderer.Render(renderScene);
			return renderScene;
		};

		render();
		const Basalt::CascadeFitOutput& fit = sceneRenderer.GetCascadeFit();
		REQUIRE(fit.CascadeCount > 0u);

		nvrhi::ITexture* map = sceneRenderer.GetCascadeShadowMap();
		REQUIRE(map != nullptr);
		const uint32_t resolution = map->getDesc().width;
		REQUIRE(resolution == map->getDesc().height);
		// 1024, 2048 or 4096: section 6.10.6's table, and the readback of 4096 would
		// be 64 MB, so the test says which of them it ran at.
		INFO("cascade resolution: ", resolution);

		const std::vector<uint8_t> first = ReadBackCascadeLayer(context.GetDevice(), map, 0u, resolution);
		REQUIRE(first.size() == static_cast<size_t>(resolution) * resolution * sizeof(float));

		// Not two empty maps: something cast.
		const uint32_t writtenTexels = CountDepthTexels(first);
		CHECK_MESSAGE(writtenTexels > 0u, "the cascade-0 map is entirely the clear value");
		INFO("texels written: ", writtenTexels);

		// The move: 0.3 of a cascade-0 texel, across the light.
		const float texelWorldSize = fit.TexelWorldSize[0];
		REQUIRE(texelWorldSize > 0.0f);
		const float moveDistance = 0.3f * texelWorldSize;

		// The light view's right axis, which is the shadow map's own horizontal axis.
		const glm::vec3 lightForward = -directionToLight;
		const glm::vec3 lightRight = glm::normalize(glm::cross(lightForward, glm::vec3{ 0.0f, 1.0f, 0.0f }));

		// Which way along it: towards the texel boundary the world origin's texel
		// position is nearest to, so that step 6's rounding cannot flip. Moving the
		// camera along +lightRight moves the origin's texel position by -0.3 texels
		// exactly, and by +0.3 the other way.
		const glm::vec2 originTexels = TexelPosition(fit.ViewProjection[0], static_cast<float>(resolution), glm::vec3{ 0.0f });
		const float fractional = originTexels.x - std::round(originTexels.x);
		const bool moveUp = fractional > 0.0f;
		const glm::vec3 offset = lightRight * (moveUp ? -moveDistance : moveDistance);
		INFO("world origin at texel ", originTexels.x, ", moving ", moveUp ? "down" : "up");

		camera.GetOrAddComponent<Basalt::TransformComponent>().Translation = cameraPosition + offset;
		scene.NotifyTransformChanged(camera);
		render();

		const std::vector<uint8_t> second = ReadBackCascadeLayer(context.GetDevice(), map, 0u, resolution);
		REQUIRE(second.size() == first.size());

		// The claim of the row, byte for byte.
		bool identical = first == second;
		uint32_t differingBytes = 0;
		for (size_t index = 0; index < first.size() && differingBytes < 64u; ++index)
		{
			if (first[index] != second[index])
			{
				++differingBytes;
			}
		}
		CHECK_MESSAGE(identical, "the cascade-0 map changed under a 0.3-texel camera move; first differing byte at " << differingBytes);

		// And the fit really did not move: the same radius and the same sphere centre
		// to within the move itself. If either had changed the byte comparison above
		// would have been comparing two different shadow maps.
		const Basalt::CascadeFitOutput& moved = sceneRenderer.GetCascadeFit();
		CHECK(moved.CascadeCount == fit.CascadeCount);
		CHECK(std::abs(moved.SphereRadii[0] - fit.SphereRadii[0]) <= 1e-6f);
		const float centreTravel = glm::length(moved.SphereCenters[0] - fit.SphereCenters[0]);
		CHECK_MESSAGE(centreTravel <= moveDistance * 1.5f,
			"the fitted sphere's centre moved " << centreTravel << " m for a " << moveDistance << " m camera move");

		Basalt::Renderer::Shutdown();
	}

	TEST_CASE("Renderer: golden shadows")
	{
		// 13-Testing.md section 13.3.2: the shadow golden of M7. Casters at three
		// distances, so that the penumbra of the nearest one is wide and the far one's
		// is nearly sharp. The sun is low and almost side-on so the shadows run across
		// the frame rather than away from it, and the shadow distance is 54 m, which
		// puts the third of four cascade splits at 18.5 m: exactly where the middle
		// caster's shadow crosses the ground. A blend band (06-Renderer.md 6.8.5 step
		// 3) only changes pixels where two neighbouring cascades disagree, so a scene
		// whose shadows never reach a split would not show one. 13-Testing.md 13.5.3
		// measures what the band is worth here.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		Basalt::VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		REQUIRE(Basalt::Renderer::Initialize(context.GetGraphicsDevice(), fileSystem).IsOk());
		Basalt::BuiltinAssets::Register(assets, &context.GetGraphicsDevice());
		const ShadowAssets shadowAssets = RegisterShadowAssets(assets);

		Basalt::Scene scene;
		AddShadowGoldenScene(scene, shadowAssets);

		constexpr uint32_t width = 640;
		constexpr uint32_t height = 360;
		Basalt::SceneRendererSpecification specification;
		specification.DebugName = "ShadowGolden";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		Basalt::SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		const Basalt::Testing::Image image = context.CaptureScene(
			sceneRenderer,
			[&](uint32_t frameNumber)
			{
				Basalt::RenderScene renderScene;
				Basalt::TransformSystem::Update(scene);
				scene.BuildRenderScene(renderScene, &assets, width, height);
				INFO("frame ", frameNumber);
				return renderScene;
			},
			width, height, 60);

		context.CheckGolden(image, "Renderer_Shadows");

		Basalt::Renderer::Shutdown();
	}

	TEST_CASE("Renderer: golden quality presets")
	{
		// 13-Testing.md 13.3.2: the shadow test scene captured once per quality
		// preset, and 6.10.6's table decides what may differ between the four. The
		// shadow rows of that table are the only ones that exist until M8, so this
		// golden is the picture of them: cascade resolution and count (1024 and 2 at
		// Low, 2048 and 4 above it), SHADOW_QUALITY (the 3x3 PCF of 6.8.4 at Low, PCSS
		// everywhere else) and the PCSS sample counts (16/16, 16/32, 32/48).
		//
		// One renderer walks the four presets rather than four renderers being built,
		// because 6.10.6 asks that "changing the preset recreates the affected
		// FrameResources at the next Render": the cascade map, the spot atlas and the
		// point cubes are sized by the preset, so a SetQuality has to drop and rebuild
		// them mid-run, and the goldens are only honest if they were drawn by a
		// renderer that really did that.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		Basalt::VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		REQUIRE(Basalt::Renderer::Initialize(context.GetGraphicsDevice(), fileSystem).IsOk());
		Basalt::BuiltinAssets::Register(assets, &context.GetGraphicsDevice());
		const ShadowAssets shadowAssets = RegisterShadowAssets(assets);

		Basalt::Scene scene;
		AddShadowGoldenScene(scene, shadowAssets);

		constexpr uint32_t width = 640;
		constexpr uint32_t height = 360;
		Basalt::SceneRendererSpecification specification;
		specification.DebugName = "QualityGolden";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		Basalt::SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		const auto frameOf = [&](uint32_t)
		{
			Basalt::RenderScene renderScene;
			Basalt::TransformSystem::Update(scene);
			scene.BuildRenderScene(renderScene, &assets, width, height);
			return renderScene;
		};

		const struct
		{
			Basalt::FrameQuality Quality;
			std::string_view Name;
		} presets[] = {
			{ Basalt::FrameQuality::Low,    "Renderer_Quality_Low"    },
			{ Basalt::FrameQuality::Medium, "Renderer_Quality_Medium" },
			{ Basalt::FrameQuality::High,   "Renderer_Quality_High"   },
			{ Basalt::FrameQuality::Ultra,  "Renderer_Quality_Ultra"  },
		};

		std::vector<Basalt::Testing::Image> frames;
		for (const auto& preset : presets)
		{
			sceneRenderer.SetQuality(preset.Quality);
			const Basalt::Testing::Image captured = context.CaptureScene(sceneRenderer, frameOf, width, height, 60);
			frames.push_back(captured);
			REQUIRE(sceneRenderer.GetQuality() == preset.Quality);
			// The resources followed the preset rather than the previous frame's: the
			// cascade map is sized by it, so its edge length says whether a SetQuality
			// really recreated anything. Without this the three captures that share a
			// resolution would pass on the strength of the previous frame's resources.
			nvrhi::ITexture* cascadeMap = sceneRenderer.GetCascadeShadowMap();
			REQUIRE(cascadeMap != nullptr);
			REQUIRE(cascadeMap->getDesc().width == GetShadowPreset(preset.Quality).CascadeResolution);
			context.CheckGolden(frames.back(), preset.Name);
		}

		// 16-ImplementationPlan.md M7.6 asks for visible shadow differences, which a
		// set of four identical goldens would not show. Consecutive presets differ by
		// one row of 6.10.6's table at a time, so the floor is per pair and not one
		// number for the whole: Low to Medium changes the cascade count and the
		// filtering, Medium to High only the filter sample count, High to Ultra the
		// cascade resolution and both counts.
		//
		// The comparison of 13.5.3 measures two frames as if one were a golden; only
		// its statistics are wanted here, not its verdict.
		const Basalt::Testing::ImageCompareSettings settings = Basalt::Testing::GetStrictImageCompareSettings();
		const std::string_view transitions[] = { "Low -> Medium", "Medium -> High", "High -> Ultra" };
		const int32_t minimumDifferingPixels[] = { 1500, 300, 1200 };
		for (size_t index = 1; index < frames.size(); ++index)
		{
			const Basalt::Testing::ImageCompareResult result = Basalt::Testing::CompareImages(frames[index - 1], frames[index], settings);
			REQUIRE(result.SizesMatch);
			INFO(transitions[index - 1]);
			INFO("differing pixels: ", result.DifferingPixelCount);
			INFO("max channel difference: ", result.MaxChannelDifference);
			CHECK(result.DifferingPixelCount >= minimumDifferingPixels[index - 1]);
			CHECK(result.MaxChannelDifference >= 16);
		}

		Basalt::Renderer::Shutdown();
	}

	TEST_CASE("Shadows: spot light casts")
	{
		// The whole of section 6.8.6 seen from the outside: a spot light that casts,
		// a caster between it and the floor, and the floor behind the caster. Nothing
		// here assumes where the shadow lands -- the frame is rendered twice, once with
		// the light casting and once without, and the two are compared. Turning the
		// feature off has to change the image, and every pixel it changes has to get
		// darker, which is what "a shadow" means and what no assertion about a pixel
		// value could show as directly.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		Basalt::VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		REQUIRE(Basalt::Renderer::Initialize(context.GetGraphicsDevice(), fileSystem).IsOk());
		Basalt::BuiltinAssets::Register(assets, &context.GetGraphicsDevice());
		const ShadowAssets shadowAssets = RegisterShadowAssets(assets);

		Basalt::Scene scene;
		// A floor and one caster on it, 6 m below a light that points straight down.
		AddBox(scene, "Ground", shadowAssets, glm::vec3{ 0.0f, -0.5f, 0.0f }, glm::vec3{ 20.0f, 1.0f, 20.0f });
		AddBox(scene, "Caster", shadowAssets, glm::vec3{ 0.0f, 1.0f, 0.0f }, glm::vec3{ 2.0f, 2.0f, 2.0f });

		Basalt::Entity spot = scene.CreateEntity("Spot");
		Basalt::TransformComponent& spotTransform = spot.GetOrAddComponent<Basalt::TransformComponent>();
		// Behind the caster and above it, so the shadow falls towards the camera and
		// onto floor the camera can see. A light straight over the caster would cast
		// straight down, and its shadow would hide under the caster.
		spotTransform.Translation = glm::vec3{ 0.0f, 6.0f, -5.0f };
		spotTransform.Rotation = glm::quat(CameraRotation(spotTransform.Translation, glm::vec3{ 0.0f, 0.0f, 0.0f }));
		scene.NotifyTransformChanged(spot);
		Basalt::SpotLightComponent& spotComponent = spot.GetOrAddComponent<Basalt::SpotLightComponent>();
		spotComponent.Color = glm::vec3(1.0f);
		spotComponent.Intensity = 300.0f;
		spotComponent.Range = 20.0f;
		// A cone wide enough to cover the caster and the floor around it, and a source
		// radius of zero so the penumbra is not what is being measured.
		spotComponent.InnerAngle = 30.0f;
		spotComponent.OuterAngle = 45.0f;
		spotComponent.SourceRadius = 0.0f;
		spotComponent.CastShadows = true;

		Basalt::Entity camera = scene.CreateEntity("Camera");
		Basalt::CameraComponent& cameraComponent = camera.AddComponent<Basalt::CameraComponent>();
		cameraComponent.FieldOfView = 50.0f;
		cameraComponent.NearClip = 0.1f;
		cameraComponent.FarClip = 200.0f;
		cameraComponent.ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		Basalt::TransformComponent& cameraTransform = camera.GetOrAddComponent<Basalt::TransformComponent>();
		cameraTransform.Translation = glm::vec3{ 0.0f, 5.0f, 12.0f };
		cameraTransform.Rotation = glm::quat(CameraRotation(cameraTransform.Translation, glm::vec3{ 0.0f, 0.0f, 0.0f }));
		scene.NotifyTransformChanged(camera);

		constexpr uint32_t width = 640;
		constexpr uint32_t height = 360;
		Basalt::SceneRendererSpecification specification;
		specification.DebugName = "SpotShadow";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		Basalt::SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		const auto frameOf = [&](uint32_t)
		{
			Basalt::RenderScene renderScene;
			Basalt::TransformSystem::Update(scene);
			scene.BuildRenderScene(renderScene, &assets, width, height);
			return renderScene;
		};

		const Basalt::Testing::Image shadowed = context.CaptureScene(sceneRenderer, frameOf, width, height);

		// The allocator ran, and the light it shadowed is this light: the atlas has a
		// tile only because something asked for one.
		CHECK_MESSAGE(sceneRenderer.GetSpotShadowLayout().Allocations.size() == 1u, "the spot got a tile, got ",
			sceneRenderer.GetSpotShadowLayout().Allocations.size());
		CHECK(sceneRenderer.GetSpotShadowLayout().Unshadowed.empty());

		spotComponent.CastShadows = false;
		const Basalt::Testing::Image unshadowed = context.CaptureScene(sceneRenderer, frameOf, width, height);

		uint32_t darker = 0u;
		uint32_t brighter = 0u;
		double worstDarkening = 0.0;
		for (uint32_t y = 0; y < height; ++y)
		{
			for (uint32_t x = 0; x < width; ++x)
			{
				const double withShadow = Luminance(shadowed, x, y);
				const double withoutShadow = Luminance(unshadowed, x, y);
				if (withShadow + 1e-4 < withoutShadow)
				{
					++darker;
					worstDarkening = std::max(worstDarkening, withoutShadow - withShadow);
				}
				else if (withoutShadow + 1e-4 < withShadow)
				{
					++brighter;
				}
			}
		}

		// A shadow on a 20 m floor under a 2 m cube covers a real part of the frame; a
		// few dozen pixels would be a tile landing in the wrong place rather than a
		// shadow. 640 x 360 is 230400 pixels, so 500 is a fifth of a percent.
		CHECK_MESSAGE(
			darker > 500u, "turning the spot's shadow off changed ", darker, " pixels, all of them brighter by at most ", worstDarkening);
		// The shadow may only take light away. A pixel that got brighter is the tile
		// showing something that was not there before.
		CHECK_MESSAGE(brighter == 0u, brighter, " pixels got brighter when the shadow was turned on");
		// And it has to be a shadow, not a dimming: at least one pixel loses most of
		// what it had.
		CHECK_MESSAGE(worstDarkening > 0.05, "the deepest pixel lost ", worstDarkening, " of its luminance");

		Basalt::Renderer::Shutdown();
	}

	TEST_CASE("Shadows: no acne on a grazing face")
	{
		// 13-Testing.md section 13.3.2. A wall the sun grazes: the face is nearly
		// parallel to the light, so a shadow-map texel spans many texels of depth on
		// it and an uncompensated bias leaves the face striped with its own shadow.
		// Section 6.8.5 step 4 divides the normal offset by the cosine of the
		// incidence for exactly this. The measurement is the spread of the column means
		// of the face: acne is a vertical banding, so it lives in that spread and
		// nowhere else. Nothing else in the frame varies along X -- one flat face, one
		// sun, no gradient -- so a striped frame cannot hide behind a smooth one.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		Basalt::VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		REQUIRE(Basalt::Renderer::Initialize(context.GetGraphicsDevice(), fileSystem).IsOk());
		Basalt::BuiltinAssets::Register(assets, &context.GetGraphicsDevice());
		const ShadowAssets shadowAssets = RegisterShadowAssets(assets);

		// Almost side-on and almost level: the cosine of the incidence on the face is
		// 0.14, so an uncompensated half-texel normal offset relieves a twentieth of a
		// texel of the depth a texel spans there.
		const glm::vec3 directionToLight = glm::normalize(glm::vec3{ -1.0f, 0.06f, 0.14f });

		Basalt::Scene scene;
		AddSun(scene, "Sun", directionToLight, 2.0f, 60.0f);

		Basalt::Entity camera = scene.CreateEntity("Camera");
		Basalt::CameraComponent& cameraComponent = camera.AddComponent<Basalt::CameraComponent>();
		cameraComponent.FieldOfView = 50.0f;
		cameraComponent.NearClip = 0.1f;
		cameraComponent.FarClip = 200.0f;
		cameraComponent.ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		const glm::vec3 eye{ 0.0f, 0.0f, 10.0f };
		Basalt::TransformComponent& cameraTransform = camera.GetOrAddComponent<Basalt::TransformComponent>();
		cameraTransform.Translation = eye;
		cameraTransform.Rotation = glm::quat(CameraRotation(eye, glm::vec3{ 0.0f, 0.0f, 0.0f }));
		scene.NotifyTransformChanged(camera);

		// A slab wide enough to overfill the frame at 9.9 m, so every pixel of the
		// middle of the image is that one face and the measurement needs no guessing
		// about where the face ends.
		AddBox(scene, "Wall", shadowAssets, glm::vec3{ 0.0f, 0.0f, 0.0f }, glm::vec3{ 20.0f, 12.0f, 0.2f });

		constexpr uint32_t width = 640;
		constexpr uint32_t height = 360;
		Basalt::SceneRendererSpecification specification;
		specification.DebugName = "GrazingFace";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		Basalt::SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		const Basalt::Testing::Image image = context.CaptureScene(
			sceneRenderer,
			[&](uint32_t)
			{
				Basalt::RenderScene renderScene;
				Basalt::TransformSystem::Update(scene);
				scene.BuildRenderScene(renderScene, &assets, width, height);
				return renderScene;
			},
			width, height);

		// The middle half of the frame, away from the corners where the face curves out
		// of view and from the first and last columns, which are the slab's sides.
		constexpr uint32_t marginX = width / 4;
		constexpr uint32_t marginY = height / 4;

		std::vector<double> columnSum(width - 2 * marginX, 0.0);
		for (uint32_t y = marginY; y < height - marginY; ++y)
		{
			for (uint32_t x = marginX; x < width - marginX; ++x)
			{
				columnSum[x - marginX] += Luminance(image, x, y);
			}
		}
		const double rows = static_cast<double>(height - 2 * marginY);
		for (double& value : columnSum)
		{
			value /= rows;
		}
		const double mean = std::accumulate(columnSum.begin(), columnSum.end(), 0.0) / static_cast<double>(columnSum.size());
		double variance = 0.0;
		for (const double value : columnSum)
		{
			variance += (value - mean) * (value - mean);
		}
		const double spread = std::sqrt(variance / static_cast<double>(columnSum.size())) / mean;

		// A black frame has no spread and would pass, so the face has to be there.
		// `Luminance` decodes to linear light, where 0.02 is a tenth of the way to a
		// mid grey; this face measures 0.098.
		REQUIRE(mean > 0.02);
		// Measured on this face: 0 with the incidence compensation of 6.8.5 step 4 --
		// every column of it lands on the same luminance -- and 0.0656 without it. Two
		// percent is nowhere near the working value and a third of the broken one, so
		// the number is about the defect rather than about the driver that happens to
		// render it, and it leaves room for the dither of a real GPU.
		CHECK_MESSAGE(spread < 0.02, "the grazing face is striped: column spread " << spread);

		Basalt::Renderer::Shutdown();
	}

	TEST_CASE("Shadows: point light 6 faces")
	{
		// 13-Testing.md section 13.3.2: a point light inside a box of six occluder
		// planes, each with a hole, and a wall outside each plane. Section 6.8.7 says a
		// receiver picks the cube face by its major axis and then filters that face's
		// map in world space, so a face whose view-projection is wrong shows up as a
		// lit patch in the wrong place rather than as a missing shadow: the light still
		// reaches the wall, only through the wrong hole.
		//
		// The camera sits at the light. That is deliberate. From the light, the hole and
		// the patch it casts subtend the same solid angle, so the frame shows the patch
		// exactly where the hole is -- and the wall behind an opaque plane is hidden, so
		// comparing the frame with the light casting against the same frame with it not
		// casting leaves a difference mask that is precisely the hole's aperture. Its
		// centre is then a measurement of where face `a`'s map put the hole, which is
		// what the six face matrices are for.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		Basalt::VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		REQUIRE(Basalt::Renderer::Initialize(context.GetGraphicsDevice(), fileSystem).IsOk());
		Basalt::BuiltinAssets::Register(assets, &context.GetGraphicsDevice());
		const ShadowAssets shadowAssets = RegisterShadowAssets(assets);

		// The geometry. A plane at four metres from the light, a wall at ten, and a hole
		// offset half a metre towards the next axis so that the six planes are not
		// interchangeable: a transposed face matrix moves the patch sideways instead of
		// leaving it where it is.
		constexpr float planeDistance = 4.0f;
		constexpr float wallDistance = 10.0f;
		constexpr float planeSpan = 2.0f;
		constexpr float holeHalf = 0.7f;
		constexpr float holeOffset = 0.7f;
		// Thin enough that the hole's own side walls, which a shadow lookup sees edge on,
		// are a pixel or two wide rather than a band across the aperture.
		constexpr float planeThickness = 0.05f;
		constexpr float wallThickness = 0.5f;
		constexpr float wallSpan = 40.0f;
		const glm::vec3 axes[3] = {
			{ 1.0f, 0.0f, 0.0f },
            { 0.0f, 1.0f, 0.0f },
            { 0.0f, 0.0f, 1.0f }
		};

		Basalt::Scene scene;
		// Six walls, one outside each plane, big enough to fill the frame from the light.
		for (uint32_t axis = 0; axis < 3u; ++axis)
		{
			for (int32_t sign = -1; sign <= 1; sign += 2)
			{
				// Thin along the axis it faces, wide in the other two.
				glm::vec3 scale{ wallSpan, wallSpan, wallSpan };
				scale[static_cast<int>(axis)] = wallThickness;
				AddBox(scene, "Wall" + std::to_string(axis) + (sign > 0 ? "+" : "-"), shadowAssets,
					axes[axis] * (static_cast<float>(sign) * wallDistance), scale);
			}
		}

		// Six planes, each four thin boxes framing one hole. The strips are placed around
		// the hole rather than the hole cut out of a box, because the engine's own meshes
		// are the only geometry a shadow test should need.
		struct Plane
		{
			uint32_t Axis = 0;
			int32_t Sign = 1;
			glm::vec3 HoleCentre{ 0.0f };
		};
		std::vector<Plane> planes;
		for (uint32_t axis = 0; axis < 3u; ++axis)
		{
			const uint32_t offsetAxis = (axis + 1u) % 3u;
			for (int32_t sign = -1; sign <= 1; sign += 2)
			{
				Plane plane{ axis, sign, glm::vec3{ 0.0f } };
				plane.HoleCentre[static_cast<int>(offsetAxis)] = static_cast<float>(sign) * holeOffset;
				planes.push_back(plane);

				// Four strips framing the hole: two across the whole plane above and below
				// it, two beside it. The hole is offset along `offsetAxis` and centred on
				// the remaining one, so a face whose basis is transposed moves the patch
				// sideways instead of leaving it where it is.
				const float holeOffsetMin = plane.HoleCentre[static_cast<int>(offsetAxis)] - holeHalf;
				const float holeOffsetMax = plane.HoleCentre[static_cast<int>(offsetAxis)] + holeHalf;
				const uint32_t thirdAxis = (axis + 2u) % 3u;
				// Each strip is { extent along the third axis, extent along the offset axis }.
				const float strips[4][4] = {
					{ -planeSpan, -holeHalf, -planeSpan,    planeSpan     },
					{ holeHalf,   planeSpan, -planeSpan,    planeSpan     },
					{ -holeHalf,  holeHalf,  -planeSpan,    holeOffsetMin },
					{ -holeHalf,  holeHalf,  holeOffsetMax, planeSpan     },
				};
				for (const auto& strip : strips)
				{
					glm::vec3 centre{ 0.0f };
					centre[static_cast<int>(axis)] = static_cast<float>(sign) * planeDistance;
					centre[static_cast<int>(thirdAxis)] = (strip[0] + strip[1]) * 0.5f;
					centre[static_cast<int>(offsetAxis)] = (strip[2] + strip[3]) * 0.5f;
					glm::vec3 scale{ planeSpan, planeSpan, planeSpan };
					scale[static_cast<int>(axis)] = planeThickness;
					scale[static_cast<int>(offsetAxis)] = std::max(strip[3] - strip[2], 0.01f);
					scale[static_cast<int>(thirdAxis)] = std::max(strip[1] - strip[0], 0.01f);
					AddBox(scene, "Plane" + std::to_string(axis) + std::to_string(sign), shadowAssets, centre, scale);
				}
			}
		}

		Basalt::Entity lamp = scene.CreateEntity("Lamp");
		lamp.GetOrAddComponent<Basalt::TransformComponent>().Translation = glm::vec3{ 0.0f };
		scene.NotifyTransformChanged(lamp);
		Basalt::PointLightComponent& light = lamp.AddComponent<Basalt::PointLightComponent>();
		light.Color = glm::vec3(1.0f);
		light.Intensity = 120.0f;
		light.Range = 24.0f;
		// A point source: the test measures where the hole's light lands, so the penumbra
		// of 6.8.7 step 5 must not blur it away.
		light.SourceRadius = 0.0f;
		light.CastShadows = true;

		Basalt::Entity camera = scene.CreateEntity("Camera");
		Basalt::CameraComponent& cameraComponent = camera.AddComponent<Basalt::CameraComponent>();
		constexpr float fieldOfView = 60.0f;
		cameraComponent.FieldOfView = fieldOfView;
		cameraComponent.NearClip = 0.1f;
		cameraComponent.FarClip = 80.0f;
		cameraComponent.ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		Basalt::TransformComponent& cameraTransform = camera.GetOrAddComponent<Basalt::TransformComponent>();
		cameraTransform.Translation = glm::vec3{ 0.0f };

		constexpr uint32_t width = 640;
		constexpr uint32_t height = 360;
		Basalt::SceneRendererSpecification specification;
		specification.DebugName = "PointShadow";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		Basalt::SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		// Where the centre of a hole should land in the frame, in pixels: the hole is
		// seen from the light it belongs to, so its position is pure projection.
		const auto expectedPixel = [&](const Plane& plane)
		{
			const glm::vec3 target = axes[plane.Axis] * (static_cast<float>(plane.Sign) * wallDistance);
			const glm::mat3 rotation = CameraRotation(glm::vec3{ 0.0f }, target);
			const glm::vec3 offset = plane.HoleCentre + axes[plane.Axis] * (static_cast<float>(plane.Sign) * planeDistance);
			const glm::vec3 right = rotation[0];
			const glm::vec3 up = rotation[1];
			const glm::vec3 forward = -rotation[2];
			const float depth = std::max(glm::dot(offset, forward), 1e-3f);
			const float halfField = std::tan(glm::radians(fieldOfView) * 0.5f);
			const float ndcY = glm::dot(offset, up) / (depth * halfField);
			const float ndcX = glm::dot(offset, right) / (depth * halfField * (static_cast<float>(width) / static_cast<float>(height)));
			return glm::vec2{ (ndcX * 0.5f + 0.5f) * static_cast<float>(width), (0.5f - ndcY * 0.5f) * static_cast<float>(height) };
		};

		uint32_t worstAxis = 0;
		int32_t worstSign = 1;
		double worstError = 0.0;
		uint32_t smallestMask = 0xFFFFFFFFu;
		// Section 6.8.7 step 6's average: the light that reaches the wall through the
		// hole has to be the light that would reach it with no shadow map at all.
		std::vector<double> litPatches;
		for (const Plane& plane : planes)
		{
			const glm::vec3 target = axes[plane.Axis] * (static_cast<float>(plane.Sign) * wallDistance);
			cameraTransform.Rotation = glm::quat(CameraRotation(glm::vec3{ 0.0f }, target));
			scene.NotifyTransformChanged(camera);

			const auto frameOf = [&](uint32_t)
			{
				Basalt::RenderScene renderScene;
				Basalt::TransformSystem::Update(scene);
				scene.BuildRenderScene(renderScene, &assets, width, height);
				return renderScene;
			};

			const Basalt::Testing::Image shadowed = context.CaptureScene(sceneRenderer, frameOf, width, height);
			light.CastShadows = false;
			const Basalt::Testing::Image unshadowed = context.CaptureScene(sceneRenderer, frameOf, width, height);
			light.CastShadows = true;

			// The difference mask. Wherever the plane hides the wall the two frames agree
			// however the shadow behaves, so what is left is where the light gets through:
			// the rim of the hole, where the filter of 6.8.7 step 5 blends lit against
			// shadow. Its centre is therefore a measurement of where this face's map put
			// the hole.
			double peak = 0.0;
			for (uint32_t y = 0; y < height; ++y)
			{
				for (uint32_t x = 0; x < width; ++x)
				{
					peak = std::max(peak, static_cast<double>(Luminance(unshadowed, x, y) - Luminance(shadowed, x, y)));
				}
			}
			// A quarter of the peak rather than a tenth: below it the difference is spread
			// over the whole frame -- the tone mapper lifting a frame that lost light
			// somewhere else -- while a quarter keeps the pixels that belong to the hole's
			// rim, whose bounding box is the aperture itself.
			const double threshold = peak * 0.25;
			// The patch through the hole, measured as the mean luminance of a disc at the
			// hole's projected centre: if the lookup read another face, the wall there is
			// shadowed and this falls towards zero.
			double litSum = 0.0;
			double openSum = 0.0;
			uint32_t litCount = 0u;
			constexpr float discRadius = 18.0f;
			const glm::vec2 expected = expectedPixel(plane);
			for (int32_t dy = -static_cast<int32_t>(discRadius); dy <= static_cast<int32_t>(discRadius); ++dy)
			{
				for (int32_t dx = -static_cast<int32_t>(discRadius); dx <= static_cast<int32_t>(discRadius); ++dx)
				{
					if (static_cast<float>(dx * dx + dy * dy) > discRadius * discRadius)
					{
						continue;
					}
					const int32_t column = static_cast<int32_t>(expected.x) + dx;
					const int32_t row = static_cast<int32_t>(expected.y) + dy;
					if (column < 0 || row < 0 || column >= static_cast<int32_t>(width) || row >= static_cast<int32_t>(height))
					{
						continue;
					}
					++litCount;
					litSum += Luminance(shadowed, static_cast<uint32_t>(column), static_cast<uint32_t>(row));
					openSum += Luminance(unshadowed, static_cast<uint32_t>(column), static_cast<uint32_t>(row));
				}
			}
			double sumX = 0.0;
			double sumY = 0.0;
			uint32_t count = 0u;
			for (uint32_t y = 0; y < height; ++y)
			{
				for (uint32_t x = 0; x < width; ++x)
				{
					if (Luminance(unshadowed, x, y) - Luminance(shadowed, x, y) > threshold)
					{
						++count;
						sumX += static_cast<double>(x);
						sumY += static_cast<double>(y);
					}
				}
			}
			smallestMask = std::min(smallestMask, count);
			const double error = count == 0u
				? 1e6
				: std::hypot(sumX / static_cast<double>(count) - expected.x, sumY / static_cast<double>(count) - expected.y);
			litPatches.push_back(litCount == 0u ? 0.0 : (litSum / litCount) / std::max(openSum / static_cast<double>(litCount), 1e-6));
			if (error > worstError)
			{
				worstError = error;
				worstAxis = plane.Axis;
				worstSign = plane.Sign;
			}
		}

		// One cube for the one shadow-casting lamp, and every face of it rendered: the
		// layout is per frame, so it is read after the last frame the lamp cast.
		light.CastShadows = true;
		const auto shadowedFrame = [&](uint32_t)
		{
			Basalt::RenderScene renderScene;
			Basalt::TransformSystem::Update(scene);
			scene.BuildRenderScene(renderScene, &assets, width, height);
			return renderScene;
		};
		cameraTransform.Rotation = glm::quat(CameraRotation(glm::vec3{ 0.0f }, axes[2] * wallDistance));
		scene.NotifyTransformChanged(camera);
		context.CaptureScene(sceneRenderer, shadowedFrame, width, height);
		CHECK_MESSAGE(sceneRenderer.GetPointShadowLayout().Shadowed.size() == 1u, "the lamp got a cube, got ",
			sceneRenderer.GetPointShadowLayout().Shadowed.size());
		CHECK_MESSAGE(sceneRenderer.GetPointShadowLayout().Unshadowed.empty(), "the lamp was left out of the cap");

		// A hole's rim is where the filter of 6.8.7 step 5 blends lit against shadow, so
		// the mask is that rim and nothing else: the plate hides the wall however the
		// shadow behaves, and through the hole the light gets there either way.
		CHECK_MESSAGE(smallestMask > 250u, "the smallest hole's rim was ", smallestMask, " pixels");
		CHECK_MESSAGE(worstError < 12.0, "the patch furthest from its hole is on plane ", worstAxis, "/", worstSign, ", ", worstError,
			" pixels away");
		// And every patch is lit: a wall the lookup read the wrong face of is dark where
		// the hole says light should land.
		double worstPatch = 2.0;
		for (const double ratio : litPatches)
		{
			worstPatch = std::min(worstPatch, ratio);
		}
		CHECK_MESSAGE(worstPatch > 0.9, "the least lit patch kept ", worstPatch, " of the light it should get");

		Basalt::Renderer::Shutdown();
	}

	TEST_CASE("Shadows: contact hardening")
	{
		// 13-Testing.md section 13.3.2: a pole on a plane; the penumbra of its shadow
		// 0.1 m from the contact has to be under a third as wide as the penumbra 2 m
		// out along the shadow. That is section 6.8.5 step 6's claim: the filter radius
		// grows with the distance to the occluder, so a shadow is hard where it meets
		// the caster and soft far from it.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		Basalt::VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		REQUIRE(Basalt::Renderer::Initialize(context.GetGraphicsDevice(), fileSystem).IsOk());
		Basalt::BuiltinAssets::Register(assets, &context.GetGraphicsDevice());
		const ShadowAssets shadowAssets = RegisterShadowAssets(assets);

		constexpr float poleHeight = 6.0f;
		constexpr float poleHalfWidth = 0.2f;
		// The sun leans over the pole towards -X and -Z, so the shadow runs away from
		// a camera parked on the +Z side: the pole never hides its own shadow.
		const glm::vec3 directionToLight = glm::normalize(glm::vec3{ 0.5f, 1.0f, 0.35f });
		// The angular diameter of the sun. It sets the whole measurement: the penumbra
		// of a 0.4 m pole is about 0.065 m per metre of distance, so a wider sun washes
		// the core out before it reaches two metres and a narrower one leaves nothing
		// to measure at the contact. Five degrees measures 0.015 m at 0.1 m and 0.110 m
		// at 2 m, a 7x ratio against the 3x the assertion asks for.
		constexpr float lightSizeDegrees = 5.0f;

		Basalt::Scene scene;
		AddSun(scene, "Sun", directionToLight, lightSizeDegrees, 30.0f);

		Basalt::Entity camera = scene.CreateEntity("Camera");
		Basalt::CameraComponent& cameraComponent = camera.AddComponent<Basalt::CameraComponent>();
		constexpr float fieldOfView = 35.0f;
		cameraComponent.FieldOfView = fieldOfView;
		cameraComponent.NearClip = 0.1f;
		cameraComponent.FarClip = 200.0f;
		cameraComponent.ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		const glm::vec3 eye{ 0.0f, 10.0f, 14.0f };
		Basalt::TransformComponent& cameraTransform = camera.GetOrAddComponent<Basalt::TransformComponent>();
		cameraTransform.Translation = eye;
		cameraTransform.Rotation = glm::quat(CameraRotation(eye, glm::vec3{ 0.0f, 0.0f, 0.0f }));
		scene.NotifyTransformChanged(camera);

		AddBox(scene, "Ground", shadowAssets, glm::vec3{ 0.0f, -0.5f, 0.0f }, glm::vec3{ 24.0f, 1.0f, 24.0f });
		AddBox(scene, "Pole", shadowAssets, glm::vec3{ 0.0f, poleHeight * 0.5f, 0.0f },
			glm::vec3{ poleHalfWidth * 2.0f, poleHeight, poleHalfWidth * 2.0f });

		constexpr uint32_t width = 640;
		constexpr uint32_t height = 360;
		Basalt::SceneRendererSpecification specification;
		specification.DebugName = "ContactHardening";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		Basalt::SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		const Basalt::Testing::Image image = context.CaptureScene(
			sceneRenderer,
			[&](uint32_t)
			{
				Basalt::RenderScene renderScene;
				Basalt::TransformSystem::Update(scene);
				scene.BuildRenderScene(renderScene, &assets, width, height);
				return renderScene;
			},
			width, height);

		// The shadow's own direction on the ground: away from the light's horizontal
		// component. The penumbra is measured across it, so both scanlines cross the
		// same edge at the same angle and the comparison is fair.
		const glm::vec3 shadowDirection = glm::normalize(glm::vec3{ -directionToLight.x, 0.0f, -directionToLight.z });
		const glm::vec3 acrossDirection = glm::vec3{ -shadowDirection.z, 0.0f, shadowDirection.x };

		// Where a world point on the ground lands in the image. The camera is a pinhole
		// at `eye` looking at the origin, so the projection is the textbook one and
		// does not depend on the reversed-Z the engine renders with. `rotation` is the
		// camera's basis with its axes as columns, so the camera-space coordinates are
		// its transpose applied to the offset.
		const glm::mat3 rotation = glm::transpose(CameraRotation(eye, glm::vec3{ 0.0f, 0.0f, 0.0f }));
		const float tanHalfFieldOfView = std::tan(glm::radians(fieldOfView) * 0.5f);
		auto pixelOf = [&](glm::vec3 worldPoint)
		{
			const glm::vec3 local = rotation * (worldPoint - eye);
			const float depth = -local.z;
			if (depth <= 0.0f)
			{
				return std::optional<glm::uvec2>{};
			}
			const float aspect = static_cast<float>(width) / static_cast<float>(height);
			const float ndcX = local.x / (depth * tanHalfFieldOfView * aspect);
			const float ndcY = local.y / (depth * tanHalfFieldOfView);
			const int64_t column = static_cast<int64_t>((ndcX * 0.5f + 0.5f) * static_cast<float>(width));
			const int64_t row = static_cast<int64_t>((0.5f - ndcY * 0.5f) * static_cast<float>(height));
			if (column < 0 || row < 0 || column >= static_cast<int64_t>(width) || row >= static_cast<int64_t>(height))
			{
				return std::optional<glm::uvec2>{};
			}
			return std::optional<glm::uvec2>(glm::uvec2{ static_cast<uint32_t>(column), static_cast<uint32_t>(row) });
		};

		// The width of the shadow's edge, in metres, on the line across the shadow at
		// `distanceAlongShadow` metres from the contact: the distance between the 25 %
		// and 75 % luminance crossings of the fall.
		auto penumbraWidth = [&](float distanceAlongShadow)
		{
			constexpr float halfSpan = 1.0f;
			constexpr int sampleCount = 1200;
			std::vector<float> luminances;
			luminances.reserve(static_cast<size_t>(sampleCount));
			for (int sample = 0; sample < sampleCount; ++sample)
			{
				const float offset = -halfSpan + 2.0f * halfSpan * static_cast<float>(sample) / static_cast<float>(sampleCount - 1);
				const std::optional<glm::uvec2> pixel = pixelOf(acrossDirection * offset + shadowDirection * distanceAlongShadow);
				luminances.push_back(pixel.has_value() ? Luminance(image, pixel->x, pixel->y) : 1.0f);
			}

			// The plateaus on either side of the edge, so the crossings are measured
			// against the lit and shadowed levels rather than against fixed numbers.
			float litLevel = 0.0f;
			float shadowedLevel = 1.0f;
			for (int sample = 0; sample < 200; ++sample)
			{
				litLevel = std::max(litLevel, luminances[static_cast<size_t>(sample)]);
			}
			for (float luminance : luminances)
			{
				shadowedLevel = std::min(shadowedLevel, luminance);
			}
			INFO("levels at ", distanceAlongShadow, " m: lit ", litLevel, " shadowed ", shadowedLevel);
			const float span = litLevel - shadowedLevel;
			if (span < 0.05f)
			{
				return std::optional<float>{};
			}
			const float brightLevel = shadowedLevel + 0.75f * span;
			const float darkLevel = shadowedLevel + 0.25f * span;

			// The edge runs from dark to bright or from bright to dark depending on
			// which end of the scanline is lit; both are the same penumbra.
			const bool brightFirst = luminances.front() > luminances.back();
			int firstCrossing = -1;
			int secondCrossing = -1;
			for (int sample = 1; sample < sampleCount; ++sample)
			{
				const float previous = luminances[static_cast<size_t>(sample - 1)];
				const float current = luminances[static_cast<size_t>(sample)];
				const bool crossedBright =
					brightFirst ? (previous < brightLevel && current >= brightLevel) : (previous > brightLevel && current <= brightLevel);
				const bool crossedDark =
					brightFirst ? (previous < darkLevel && current >= darkLevel) : (previous > darkLevel && current <= darkLevel);
				if (crossedBright && firstCrossing < 0)
				{
					firstCrossing = sample;
				}
				if (crossedDark)
				{
					secondCrossing = sample;
				}
			}
			INFO("crossings at ", distanceAlongShadow, " m: ", firstCrossing, " ", secondCrossing);
			if (firstCrossing < 0 || secondCrossing <= firstCrossing)
			{
				return std::optional<float>{};
			}
			const float step = 2.0f * halfSpan / static_cast<float>(sampleCount - 1);
			return std::optional<float>(static_cast<float>(secondCrossing - firstCrossing) * step);
		};

		const std::optional<float> nearWidth = penumbraWidth(0.1f);
		const std::optional<float> farWidth = penumbraWidth(2.0f);
		CHECK_MESSAGE(nearWidth.has_value(), "the scanline 0.1 m from the contact shows no shadow edge");
		CHECK_MESSAGE(farWidth.has_value(), "the scanline 2 m from the contact shows no shadow edge");
		if (nearWidth.has_value() && farWidth.has_value())
		{
			INFO("penumbra 0.1 m out: ", *nearWidth, " m; 2 m out: ", *farWidth, " m");
			CHECK_MESSAGE(*nearWidth * 3.0f < *farWidth,
				"the penumbra does not harden towards the contact: " << *nearWidth << " m at 0.1 m versus " << *farWidth << " m at 2 m");
		}

		Basalt::Renderer::Shutdown();
	}
}
