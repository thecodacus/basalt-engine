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
}
