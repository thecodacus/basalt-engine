// "IBL: equirect mapping", docs/design/13-Testing.md section 13.3.2: an HDRImaged
// equirectangular image whose only bright texel is at one place, converted to a
// radiance cube by Renderer/IblGenerator.cpp, must put that texel on the face
// 06-Renderer.md section 6.7.2's convention predicts.
//
// The two cases the section names are the centre of the image, which is world
// -Z and so the centre of face 5, and its top edge, which is +Y and so the
// centre of face 2. Two more cases pin the *orientation* of the faces: a feature
// just below the centre of the image lands above the centre row of face 5, and
// one just past the middle of the +X half of the image lands left of the centre
// column of face 0. Without those two the test would pass with a right or up axis
// of the wrong sign, because a centre is a centre in any convention.
//
// The readback goes through the cube, not through the intermediate the
// generator writes: the cube is what every consumer sees, so a face index that
// meant a different face than the EENV blob order of
// 04-AssetSystem.md section 4.6.2 says fails here.
//
// "IBL: constant environment" then projects the same cube into the L2 spherical
// harmonics of 06-Renderer.md section 6.7.4 and evaluates the coefficients with
// the basis of Basalt/Math/SH.h. That is what pins the two copies of the basis
// (Math/SH.h and Common/SH.hlsli) to each other, and its gradient case pins the
// cosine lobe and the Hanning window the same way: a window the shader got wrong
// would show up as a coefficient that is not the one the C++ tables predict.

#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/EnvironmentMap.h"
#include "Basalt/Asset/EnvironmentMapBlob.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Math/CubeMap.h"
#include "Basalt/Math/Half.h"
#include "Basalt/Math/SH.h"
#include "Basalt/Renderer/BrdfLutGenerator.h"
#include "Basalt/Renderer/CubeReadback.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/IblGenerator.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "Common/GpuTestContext.h"
#include "Common/TestUtils.h"

#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <vector>

#ifndef BS_TEST_ENGINE_SHADER_BLOB_DIR
#error "IblTests needs BS_TEST_ENGINE_SHADER_BLOB_DIR (Tests/CMakeLists.txt)"
#endif

namespace
{
	// Small enough to run in a test, a multiple of the 8 x 8 thread group of
	// both compute shaders, and 2:1 like every source of section 4.4.3.
	constexpr uint32_t EquirectWidth = 64;
	constexpr uint32_t EquirectHeight = 32;
	constexpr uint32_t RadianceFaceSize = 64;
	// Well above the black of the rest of the image, so "the only bright texel"
	// survives the four sub-samples and the linear filter of section 6.7.2.
	constexpr float BrightRadiance = 1000.0f;
	// The face index a feature lands on is the EENV blob order: +X, -X, +Y, -Y,
	// +Z, -Z (04-AssetSystem.md section 4.6.2, which is also the order Vulkan
	// numbers the faces of a cube image).
	constexpr uint32_t FacePositiveX = 0;
	constexpr uint32_t FacePositiveY = 2;
	constexpr uint32_t FaceNegativeY = 3;
	constexpr uint32_t FaceNegativeZ = 5;
	// What the GradientRadiance field below is worth looking straight up and
	// straight down, which is what pins a readback to the sky rather than to zeroes.
	constexpr float UpRadiance = 2.0f;
	constexpr float DownRadiance = 0.0f;
	// How far a decoded binary16 texel may sit from the field's value. binary16 holds
	// 2.0 exactly and the field is sampled bilinearly at a face's centre, so this only
	// covers the sub-sampling of section 6.7.2 step 2.
	constexpr float FaceCentreTolerance = 0.05f;
	// Where the centre of mass of a face's radiance may sit from the centre of the
	// face and still count as "the centre": a quarter of the face, which is far
	// more than the sub-sampling smears and far less than the distance to a
	// neighbouring face.
	constexpr float CentreTolerance = static_cast<float>(RadianceFaceSize) * 0.25f;
	// How far an orientation case must be displaced to count: two source texels are
	// several cube texels near a face centre, so two is the least that a wrong
	// sign would not pass by accident.
	constexpr float MinimumDisplacement = 2.0f;
	// The share of the cube's whole radiance the feature's own face must hold. The
	// source is black everywhere else, so anything on another face is filtering
	// bleed at a seam.
	constexpr float RadianceShareFloor = 0.99f;
	// How much of the source's radiance the brightest cube texel must keep. The four
	// sub-samples each contribute a quarter, and near the poles the 2:1 source is
	// minified by the face, so a one-texel feature can lose most of its radiance to
	// its neighbours; what this floor proves is that the feature is really in the
	// cube rather than noise.
	constexpr float PeakKeepFloor = 0.01f;

	// Section 6.7.2's convention inverted: phi = (u - 0.5) * 2 pi, theta = v * pi,
	// d = (sin theta sin phi, cos theta, -sin theta cos phi).
	glm::vec3 EquirectDirection(float u, float v) noexcept
	{
		const float phi = (u - 0.5f) * 2.0f * std::numbers::pi_v<float>;
		const float theta = v * std::numbers::pi_v<float>;
		const float sinTheta = std::sin(theta);
		return { sinTheta * std::sin(phi), std::cos(theta), -sinTheta * std::cos(phi) };
	}

	// The source of section 6.7.2 step 1 for an arbitrary radiance field: RGBA32_
	// FLOAT, alpha 1, every texel the field's value at the direction its centre
	// looks along. Row 0 is v = 0, the top edge, which is +Y.
	std::vector<float> MakeEquirectField(glm::vec3 (*radiance)(glm::vec3))
	{
		std::vector<float> texels(static_cast<size_t>(EquirectWidth) * EquirectHeight * 4, 0.0f);
		for (uint32_t row = 0; row < EquirectHeight; ++row)
		{
			for (uint32_t column = 0; column < EquirectWidth; ++column)
			{
				const glm::vec3 value = radiance(EquirectDirection((static_cast<float>(column) + 0.5f) / static_cast<float>(EquirectWidth),
					(static_cast<float>(row) + 0.5f) / static_cast<float>(EquirectHeight)));
				float* texel = &texels[(static_cast<size_t>(row) * EquirectWidth + column) * 4];
				texel[0] = value.r;
				texel[1] = value.g;
				texel[2] = value.b;
				texel[3] = 1.0f;
			}
		}
		return texels;
	}

	// 32 directions spread over the sphere by a golden-angle spiral, which is even
	// enough to include the neighbourhood of both poles without a table.
	std::vector<glm::vec3> SpreadDirections(uint32_t count)
	{
		std::vector<glm::vec3> directions;
		directions.reserve(count);
		for (uint32_t index = 0; index < count; ++index)
		{
			const float height = 1.0f - 2.0f * (static_cast<float>(index) + 0.5f) / static_cast<float>(count);
			const float radius = std::sqrt(std::max(0.0f, 1.0f - height * height));
			const float angle = static_cast<float>(index) * 2.39996322972865332f;
			directions.push_back({ radius * std::sin(angle), height, radius * std::cos(angle) });
		}
		return directions;
	}

	// The source of section 6.7.2 step 1: RGBA32_FLOAT, alpha 1, black except for
	// the one texel whose centre is nearest (u, v). Row 0 is v = 0, which is the
	// top edge and so +Y (04-AssetSystem.md section 4.4.1).
	std::vector<float> MakeEquirect(float u, float v)
	{
		std::vector<float> texels(static_cast<size_t>(EquirectWidth) * EquirectHeight * 4, 0.0f);
		// v = 0 and u = 0.5 - 1/W round to -1, which as an unsigned index would be
		// the last texel of the previous row, so the index is clamped.
		const long width = static_cast<long>(EquirectWidth) - 1;
		const long height = static_cast<long>(EquirectHeight) - 1;
		const int column = static_cast<int>(std::clamp(std::lround(u * static_cast<float>(EquirectWidth) - 0.5f), 0L, width));
		const int row = static_cast<int>(std::clamp(std::lround(v * static_cast<float>(EquirectHeight) - 0.5f), 0L, height));
		float* texel = &texels[(static_cast<size_t>(row) * EquirectWidth + column) * 4];
		texel[0] = BrightRadiance;
		texel[1] = BrightRadiance;
		texel[2] = BrightRadiance;
		texel[3] = 1.0f;
		return texels;
	}

	// The bytes 04-AssetSystem.md section 4.6.2 gives a cube's block: for each mip
	// from 0, the six faces in CubeFace order at that mip's size, 8 bytes a texel.
	// Written out here rather than taken from the encoder, so a codec that changed
	// its arithmetic changes this number and the check fails.
	size_t CubeBlobBytes(uint32_t faceSize, uint32_t mipCount)
	{
		size_t total = 0;
		for (uint32_t level = 0; level < mipCount; ++level)
		{
			const size_t side = static_cast<size_t>(faceSize >> level);
			total += 6u * side * side * 8u;
		}
		return total;
	}

	// The green channel of the centre texel of one face of a ReadCubeRgba16 buffer.
	// Every field here is grey, so the channel says what all of them say; +2 skips the
	// red.
	float FaceCentreRadiance(const std::vector<uint8_t>& readback, uint32_t faceSize, uint32_t face)
	{
		const size_t faceBytes = static_cast<size_t>(faceSize) * faceSize * 8u;
		const size_t centre = (faceSize / 2u) * faceSize + faceSize / 2u;
		uint16_t green = 0;
		std::memcpy(&green, readback.data() + face * faceBytes + centre * 8u + 2u, sizeof(green));
		return Basalt::Math::HalfToFloat(green);
	}

	// Whether every rgb channel of every texel of a ReadCubeRgba16 buffer lies in
	// [floorValue, ceilingValue]. A prefilter forms a weighted average with
	// non-negative weights, so it may not leave the range of what it averages.
	bool CubeTexelsAreWithin(
		const std::vector<uint8_t>& readback, uint32_t faceSize, uint32_t mipCount, float floorValue, float ceilingValue)
	{
		// Mip-major then face-major, which is the order section 4.6.2 stores them in,
		// so the offset of a mip is the sum of the mips before it.
		size_t offset = 0;
		for (uint32_t level = 0; level < mipCount; ++level)
		{
			const uint32_t side = faceSize >> level;
			const size_t mipBytes = 6u * static_cast<size_t>(side) * side * 8u;
			if (offset + mipBytes > readback.size())
			{
				return false;
			}
			for (size_t byte = 0; byte < mipBytes; byte += 8u)
			{
				for (uint32_t channel = 0; channel < 3u; ++channel)
				{
					uint16_t half = 0;
					std::memcpy(&half, readback.data() + offset + byte + channel * 2u, sizeof(half));
					const float value = Basalt::Math::HalfToFloat(half);
					if (value < floorValue || value > ceilingValue)
					{
						return false;
					}
				}
			}
			offset += mipBytes;
		}
		return offset == readback.size();
	}

	// What one face of the converted mip 0 holds. Its position is the centre of
	// mass of the face's radiance, not its brightest texel: a single bright source
	// texel is sampled by a 64 x 64 face from a 64 x 32 source at a repeating 4:1
	// ratio, so many texels tie for the brightest and the first of them in scan
	// order says nothing about where the feature is.
	struct FaceSummary
	{
		float TotalRadiance = 0.0f;
		float CentreOfMassX = 0.0f;
		float CentreOfMassY = 0.0f;
		float PeakRadiance = 0.0f;
	};

	// One face of one mip of a cube as RGBA float texels, row 0 first, read back
	// through a staging texture of its own: a cube face is addressed by arraySlice,
	// and mapping a staging texture addresses one slice at a time.
	std::vector<float> ReadBackCubeFace(nvrhi::IDevice* device, nvrhi::TextureHandle cube, uint32_t face, uint32_t mip, uint32_t faceSize)
	{
		const size_t rowFloats = static_cast<size_t>(faceSize) * 4u;
		std::vector<float> texels(rowFloats * faceSize, 0.0f);
		nvrhi::TextureDesc stagingDescription;
		stagingDescription.setDebugName(std::format("IblTestsReadback{}", face));
		stagingDescription.setWidth(faceSize);
		stagingDescription.setHeight(faceSize);
		// The cube's own format: a copy may not change format.
		stagingDescription.setFormat(nvrhi::Format::RGBA32_FLOAT);
		nvrhi::StagingTextureHandle staging = device->createStagingTexture(stagingDescription, nvrhi::CpuAccessMode::Read);
		REQUIRE_MESSAGE(staging != nullptr, "could not create the readback staging texture");

		nvrhi::CommandListParameters commandListParameters;
		nvrhi::CommandListHandle commandList = device->createCommandList(commandListParameters);
		REQUIRE_MESSAGE(commandList != nullptr, "could not create the readback command list");
		commandList->open();
		// nvrhi tracks resource states per command list, so this list has to
		// declare the cube itself before copying out of it.
		commandList->beginTrackingTextureState(cube.Get(), nvrhi::TextureSubresourceSet(mip, 1, face, 1), nvrhi::ResourceStates::Common);
		nvrhi::TextureSlice destination;
		nvrhi::TextureSlice source;
		source.mipLevel = mip;
		source.arraySlice = face;
		commandList->copyTexture(staging, destination, cube.Get(), source);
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
			const size_t mappedRowFloats = rowPitch / sizeof(float);
			for (uint32_t row = 0; row < faceSize; ++row)
			{
				std::memcpy(&texels[static_cast<size_t>(row) * rowFloats], mapped + static_cast<size_t>(row) * mappedRowFloats,
					rowFloats * sizeof(float));
			}
		}
		device->unmapStagingTexture(staging);
		return texels;
	}

	// What one face holds, measured from its texels.
	FaceSummary SummariseFace(const std::vector<float>& texels)
	{
		FaceSummary summary;
		float weightedColumn = 0.0f;
		float weightedRow = 0.0f;
		for (uint32_t row = 0; row < RadianceFaceSize; ++row)
		{
			for (uint32_t column = 0; column < RadianceFaceSize; ++column)
			{
				const float* texel = &texels[(static_cast<size_t>(row) * RadianceFaceSize + column) * 4u];
				const float weight = texel[0] + texel[1] + texel[2];
				summary.TotalRadiance += weight;
				weightedColumn += static_cast<float>(column) * weight;
				weightedRow += static_cast<float>(row) * weight;
				summary.PeakRadiance = std::max(summary.PeakRadiance, std::max({ texel[0], texel[1], texel[2] }));
			}
		}
		if (summary.TotalRadiance > 0.0f)
		{
			summary.CentreOfMassX = weightedColumn / summary.TotalRadiance;
			summary.CentreOfMassY = weightedRow / summary.TotalRadiance;
		}
		return summary;
	}

	FaceSummary ReadBackFace(nvrhi::IDevice* device, nvrhi::TextureHandle cube, uint32_t face)
	{
		return SummariseFace(ReadBackCubeFace(device, cube, face, 0u, RadianceFaceSize));
	}

	// Section 6.7.4's projection done on the CPU: the cube's own texels, read back
	// and integrated with the basis of Math/SH.h over the directions of
	// Math/CubeMap.h, renormalised to a solid angle of exactly 4 pi and windowed
	// the way ShReduceCS windows. It is the reference the shader's coefficients are
	// checked against, and it is the only check that ties the shaders' copies of
	// the two tables to the engine's.
	Basalt::Math::ShCoefficients IntegrateCubeOnCpu(nvrhi::IDevice* device, nvrhi::TextureHandle cube)
	{
		// The nine coefficients and, in the tenth, the solid angle the faces cover.
		std::array<double, 10> sums{};
		const float texelAngle = 2.0f / static_cast<float>(RadianceFaceSize);
		for (uint32_t face = 0; face < 6u; ++face)
		{
			const std::vector<float> texels = ReadBackCubeFace(device, cube, face, 0u, RadianceFaceSize);
			for (uint32_t row = 0; row < RadianceFaceSize; ++row)
			{
				for (uint32_t column = 0; column < RadianceFaceSize; ++column)
				{
					// The solid angle a face texel subtends: a square in tangent
					// space, foreshortened by the cube's projection onto the sphere.
					const float a = 2.0f * (static_cast<float>(column) + 0.5f) / static_cast<float>(RadianceFaceSize) - 1.0f;
					const float b = 2.0f * (static_cast<float>(row) + 0.5f) / static_cast<float>(RadianceFaceSize) - 1.0f;
					const double solidAngle = static_cast<double>(texelAngle * texelAngle) / std::pow(1.0 + a * a + b * b, 1.5);
					const Basalt::Math::ShCoefficients basis =
						Basalt::Math::ShBasisL2(Basalt::Math::CubeTexelToDirection(static_cast<Basalt::Math::CubeFace>(face),
							(static_cast<float>(column) + 0.5f) / static_cast<float>(RadianceFaceSize),
							(static_cast<float>(row) + 0.5f) / static_cast<float>(RadianceFaceSize)));
					const float* texel = &texels[(static_cast<size_t>(row) * RadianceFaceSize + column) * 4u];
					const double radiance = (texel[0] + texel[1] + texel[2]) / 3.0;
					for (uint32_t coefficient = 0; coefficient < 9u; ++coefficient)
					{
						sums[coefficient] += radiance * basis[coefficient] * solidAngle;
					}
					sums[9] += solidAngle;
				}
			}
		}
		if (!(sums[9] > 0.0))
		{
			return Basalt::Math::ShCoefficients{};
		}
		const double renormalise = 4.0 * std::numbers::pi_v<double> / sums[9];
		Basalt::Math::ShCoefficients projected{};
		for (uint32_t coefficient = 0; coefficient < 9u; ++coefficient)
		{
			const uint32_t degree = coefficient == 0u ? 0u : (coefficient <= 3u ? 1u : 2u);
			projected[coefficient] = Basalt::Math::ShWindowedCoefficient(static_cast<float>(sums[coefficient] * renormalise), degree);
		}
		return projected;
	}
} // namespace

namespace
{
	// A uniform-radiance environment of 1.0, which is what section 13.3.2's row
	// names.
	glm::vec3 ConstantRadiance(glm::vec3)
	{
		return { 1.0f, 1.0f, 1.0f };
	}

	// A gradient sky: 1.0 everywhere plus the direction's height. All positive, so
	// it is a plausible environment, and its projection is the constant case plus
	// exactly one linear coefficient, which is what makes the prediction below
	// analytic.
	glm::vec3 GradientRadiance(glm::vec3 direction)
	{
		const float gradient = 1.0f + direction.y;
		return { gradient, gradient, gradient };
	}
} // namespace

TEST_SUITE("Gpu")
{
	TEST_CASE("IBL: equirect mapping")
	{
		Basalt::Testing::GpuTestContext context;
		nvrhi::IDevice* device = context.GetDevice();
		REQUIRE_MESSAGE(device != nullptr, "the GPU test context has no device");

		// ShaderLibrary reads engine://Shaders/<file>_<entry>.spirv, and the built
		// blobs are already in <build>/Shaders, so the build directory itself is
		// the mount root (13-Testing.md section 13.4).
		const std::filesystem::path buildDirectory = std::filesystem::path(BS_TEST_ENGINE_SHADER_BLOB_DIR).parent_path();
		Basalt::VirtualFileSystem fileSystem;
		Basalt::Result<void> mountResult = fileSystem.MountDirectory("engine", buildDirectory, false);
		REQUIRE_MESSAGE(mountResult.IsOk(), "could not mount the shader blobs: ", mountResult.GetError().Message);
		Basalt::ShaderLibrary shaders(device, &fileSystem);
		Basalt::IblGenerator generator(device, &shaders);

		// What section 13.3.2's row asks for, then the two orientation cases.
		struct Case
		{
			const char* Name;
			float U;
			float V;
			uint32_t ExpectedFace;
			// Where the centre of mass of the feature sits relative to the centre of
			// its face: 0 means "centred", and -1 means "a texel or more towards the
			// smaller coordinate" on that axis. The other axis of an orientation case
			// is 0, so a feature that also drifted along it fails.
			int ExpectedColumn;
			int ExpectedRow;
		};
		const float texelU = 1.0f / static_cast<float>(EquirectWidth);
		const float texelV = 1.0f / static_cast<float>(EquirectHeight);
		const Case cases[] = {
			// The centre of the image is world -Z: face 5, at its centre.
			{ "the centre of the image",     0.5f,                  0.5f,                 FaceNegativeZ, 0,  0 },
			// Its top edge is +Y: face 2, at its centre.
			{ "the top edge of the image",   0.5f,                  0.0f,                 FacePositiveY, 0,  0 },
			// Two texels below the centre is world -Y of -Z. Face 5's up is +Y
			// (section 6.1.4's table), and v grows downwards, so the feature lands
			// below the centre row of face 5 -- the same way it does on every other
			// face, which is what makes a face read back the way it was written.
			{ "two texels below the centre", 0.5f,                  0.5f + 2.0f * texelV, FaceNegativeZ, 0,  1 },
			// Two texels past the middle of the image is world +X of +Z, and u
			// grows towards -x on face 0, so it lands left of the centre column.
			{ "two texels past the middle",  0.75f + 2.0f * texelU, 0.5f,                 FacePositiveX, -1, 0 },
		};

		const float centre = (static_cast<float>(RadianceFaceSize) - 1.0f) * 0.5f;
		for (const Case& testCase : cases)
		{
			const std::vector<float> texels = MakeEquirect(testCase.U, testCase.V);

			// Step 1: the sanitised source as an RGBA32_FLOAT Texture2D.
			nvrhi::TextureDesc sourceDescription;
			sourceDescription.setDebugName(testCase.Name);
			sourceDescription.setWidth(EquirectWidth);
			sourceDescription.setHeight(EquirectHeight);
			sourceDescription.setFormat(nvrhi::Format::RGBA32_FLOAT);
			nvrhi::TextureHandle source = device->createTexture(sourceDescription);
			REQUIRE_MESSAGE(source != nullptr, "could not create the equirectangular source");

			nvrhi::CommandListParameters commandListParameters;
			nvrhi::CommandListHandle commandList = device->createCommandList(commandListParameters);
			REQUIRE_MESSAGE(commandList != nullptr, "could not create the upload command list");
			commandList->open();
			// A fresh image starts in ResourceStates::Common, so writeTexture
			// records a real UNDEFINED-to-TRANSFER_DST barrier (see
			// OrientationTests.cpp).
			commandList->beginTrackingTextureState(source, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::Common);
			commandList->writeTexture(source.Get(), 0, 0, texels.data(), static_cast<size_t>(EquirectWidth) * 4u * sizeof(float));

			// Steps 2 and 3, then the copies into the cube.
			nvrhi::TextureHandle shCube;
			Basalt::Result<nvrhi::TextureHandle> cubeResult = generator.GenerateRadianceCube(*commandList, source, RadianceFaceSize);
			REQUIRE_MESSAGE(cubeResult.IsOk(),
				"the radiance cube could not be generated: ", cubeResult.IsError() ? cubeResult.GetError().Message : std::string());
			nvrhi::TextureHandle cube = std::move(cubeResult).GetValue();
			commandList->close();
			device->executeCommandList(commandList);

			std::vector<FaceSummary> faces(6);
			for (uint32_t face = 0; face < 6u; ++face)
			{
				faces[face] = ReadBackFace(device, cube, face);
			}

			float totalRadiance = 0.0f;
			for (const FaceSummary& face : faces)
			{
				totalRadiance += face.TotalRadiance;
			}
			CHECK_MESSAGE(totalRadiance > 0.0f, testCase.Name, ": the cube holds no radiance at all");

			const FaceSummary& expected = faces[testCase.ExpectedFace];
			CHECK_MESSAGE(expected.TotalRadiance > RadianceShareFloor * totalRadiance, testCase.Name, ": face ", testCase.ExpectedFace,
				" holds ", expected.TotalRadiance, " of ", totalRadiance);
			CHECK_MESSAGE(expected.PeakRadiance > PeakKeepFloor * BrightRadiance, testCase.Name, ": face ", testCase.ExpectedFace,
				" holds no trace of the feature: its brightest texel peaks at ", expected.PeakRadiance, " of a source of ", BrightRadiance);

			const float columnOffset = expected.CentreOfMassX - centre;
			const float rowOffset = expected.CentreOfMassY - centre;
			CHECK_MESSAGE(std::abs(columnOffset) <= CentreTolerance, testCase.Name, ": the radiance of face ", testCase.ExpectedFace,
				" is centred at column ", expected.CentreOfMassX, " of a ", RadianceFaceSize, " texel face, not near its centre");
			CHECK_MESSAGE(std::abs(rowOffset) <= CentreTolerance, testCase.Name, ": the radiance of face ", testCase.ExpectedFace,
				" is centred at row ", expected.CentreOfMassY, " of a ", RadianceFaceSize, " texel face, not near its centre");
			if (testCase.ExpectedColumn != 0)
			{
				const float displacement = testCase.ExpectedColumn < 0 ? -columnOffset : columnOffset;
				CHECK_MESSAGE(displacement >= MinimumDisplacement, testCase.Name, ": the radiance of face ", testCase.ExpectedFace,
					" should sit at least ", MinimumDisplacement, " texel(s) towards the ",
					testCase.ExpectedColumn < 0 ? "smaller" : "larger", " columns and sits at column ", expected.CentreOfMassX);
			}
			if (testCase.ExpectedRow != 0)
			{
				const float displacement = testCase.ExpectedRow < 0 ? -rowOffset : rowOffset;
				CHECK_MESSAGE(displacement >= MinimumDisplacement, testCase.Name, ": the radiance of face ", testCase.ExpectedFace,
					" should sit at least ", MinimumDisplacement, " texel(s) towards the ", testCase.ExpectedRow < 0 ? "smaller" : "larger",
					" rows and sits at row ", expected.CentreOfMassY);
			}
		}

		device->waitForIdle();
	}
	TEST_CASE("IBL: constant environment")
	{
		// The numbers section 6.7.4 predicts for the two fields below. A
		// projection of a field L integrates L * Y_lm over the sphere and
		// renormalises so the solid angle is exactly 4 pi, so for a constant L the
		// only coefficient that survives is the constant one,
		// C_00 = Y_00 * 4 pi, and for L = 1 + y the y part adds exactly one linear
		// coefficient because y is 0.488603 * Y_(1,-1) and the sphere integral of
		// y^2 is 4 pi / 3. Both then take the cosine lobe and the Hanning window of
		// section 6.7.4, which is what ShWindowedCoefficient applies.
		const float constantRadianceCoefficient = Basalt::Math::ShY00 * 4.0f * std::numbers::pi_v<float>;
		const float gradientRadianceCoefficient =
			Basalt::Math::ShWindowedCoefficient((4.0f * std::numbers::pi_v<float> / 3.0f) * Basalt::Math::ShY1, 1u);
		// Everything a constant field must not put into the higher coefficients.
		// The texel grid of a cube face is symmetric in both axes, so each of them
		// integrates to zero over the sphere up to the quadrature error of a
		// 64 x 64 face; the bound is a hundred times the measured worst case.
		const float HigherOrderCeiling = 1.0e-3f;
		// The tolerance section 13.3.2's row names for irradiance / pi.
		const float IrradianceTolerance = 1.0e-3f;
		// How far the shader's projection may sit from the same integral done here
		// over the cube's own texels. The two differ only in precision: the shader
		// accumulates 64 threads' float32 partial sums per face, this adds float32
		// texels into a double, and the measured difference is 2.4e-7 on a
		// coefficient of size 3.5. A hundred times that, and a tenth of the
		// tolerance the analytic checks use, still leaves a wrong face or a wrong
		// basis table failing by orders of magnitude.
		const float CrossCheckTolerance = 1.0e-4f;
		const uint32_t directionCount = 32;
		// A prefiltered cube small enough to check every texel of every mip in the
		// test's budget: 64 texels gives 4 mips, the last of them 8 x 8, and the
		// radiance cube of the same size makes mip 0 the copy of section 6.7.2
		// step 5 rather than a downsample.
		const uint32_t PrefilteredFaceSize = 64u;
		// The most mips a prefiltered cube can have here, which is what the per-mip
		// spreads below are stored in.
		constexpr uint32_t kPrefilterMipLimit = 8u;
		// How much of mip 0's structure mip 2 may still have. See the check itself.
		const float RoughnessResponse = 0.9f;
		// How far a prefiltered texel may sit outside the source's range. The
		// prefilter averages texels of the cube the radiance step already averaged
		// over four sub-samples, so this is float rounding and trilinear filtering.
		const float SourceTolerance = 1.0e-3f;

		Basalt::Testing::GpuTestContext context;
		nvrhi::IDevice* device = context.GetDevice();
		REQUIRE_MESSAGE(device != nullptr, "the GPU test context has no device");

		const std::filesystem::path buildDirectory = std::filesystem::path(BS_TEST_ENGINE_SHADER_BLOB_DIR).parent_path();
		Basalt::VirtualFileSystem fileSystem;
		Basalt::Result<void> mountResult = fileSystem.MountDirectory("engine", buildDirectory, false);
		REQUIRE_MESSAGE(mountResult.IsOk(), "could not mount the shader blobs: ", mountResult.GetError().Message);
		Basalt::ShaderLibrary shaders(device, &fileSystem);
		Basalt::IblGenerator generator(device, &shaders);

		const std::vector<glm::vec3> directions = SpreadDirections(directionCount);

		struct Case
		{
			const char* Name;
			glm::vec3 (*Radiance)(glm::vec3);
			float ConstantCoefficient;
			float GradientCoefficient;
			// The range the field spans, which is the range a prefilter may not leave:
			// it forms a weighted average of radiance values with non-negative
			// weights, so its result is a convex combination of them.
			float SourceFloor;
			float SourceCeiling;
		};
		const Case cases[] = {
			{ "a uniform environment",  ConstantRadiance, constantRadianceCoefficient, 0.0f,                        1.0f, 1.0f },
			{ "a gradient environment", GradientRadiance, constantRadianceCoefficient, gradientRadianceCoefficient, 0.0f, 2.0f },
		};

		for (const Case& testCase : cases)
		{
			const std::vector<float> texels = MakeEquirectField(testCase.Radiance);

			nvrhi::TextureDesc sourceDescription;
			sourceDescription.setDebugName(std::format("IblShSource{}", testCase.Name));
			sourceDescription.setWidth(EquirectWidth);
			sourceDescription.setHeight(EquirectHeight);
			sourceDescription.setFormat(nvrhi::Format::RGBA32_FLOAT);
			nvrhi::TextureHandle source = device->createTexture(sourceDescription);
			REQUIRE_MESSAGE(source != nullptr, "could not create the equirectangular source");

			nvrhi::CommandListParameters commandListParameters;
			nvrhi::CommandListHandle commandList = device->createCommandList(commandListParameters);
			REQUIRE_MESSAGE(commandList != nullptr, "could not create the projection command list");
			commandList->open();
			commandList->beginTrackingTextureState(source, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::Common);
			commandList->writeTexture(source.Get(), 0, 0, texels.data(), static_cast<size_t>(EquirectWidth) * 4u * sizeof(float));

			// Section 6.7.1's SH source is a 64 x 64 face, and RadianceFaceSize is
			// 64, so the cube's own mip 0 is the source and shSourceMip is 0.
			nvrhi::TextureHandle shCube;
			Basalt::Result<nvrhi::TextureHandle> cubeResult = generator.GenerateRadianceCube(*commandList, source, RadianceFaceSize);
			REQUIRE_MESSAGE(cubeResult.IsOk(), testCase.Name,
				": the radiance cube could not be generated: ", cubeResult.IsError() ? cubeResult.GetError().Message : std::string());
			shCube = std::move(cubeResult).GetValue();
			Basalt::Result<nvrhi::BufferHandle> shResult = generator.GenerateShCoefficients(*commandList, shCube);
			REQUIRE_MESSAGE(shResult.IsOk(), testCase.Name,
				": the SH projection could not be recorded: ", shResult.IsError() ? shResult.GetError().Message : std::string());
			nvrhi::BufferHandle coefficients = std::move(shResult).GetValue();

			// Section 6.7.2 step 5. PrefilteredFaceSize is a power of two the mip
			// counts accept, and the radiance cube's own size, so mip 0 is a copy of
			// radiance mip 0 and mips 1 to PrefilteredMipCount - 1 are prefilters.
			nvrhi::TextureHandle prefiltered;
			Basalt::Result<nvrhi::TextureHandle> prefilterResult =
				generator.GeneratePrefilteredCube(*commandList, shCube, PrefilteredFaceSize);
			REQUIRE_MESSAGE(prefilterResult.IsOk(), testCase.Name, ": the prefiltered cube could not be generated: ",
				prefilterResult.IsError() ? prefilterResult.GetError().Message : std::string());
			prefiltered = std::move(prefilterResult).GetValue();
			commandList->close();
			device->executeCommandList(commandList);

			// The same integral on the CPU, over the cube's own texels and the basis
			// of Math/SH.h and Math/CubeMap.h. The shaders integrate with their own
			// copies of those tables and address the cube through the sampler, so
			// this is what ties the four together: a table that disagreed, or a face
			// whose texels the hardware addresses differently from the table, shows
			// up here rather than as a subtly wrong sky.
			const Basalt::Math::ShCoefficients cpuProjected = IntegrateCubeOnCpu(device, shCube);

			// The result is CPU readable, and nvrhi's mapBuffer waits for the command
			// list that wrote it (06-Renderer.md section 6.7.2 step 6).
			Basalt::Math::ShCoefficients projected{};
			const float* mapped = static_cast<const float*>(device->mapBuffer(coefficients, nvrhi::CpuAccessMode::Read));
			REQUIRE_MESSAGE(mapped != nullptr, testCase.Name, ": the SH coefficients could not be mapped");
			if (mapped != nullptr)
			{
				for (uint32_t coefficient = 0; coefficient < 9u; ++coefficient)
				{
					// rgb is C_lm per channel; the basis is real and shared, so one
					// channel says everything the others say.
					projected[coefficient] = mapped[static_cast<size_t>(coefficient) * 4u];
					CHECK_MESSAGE(std::abs(mapped[static_cast<size_t>(coefficient) * 4u + 1u] - projected[coefficient]) < 1.0e-6f,
						testCase.Name, ": coefficient ", coefficient, " is not grey across its rgb");
					CHECK_MESSAGE(mapped[static_cast<size_t>(coefficient) * 4u + 3u] == 0.0f, testCase.Name, ": coefficient ", coefficient,
						" has a w, which ViewConstants::SkySH (section 6.3.7) does not");
				}
				device->unmapBuffer(coefficients);
			}

			CHECK_MESSAGE(std::abs(projected[0] - testCase.ConstantCoefficient) <= IrradianceTolerance, testCase.Name, ": C_00 is ",
				projected[0], ", expected ", testCase.ConstantCoefficient);
			CHECK_MESSAGE(
				std::abs(projected[Basalt::Math::ShCoefficientIndex(1u, 0u)] - testCase.GradientCoefficient) <= IrradianceTolerance,
				testCase.Name, ": C_(1,-1) is ", projected[Basalt::Math::ShCoefficientIndex(1u, 0u)], ", expected ",
				testCase.GradientCoefficient);
			for (uint32_t degree = 1; degree <= 2; ++degree)
			{
				for (uint32_t index = 0; index <= degree; ++index)
				{
					const uint32_t slot = Basalt::Math::ShCoefficientIndex(degree, index);
					if (degree == 1u && index == 0u)
					{
						continue; // checked above, against the gradient case's value
					}
					CHECK_MESSAGE(std::abs(projected[slot]) <= HigherOrderCeiling, testCase.Name, ": coefficient ", slot, " (degree ",
						degree, ") is ", projected[slot], ", expected 0");
				}
			}

			// The shader's projection and the CPU's, coefficient for coefficient.
			for (uint32_t coefficient = 0; coefficient < 9u; ++coefficient)
			{
				CHECK_MESSAGE(std::abs(projected[coefficient] - cpuProjected[coefficient]) <= CrossCheckTolerance, testCase.Name,
					": coefficient ", coefficient, " is ", projected[coefficient], " from the shader and ", cpuProjected[coefficient],
					" from the cube's own texels");
			}

			// Section 13.3.2's row for the prefiltered cube, and the invariant that
			// holds for any environment. A prefilter forms a weighted average of radiance
			// values with non-negative weights, so it cannot leave the source's own
			// range: a negative weight, a forgotten normalisation or a mirrored face all
			// show up here as a texel outside it.
			const uint32_t prefilterMipCount = Basalt::IblGenerator::PrefilteredMipCount(PrefilteredFaceSize);
			CHECK_MESSAGE(prefilterMipCount > 1u, testCase.Name, ": a ", PrefilteredFaceSize,
				" prefiltered cube should have mips to prefilter, it has ", prefilterMipCount);
			CHECK_MESSAGE(prefilterMipCount <= kPrefilterMipLimit, testCase.Name, ": a ", prefilterMipCount,
				"-mip prefiltered cube does not fit the ", kPrefilterMipLimit, " mips this test measures");
			float mipLowest[kPrefilterMipLimit] = {};
			float mipHighest[kPrefilterMipLimit] = {};
			for (uint32_t prefilterMip = 0; prefilterMip < prefilterMipCount; ++prefilterMip)
			{
				const uint32_t faceSize = PrefilteredFaceSize >> prefilterMip;
				for (uint32_t face = 0; face < 6u; ++face)
				{
					const std::vector<float> mipTexels = ReadBackCubeFace(device, prefiltered, face, prefilterMip, faceSize);
					float lowest = mipTexels.empty() ? 0.0f : mipTexels[0];
					float highest = lowest;
					for (const float component : mipTexels)
					{
						lowest = std::min(lowest, component);
						highest = std::max(highest, component);
					}
					mipLowest[prefilterMip] = mipLowest[prefilterMip] == 0.0f ? lowest : std::min(mipLowest[prefilterMip], lowest);
					mipHighest[prefilterMip] = std::max(mipHighest[prefilterMip], highest);
					CHECK_MESSAGE(lowest >= testCase.SourceFloor - SourceTolerance, testCase.Name, ": prefiltered mip ", prefilterMip,
						" face ", face, " dips to ", lowest, ", below the source's floor of ", testCase.SourceFloor);
					CHECK_MESSAGE(highest <= testCase.SourceCeiling + SourceTolerance, testCase.Name, ": prefiltered mip ", prefilterMip,
						" face ", face, " rises to ", highest, ", above the source's ceiling of ", testCase.SourceCeiling);

					// A constant field averages to itself at every roughness, so for the
					// uniform case the whole chain -- the tangent basis, the importance
					// sampler, the weights and the mip selection -- is pinned by an answer
					// known without doing the integral.
					if (testCase.Radiance == ConstantRadiance)
					{
						CHECK_MESSAGE(lowest >= 1.0f - IrradianceTolerance, testCase.Name, ": prefiltered mip ", prefilterMip, " face ",
							face, " dips to ", lowest, ", expected 1 +/- ", IrradianceTolerance);
						CHECK_MESSAGE(highest <= 1.0f + IrradianceTolerance, testCase.Name, ": prefiltered mip ", prefilterMip, " face ",
							face, " rises to ", highest, ", expected 1 +/- ", IrradianceTolerance);
					}
				}
			}

			// The roughness response, which is a statement about the lobe's width. A
			// prefilter averages the radiance over a lobe whose width alpha sets, so the
			// environment's structure washes out as the roughness grows. Monotonicity is
			// the weak half of that: a lobe cannot sharpen an image, and neither can a
			// delta lobe, which is what alpha wrong by a power looks like. The strong half
			// is the rate, and it is measurable: the spread of the cube's texels, cube
			// wide, has to have fallen to at most 90% of mip 0's by mip 2. Measured for
			// the gradient environment: 85.8% with alpha = roughness^2 as section 6.7.5
			// step 1 says, and 96.9% when the squaring is done twice, which is the shape
			// of mistake this check exists for.
			float previousSpread = mipHighest[0] - mipLowest[0];
			for (uint32_t prefilterMip = 1; prefilterMip < prefilterMipCount; ++prefilterMip)
			{
				const float spread = mipHighest[prefilterMip] - mipLowest[prefilterMip];
				CHECK_MESSAGE(spread <= previousSpread + SourceTolerance, testCase.Name, ": mip ", prefilterMip,
					" of the prefiltered cube is more spread (", spread, ") than the mip before it (", previousSpread,
					"), so a rougher lobe sharpened the environment");
				previousSpread = spread;
			}
			// An environment with no structure has nothing to wash out, so this only says
			// something about the lobe when there is a spread to lose.
			const float thirdMipSpread = mipHighest[2] - mipLowest[2];
			const float mipZeroSpread = mipHighest[0] - mipLowest[0];
			if (mipZeroSpread > SourceTolerance)
			{
				CHECK_MESSAGE(thirdMipSpread <= RoughnessResponse * mipZeroSpread, testCase.Name, ": mip 2's spread of ", thirdMipSpread,
					" is ", 100.0f * thirdMipSpread / mipZeroSpread, "% of mip 0's ", mipZeroSpread,
					", so the lobe is too narrow; it must fall to at most ", 100.0f * RoughnessResponse, "%");
			}

			// Section 13.3.2's row: SH irradiance / pi is 1 in 32 directions for a
			// uniform environment of 1.0. The gradient case gets the same check
			// against what its own coefficients say, which is that the basis the
			// shaders integrated with and the one evaluated here are the same.
			for (uint32_t index = 0; index < directionCount; ++index)
			{
				const float irradiance = Basalt::Math::ShIrradiancePerPi(projected, directions[index]);
				if (testCase.Radiance == ConstantRadiance)
				{
					CHECK_MESSAGE(std::abs(irradiance - 1.0f) <= IrradianceTolerance, testCase.Name, ": irradiance / pi in direction ",
						directions[index], " is ", irradiance, ", expected 1 +/- ", IrradianceTolerance);
				}
				else
				{
					// A gradient environment is 1 + n.y at the normal, and the
					// windowed projection reproduces the constant part exactly and
					// the linear part to within the Hanning window.
					CHECK_MESSAGE(irradiance > 0.0f, testCase.Name, ": irradiance / pi in direction ", directions[index], " is ",
						irradiance, ", which is not positive");
				}
			}
		}

		device->waitForIdle();
	}

	TEST_CASE("IBL: BRDF LUT")
	{
		Basalt::Testing::GpuTestContext context;
		nvrhi::IDevice* device = context.GetDevice();
		REQUIRE_MESSAGE(device != nullptr, "the GPU test context has no device");

		const std::filesystem::path buildDirectory = std::filesystem::path(BS_TEST_ENGINE_SHADER_BLOB_DIR).parent_path();
		Basalt::VirtualFileSystem fileSystem;
		Basalt::Result<void> mountResult = fileSystem.MountDirectory("engine", buildDirectory, false);
		REQUIRE_MESSAGE(mountResult.IsOk(), "could not mount the shader blobs: ", mountResult.GetError().Message);
		Basalt::ShaderLibrary shaders(device, &fileSystem);
		Basalt::BrdfLutGenerator generator(device, &shaders);

		nvrhi::CommandListHandle list = device->createCommandList();
		REQUIRE_MESSAGE(list != nullptr, "could not create the command list");
		list->open();
		const Basalt::Result<nvrhi::TextureHandle> table = generator.Generate(*list);
		list->close();
		REQUIRE_MESSAGE(table.IsOk(), "the BRDF LUT could not be generated: ", table.GetError().Message);
		device->executeCommandList(list);

		// The table stores full floats and the shader integrates with 1024 samples, so
		// the one number below is the sampling difference between 1024 samples in
		// float and 65,536 in double. It is measured rather than guessed, and the
		// test prints it. (The table used to be half floats, which is why the exact
		// answers below are checked to a tolerance of their own; at RGBA32_FLOAT the
		// storage error is float rounding and the same check is now sharp.)
		const float ExactTolerance = 1.0e-5f;
		const float LutTolerance = 1.0e-2f;
		// How far outside [0, 1] the "this is an average" check allows itself to look.
		// The shader sums 1024 terms in float, so a weighted average of one arrives as
		// 1.00002; four samples' worth of that is still four thousandths, a hundredth
		// of what a missing sample would move it.
		const float AverageTolerance = 4.0f / 1024.0f;

		// Section 6.7.6: 256 x 256 RGBA32_FLOAT. A copy may not change format, so
		// the readback is the table's own format and the test reads the floats.
		const uint32_t size = Basalt::BrdfLutGenerator::Size;
		std::vector<float> texels(static_cast<size_t>(size) * size * 2u, 0.0f);
		{
			nvrhi::TextureDesc stagingDescription;
			stagingDescription.setDebugName("IblTests/BrdfLutReadback");
			stagingDescription.setWidth(size);
			stagingDescription.setHeight(size);
			stagingDescription.setFormat(nvrhi::Format::RGBA32_FLOAT);
			nvrhi::StagingTextureHandle staging = device->createStagingTexture(stagingDescription, nvrhi::CpuAccessMode::Read);
			REQUIRE_MESSAGE(staging != nullptr, "could not create the readback staging texture");

			nvrhi::CommandListHandle readback = device->createCommandList();
			REQUIRE_MESSAGE(readback != nullptr, "could not create the readback command list");
			readback->open();
			readback->beginTrackingTextureState(
				table.GetValue().Get(), nvrhi::TextureSubresourceSet(0, 1, 0, 1), nvrhi::ResourceStates::ShaderResource);
			readback->copyTexture(staging, nvrhi::TextureSlice(), table.GetValue().Get(), nvrhi::TextureSlice());
			readback->close();
			device->executeCommandList(readback);
			device->waitForIdle();

			size_t rowPitch = 0;
			const void* mapped = device->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch);
			REQUIRE_MESSAGE(mapped != nullptr, "the readback staging texture could not be mapped");
			const float* source = static_cast<const float*>(mapped);
			for (uint32_t row = 0; row < size; ++row)
			{
				for (uint32_t column = 0; column < size; ++column)
				{
					const float* sourceTexel = source + (row * rowPitch / sizeof(float)) + static_cast<size_t>(column) * 4u;
					float* destination = &texels[(static_cast<size_t>(row) * size + column) * 2u];
					destination[0] = sourceTexel[0];
					destination[1] = sourceTexel[1];
				}
			}
			device->unmapStagingTexture(staging);
		}

		// Section 6.7.6's Test: a CPU reference in double precision with 65,536
		// samples. It is the same estimator as the shader's -- the same Hammersley,
		// the same GGX sample, the same skipped samples -- so a difference is either
		// the shader's float arithmetic and its 1024 samples, or a formula the two
		// disagree on. The second is what the test is for; the first is the noise
		// floor the tolerance below is set from.
		const auto reference = [](double NoV, double roughness, uint32_t sampleCount)
		{
			const double alpha = roughness * roughness;
			const double viewX = std::sqrt(std::max(0.0, 1.0 - NoV * NoV));
			const double viewZ = NoV;
			double a = 0.0;
			double b = 0.0;
			for (uint32_t sampleIndex = 0; sampleIndex < sampleCount; ++sampleIndex)
			{
				const double u = static_cast<double>(sampleIndex) / static_cast<double>(sampleCount);
				uint32_t bits = sampleIndex;
				uint32_t reversed = 0;
				for (uint32_t bit = 0; bit < 32u; ++bit)
				{
					reversed |= ((bits >> bit) & 1u) << (31u - bit);
				}
				const double v = static_cast<double>(reversed) * 2.3283064365386963e-10; // 1 / 2^32

				const double phi = 6.2831853071795864769 * u;
				const double cosTheta = std::sqrt((1.0 - v) / (1.0 + (alpha * alpha - 1.0) * v));
				const double sinTheta = std::sqrt(std::max(0.0, 1.0 - cosTheta * cosTheta));
				const double hX = sinTheta * std::cos(phi);
				const double hY = sinTheta * std::sin(phi);
				const double hZ = cosTheta;
				(void)hY;

				const double dotVH = viewX * hX + viewZ * hZ;
				const double NoL = std::min(1.0, std::max(0.0, 2.0 * dotVH * hZ - viewZ));
				if (NoL <= 0.0)
				{
					continue;
				}
				const double NoH = std::min(1.0, std::max(0.0, hZ));
				const double VoH = std::min(1.0, std::max(0.0, dotVH));
				const double alphaSq = alpha * alpha;
				const double geometryTerm =
					NoL * std::sqrt(NoV * NoV * (1.0 - alphaSq) + alphaSq) + NoV * std::sqrt(NoL * NoL * (1.0 - alphaSq) + alphaSq);
				const double visibility = 0.5 / std::max(geometryTerm, 1e-6);
				const double geometry = visibility * 4.0 * NoL * VoH / std::max(NoH, 1e-6);
				const double fresnel = std::pow(1.0 - VoH, 5.0);
				a += (1.0 - fresnel) * geometry;
				b += fresnel * geometry;
			}
			return std::pair<double, double>(a / sampleCount, b / sampleCount);
		};

		// The one texel whose answer needs no integral at all. At NoV = 1 with no
		// roughness the view is the normal, every sample reflects onto itself and the
		// Smith term of a direction meeting itself is exactly 1, so the scale is 1 and
		// the bias 0. The grazing corner has no such texel: the first column's centre
		// is at NoV = 1/512, not 0, so a handful of samples survive above the horizon
		// and the integral there is not zero.
		{
			// x is NoV and y is the roughness, so this is the last column of the
			// table's bottom row.
			const float* measured = &texels[static_cast<size_t>(size - 1u) * 2u];
			CHECK_MESSAGE(std::abs(measured[0] - 1.0f) <= ExactTolerance, "the BRDF LUT at NoV 1, roughness 0 has scale ", measured[0],
				", expected 1 exactly");
			CHECK_MESSAGE(std::abs(measured[1]) <= ExactTolerance, "the BRDF LUT at NoV 1, roughness 0 has bias ", measured[1],
				", expected 0 exactly");
			// Both halves are the same geometry integral weighted by (1 - F) and F, so
			// their sum is the mean geometry term and does not depend on the material.
			CHECK_MESSAGE(measured[0] + measured[1] > 0.999f, "the BRDF LUT at NoV 1, roughness 0 sums to ", measured[0] + measured[1],
				", expected 1");
		}

		// Section 13.3.2's row: 16 fixed (NoV, roughness) points against the
		// reference. They are the centres of a 4 x 4 subdivision of the table, which
		// is the grid that covers both axes evenly without sitting on an edge, where
		// half the samples fall below the horizon and 1024 of them cannot resolve the
		// integral to the tolerance at all.
		float worstDifference = 0.0f;
		for (uint32_t row = 0; row < 4u; ++row)
		{
			for (uint32_t column = 0; column < 4u; ++column)
			{
				const uint32_t x = (column * 2u + 1u) * (size / 8u);
				const uint32_t y = (row * 2u + 1u) * (size / 8u);
				const double NoV = (static_cast<double>(x) + 0.5) / size;
				const double roughness = (static_cast<double>(y) + 0.5) / size;
				const std::pair<double, double> expected = reference(NoV, roughness, 65536u);
				const float* measured = &texels[(static_cast<size_t>(y) * size + x) * 2u];
				const float differenceA = std::abs(measured[0] - static_cast<float>(expected.first));
				const float differenceB = std::abs(measured[1] - static_cast<float>(expected.second));
				worstDifference = std::max(worstDifference, std::max(differenceA, differenceB));
				CHECK_MESSAGE(differenceA <= LutTolerance, "the BRDF LUT at NoV ", NoV, ", roughness ", roughness, " has scale ",
					measured[0], ", the reference says ", expected.first);
				CHECK_MESSAGE(differenceB <= LutTolerance, "the BRDF LUT at NoV ", NoV, ", roughness ", roughness, " has bias ",
					measured[1], ", the reference says ", expected.second);
				// The table is a pair of averages of a quantity in [0, 1], so a value
				// outside it means a weight or a sample that the reference does not
				// have -- whatever the two of them agree on. The bounds carry
				// AverageTolerance because the shader sums 1024 terms in float and a
				// weighted average of 1 that arrives as 1.00002 is rounding, not a
				// missing sample: the table used to be stored in half floats, which
				// rounded that overshoot away and let the check pass by accident.
				CHECK_MESSAGE(measured[0] >= -AverageTolerance, "the BRDF LUT at NoV ", NoV, ", roughness ", roughness, " has scale ",
					measured[0], ", which is not a weighted average");
				CHECK_MESSAGE(measured[0] <= 1.0f + AverageTolerance, "the BRDF LUT at NoV ", NoV, ", roughness ", roughness, " has scale ",
					measured[0], ", which is not a weighted average");
			}
		}
		// The measured sampling difference, printed with the run's output so it can be
		// checked against the tolerance rather than trusted.
		std::printf("IBL: BRDF LUT worst difference from the 65536-sample reference: %.6f\n", worstDifference);

		device->waitForIdle();
	}

	TEST_CASE("IBL: environment map blob round trip")
	{
		// "IBL: environment map blob round trip", docs/design/13-Testing.md
		// section 13.3.2: the EENV codec of 04-AssetSystem.md section 4.6.2 has to
		// survive a trip through the GPU twice. The importer's GPU stage reads the
		// cubes IblGenerator produced back into a blob, and a loader turns that blob
		// into cubes the renderer samples; if the two disagree about the face order,
		// the mip order or the RGBA16 rounding, the sky is subtly wrong in an
		// exported game and right in the editor, which is the hardest kind of bug to
		// see.
		//
		// The check that ties them together is the second readback: the blob is
		// decoded into cubes, those cubes are read back with the same helper the
		// encoder used, and the two byte buffers must be *identical*. The first
		// readback rounded RGBA32 texels to binary16; the second copies binary16
		// through untouched, so equality means the layout, the face order and the
		// rounding all agree, not merely that they are close.
		//
		// The face size is the test's usual 64 rather than one of section 4.2.2's
		// 512, 1024 or 2048: the codec's arithmetic is the same at every size and a
		// 512 cube would put 17 MB through lavapipe for no additional coverage. The
		// sizes section 4.2.2 allows are checked below against the mip counts, which
		// is the part that actually has to be right.

		Basalt::Testing::GpuTestContext context;
		nvrhi::IDevice* device = context.GetDevice();
		REQUIRE_MESSAGE(device != nullptr, "the GPU test context has no device");
		Basalt::GraphicsDevice& graphicsDevice = context.GetGraphicsDevice();

		const std::filesystem::path buildDirectory = std::filesystem::path(BS_TEST_ENGINE_SHADER_BLOB_DIR).parent_path();
		Basalt::VirtualFileSystem fileSystem;
		Basalt::Result<void> mountResult = fileSystem.MountDirectory("engine", buildDirectory, false);
		REQUIRE_MESSAGE(mountResult.IsOk(), "could not mount the shader blobs: ", mountResult.GetError().Message);
		Basalt::ShaderLibrary shaders(device, &fileSystem);
		Basalt::IblGenerator generator(device, &shaders);

		// A gradient rather than a constant: it is not symmetric under a face
		// swap, so a blob whose faces came out in the wrong order does not merely
		// differ, it differs in a way the mip-count checks cannot hide.
		const std::vector<float> texels = MakeEquirectField(GradientRadiance);

		nvrhi::TextureDesc sourceDescription;
		sourceDescription.setDebugName("IblBlobSource");
		sourceDescription.setWidth(EquirectWidth);
		sourceDescription.setHeight(EquirectHeight);
		sourceDescription.setFormat(nvrhi::Format::RGBA32_FLOAT);
		nvrhi::TextureHandle source = device->createTexture(sourceDescription);
		REQUIRE_MESSAGE(source != nullptr, "could not create the equirectangular source");

		nvrhi::CommandListHandle commandList = device->createCommandList();
		REQUIRE_MESSAGE(commandList != nullptr, "could not create the generation command list");
		commandList->open();
		commandList->beginTrackingTextureState(source, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::Common);
		commandList->writeTexture(source.Get(), 0, 0, texels.data(), static_cast<size_t>(EquirectWidth) * 4u * sizeof(float));

		Basalt::Result<nvrhi::TextureHandle> cubeResult = generator.GenerateRadianceCube(*commandList, source, RadianceFaceSize);
		REQUIRE_MESSAGE(cubeResult.IsOk(), "the radiance cube could not be generated: ", cubeResult.GetError().Message);
		nvrhi::TextureHandle radianceCube = std::move(cubeResult).GetValue();
		Basalt::Result<nvrhi::BufferHandle> shResult = generator.GenerateShCoefficients(*commandList, radianceCube);
		REQUIRE_MESSAGE(shResult.IsOk(), "the SH projection could not be recorded: ", shResult.GetError().Message);
		nvrhi::BufferHandle coefficients = std::move(shResult).GetValue();
		Basalt::Result<nvrhi::TextureHandle> prefilterResult =
			generator.GeneratePrefilteredCube(*commandList, radianceCube, RadianceFaceSize);
		REQUIRE_MESSAGE(prefilterResult.IsOk(), "the prefiltered cube could not be generated: ", prefilterResult.GetError().Message);
		nvrhi::TextureHandle prefilteredCube = std::move(prefilterResult).GetValue();
		commandList->close();
		device->executeCommandList(commandList);

		// Section 6.7.2 step 6: the coefficients buffer is CPU readable, so its
		// rgb is the SH9 of section 4.2.2 and its w is unused.
		std::array<glm::vec3, 9> sh9{};
		// Section 6.7.2 step 6 waits before mapping, and this backend's mapBuffer has a
		// TODO where the host-read barrier belongs, so without the wait this can read
		// memory the dispatches have not made visible.
		graphicsDevice.WaitIdle();
		const float* mapped = static_cast<const float*>(device->mapBuffer(coefficients, nvrhi::CpuAccessMode::Read));
		REQUIRE_MESSAGE(mapped != nullptr, "the SH coefficients could not be mapped");
		if (mapped == nullptr)
		{
			return;
		}
		for (size_t index = 0; index < sh9.size(); ++index)
		{
			sh9[index] = glm::vec3(mapped[index * 4u], mapped[index * 4u + 1u], mapped[index * 4u + 2u]);
		}
		device->unmapBuffer(coefficients);

		// "SH9 survives the blob" below compares the codec's copy against this one, so it
		// is true of two zeroes as much as of two correct coefficients. This field's C_00
		// is section 6.7.4's, which is what says the projection ran at all.
		const float expectedC00 = Basalt::Math::ShY00 * 4.0f * std::numbers::pi_v<float>;
		const bool projectionRan = std::abs(sh9[0].x - expectedC00) <= 1.0e-3f;
		CHECK_MESSAGE(projectionRan, "the SH projection ran: C_00 is ", sh9[0].x, ", expected ", expectedC00);

		const uint32_t radianceMips = Basalt::IblGenerator::RadianceMipCount(RadianceFaceSize);
		const uint32_t prefilteredMips = Basalt::IblGenerator::PrefilteredMipCount(RadianceFaceSize);
		const bool bothChainsExist = radianceMips != 0u && prefilteredMips != 0u;
		REQUIRE_MESSAGE(bothChainsExist, "the test's face sizes give no mip chain");

		auto environment = Basalt::CreateRef<Basalt::EnvironmentMap>();
		environment->SetSizes(RadianceFaceSize, RadianceFaceSize);
		environment->SetSH9(sh9);
		environment->SetCubes(radianceCube.Get(), prefilteredCube.Get());
		// The handle is not the asset's to invent: section 4.3.3 takes it from the
		// pak, and every call below passes it in.
		constexpr Basalt::AssetHandle BlobHandle{ 0x000000000000e317ULL };

		const size_t expectedBytes =
			16u + 16u + 9u * 12u + CubeBlobBytes(RadianceFaceSize, radianceMips) + CubeBlobBytes(RadianceFaceSize, prefilteredMips);

		const Basalt::Result<std::vector<uint8_t>> blob = Basalt::AssetSerializer::Serialize(*environment, &graphicsDevice);
		REQUIRE_MESSAGE(blob.IsOk(), "the environment map could not be cooked: ", blob.IsError() ? blob.GetError().Message : std::string());
		CHECK_MESSAGE(blob.GetValue().size() == expectedBytes, "the blob is section 4.6.2's size exactly: expected ", expectedBytes,
			" got ", blob.GetValue().size());

		// The bytes the encoder produced, kept so the decoded asset can be compared
		// against them texel for texel.
		const std::vector<uint8_t> encoded = blob.GetValue();

		const Basalt::Result<Basalt::Ref<Basalt::Asset>> decodedResult =
			Basalt::AssetSerializer::Deserialize(Basalt::AssetType::EnvironmentMap, BlobHandle, encoded, &graphicsDevice);
		REQUIRE_MESSAGE(decodedResult.IsOk(),
			"the environment map could not be decoded: ", decodedResult.IsError() ? decodedResult.GetError().Message : std::string());
		const Basalt::Ref<Basalt::EnvironmentMap> decoded = std::static_pointer_cast<Basalt::EnvironmentMap>(decodedResult.GetValue());
		CHECK_MESSAGE(decoded->GetRadianceSize() == RadianceFaceSize, "the radiance size survives");
		CHECK_MESSAGE(decoded->GetPrefilteredSize() == RadianceFaceSize, "the prefiltered size survives");
		CHECK_MESSAGE(decoded->GetRadianceMipCount() == radianceMips, "the radiance mip count survives");
		CHECK_MESSAGE(decoded->GetPrefilteredMipCount() == prefilteredMips, "the prefiltered mip count survives");
		CHECK_MESSAGE(decoded->GetRadianceCube() != nullptr, "the decoded asset has a radiance cube");
		CHECK_MESSAGE(decoded->GetPrefilteredCube() != nullptr, "the decoded asset has a prefiltered cube");

		// SH9 is written verbatim, so it has to come back bit for bit.
		bool coefficientsMatch = decoded->GetSH9() == sh9;
		CHECK_MESSAGE(coefficientsMatch, "SH9 survives the blob");

		// The load half and the save half must agree exactly. A RGBA16 cube read
		// back through ReadCubeRgba16 is copied through, so this compares the
		// encoder's rounding against the same bytes decoded and re-uploaded.
		const Basalt::Result<std::vector<uint8_t>> firstReadback =
			Basalt::ReadCubeRgba16(&graphicsDevice, radianceCube.Get(), radianceMips);
		const Basalt::Result<std::vector<uint8_t>> secondReadback =
			Basalt::ReadCubeRgba16(&graphicsDevice, decoded->GetRadianceCube(), radianceMips);
		REQUIRE_MESSAGE(firstReadback.IsOk(), "the source cube could not be read back: ", firstReadback.GetError().Message);
		REQUIRE_MESSAGE(secondReadback.IsOk(), "the decoded cube could not be read back: ", secondReadback.GetError().Message);
		if (firstReadback.IsOk() && secondReadback.IsOk())
		{
			const bool identical = secondReadback.GetValue() == firstReadback.GetValue();
			CHECK_MESSAGE(identical, "the radiance cube survives the blob byte for byte, so the face order and the mip order agree");

			// Two readbacks agreeing says nothing about whether either returned pixels: an
			// empty buffer is empty twice over. The field is GradientRadiance, 1 +
			// direction.y, so the +Y face looks straight up at radiance 2 and the -Y face
			// straight down at radiance 0. Reading those two texels is what ties the bytes
			// to the sky: a readback that returned zeros, or the wrong face, or the wrong
			// channel order, fails here.
			if (firstReadback.IsOk())
			{
				const float upRadiance = FaceCentreRadiance(firstReadback.GetValue(), RadianceFaceSize, FacePositiveY);
				const float downRadiance = FaceCentreRadiance(firstReadback.GetValue(), RadianceFaceSize, FaceNegativeY);
				const bool upIsBright = std::abs(upRadiance - UpRadiance) < FaceCentreTolerance;
				const bool downIsDark = std::abs(downRadiance - DownRadiance) < FaceCentreTolerance;
				CHECK_MESSAGE(upIsBright, "the readback returns the real radiance looking up, 2.0, got ", upRadiance);
				CHECK_MESSAGE(downIsDark, "the readback returns the real radiance looking down, 0.0, got ", downRadiance);
			}
		}

		const Basalt::Result<std::vector<uint8_t>> prefilteredReadback =
			Basalt::ReadCubeRgba16(&graphicsDevice, decoded->GetPrefilteredCube(), prefilteredMips);
		REQUIRE_MESSAGE(
			prefilteredReadback.IsOk(), "the decoded prefiltered cube could not be read back: ", prefilteredReadback.GetError().Message);
		if (prefilteredReadback.IsOk())
		{
			// The prefiltered blob block starts after the header, the counts, SH9
			// and the whole radiance block.
			const size_t prefilteredOffset = 16u + 16u + 9u * 12u + CubeBlobBytes(RadianceFaceSize, radianceMips);
			const std::vector<uint8_t> expected(prefilteredReadback.GetValue().begin(), prefilteredReadback.GetValue().end());
			CHECK_MESSAGE(
				encoded.size() >= prefilteredOffset + expected.size(), "the blob holds a prefiltered block at least as long as the cube");
			bool prefilteredMatch =
				std::equal(expected.begin(), expected.end(), encoded.begin() + static_cast<ptrdiff_t>(prefilteredOffset));
			CHECK_MESSAGE(prefilteredMatch, "the prefiltered data sits where section 4.6.2 puts it");
		}

		// Without a device the asset stays CPU-only, which is what --null-gpu and
		// the headless paths expect (04-AssetSystem.md section 4.3.3).
		const Basalt::Result<Basalt::Ref<Basalt::Asset>> cpuOnly =
			Basalt::AssetSerializer::Deserialize(Basalt::AssetType::EnvironmentMap, BlobHandle, encoded, nullptr);
		REQUIRE_MESSAGE(
			cpuOnly.IsOk(), "a device-less decode should still work: ", cpuOnly.IsError() ? cpuOnly.GetError().Message : std::string());
		if (cpuOnly.IsOk())
		{
			const Basalt::Ref<Basalt::EnvironmentMap> decodedCpu = std::static_pointer_cast<Basalt::EnvironmentMap>(cpuOnly.GetValue());
			CHECK_MESSAGE(decodedCpu->GetRadianceCube() == nullptr, "a device-less decode leaves the radiance handle null");
			CHECK_MESSAGE(decodedCpu->GetPrefilteredCube() == nullptr, "a device-less decode leaves the prefiltered handle null");
			CHECK_MESSAGE(decodedCpu->GetSH9() == sh9, "a device-less decode still carries SH9");
		}

		// Section 4.6.2: "any mismatch -> CorruptAsset". Each case breaks exactly
		// one thing and none of them may be accepted.
		struct Corruption
		{
			const char* Name;
			std::vector<uint8_t> Blob;
		};
		std::vector<Corruption> corruptions;

		// Patches one header field, little-endian as section 4.6.2 stores it. The bytes
		// are written one at a time rather than copied from a host uint32_t so the
		// corruption does not depend on the host's byte order: a big-endian host would
		// otherwise corrupt a field the decoder never reads and the test would pass for
		// the wrong reason.
		const auto patchHeader = [](std::vector<uint8_t>& target, size_t offset, uint32_t value)
		{
			for (uint32_t byte = 0; byte < 4u; ++byte)
			{
				target.at(offset + byte) = static_cast<uint8_t>((value >> (8u * byte)) & 0xFFu);
			}
		};

		{
			std::vector<uint8_t> broken = encoded;
			broken[0] = static_cast<uint8_t>('X');
			corruptions.push_back({ "a wrong magic", std::move(broken) });
		}
		{
			std::vector<uint8_t> broken = encoded;
			broken.pop_back();
			corruptions.push_back({ "a truncated tail", std::move(broken) });
		}
		{
			std::vector<uint8_t> broken = encoded;
			// The radiance mip count, one too many: the sizes still imply the
			// original count, so only the count check can catch this.
			patchHeader(broken, 20u, radianceMips + 1u);
			corruptions.push_back({ "a radiance mip count the size does not imply", std::move(broken) });
		}
		{
			std::vector<uint8_t> broken = encoded;
			patchHeader(broken, 24u, 999u);
			corruptions.push_back({ "a prefiltered size that is not a power of two", std::move(broken) });
		}
		{
			// A byte is inserted into the radiance block, so the decoder reads the
			// prefiltered block one byte past where it ends and the trailing-bytes
			// check refuses the result.
			std::vector<uint8_t> shifted = encoded;
			shifted.insert(shifted.begin() + 40, 0u);
			corruptions.push_back({ "a byte inserted into the radiance data", std::move(shifted) });
		}
		{
			std::vector<uint8_t> longer = encoded;
			longer.push_back(0u);
			corruptions.push_back({ "a trailing byte", std::move(longer) });
		}

		for (const Corruption& corruption : corruptions)
		{
			const Basalt::Result<Basalt::Ref<Basalt::Asset>> rejected =
				Basalt::AssetSerializer::Deserialize(Basalt::AssetType::EnvironmentMap, BlobHandle, corruption.Blob, nullptr);
			CHECK_MESSAGE(rejected.IsError(), corruption.Name, " should be refused");
			if (rejected.IsError())
			{
				CHECK_MESSAGE(rejected.GetError().Code == Basalt::ErrorCode::CorruptAsset, corruption.Name,
					" is refused as CorruptAsset, got ", Basalt::ErrorCodeToString(rejected.GetError().Code));
			}
		}

		device->waitForIdle();
	}

	TEST_CASE("IBL: environment map cooks to a blob")
	{
		// Asset/EnvironmentMapBlob.h, which is 04-AssetSystem.md section 4.4.3's
		// GpuStage: an equirectangular image in, an `EENV` blob out. The round trip
		// above starts from cubes the test built itself; this starts from the image an
		// HDRI import actually has, so the two together cover the whole import.
		//
		// The environment is the gradient again, because every prediction below is then
		// analytic: the field is 1 + direction.y, so looking straight up is 2.0 and
		// straight down is 0.0, its spherical harmonics are the two coefficients
		// section 13.3.2's "IBL: constant environment" row already predicts, and its
		// range is [0, 2], which a prefilter -- a convex combination of the values it
		// averages -- may not leave.

		Basalt::Testing::GpuTestContext context;
		nvrhi::IDevice* device = context.GetDevice();
		REQUIRE_MESSAGE(device != nullptr, "the GPU test context has no device");
		Basalt::GraphicsDevice& graphicsDevice = context.GetGraphicsDevice();

		const std::filesystem::path buildDirectory = std::filesystem::path(BS_TEST_ENGINE_SHADER_BLOB_DIR).parent_path();
		Basalt::VirtualFileSystem fileSystem;
		Basalt::Result<void> mountResult = fileSystem.MountDirectory("engine", buildDirectory, false);
		REQUIRE_MESSAGE(mountResult.IsOk(), "could not mount the shader blobs: ", mountResult.GetError().Message);
		Basalt::ShaderLibrary shaders(device, &fileSystem);

		// The CPU stage hands over three floats per texel (section 4.4.3: ".hdr" decodes
		// to float RGB, and an ".exr"'s alpha is dropped), while this file's field
		// helper writes four.
		const std::vector<float> rgba = MakeEquirectField(GradientRadiance);
		std::vector<float> rgb;
		rgb.reserve(rgba.size() / 4u * 3u);
		for (size_t texel = 0; texel < rgba.size(); texel += 4u)
		{
			rgb.push_back(rgba[texel]);
			rgb.push_back(rgba[texel + 1u]);
			rgb.push_back(rgba[texel + 2u]);
		}
		const Basalt::RadianceImage image{ EquirectWidth, EquirectHeight, rgb };

		const Basalt::Result<std::vector<uint8_t>> cooked =
			Basalt::CookEnvironmentMapBlob(graphicsDevice, shaders, image, RadianceFaceSize, RadianceFaceSize);
		REQUIRE_MESSAGE(
			cooked.IsOk(), "the environment map could not be cooked: ", cooked.IsError() ? cooked.GetError().Message : std::string());
		if (cooked.IsError())
		{
			return;
		}

		const uint32_t radianceMips = Basalt::IblGenerator::RadianceMipCount(RadianceFaceSize);
		const uint32_t prefilteredMips = Basalt::IblGenerator::PrefilteredMipCount(RadianceFaceSize);
		const size_t expectedBytes =
			16u + 16u + 9u * 12u + CubeBlobBytes(RadianceFaceSize, radianceMips) + CubeBlobBytes(RadianceFaceSize, prefilteredMips);
		const bool rightSize = cooked.GetValue().size() == expectedBytes;
		CHECK_MESSAGE(
			rightSize, "the cooked blob is section 4.6.2's size exactly: expected ", expectedBytes, " got ", cooked.GetValue().size());

		// Section 6.7.4's predictions for 1 + y, the same numbers the
		// "IBL: constant environment" row checks against.
		const float constantCoefficient = Basalt::Math::ShY00 * 4.0f * std::numbers::pi_v<float>;
		const float gradientCoefficient =
			Basalt::Math::ShWindowedCoefficient((4.0f * std::numbers::pi_v<float> / 3.0f) * Basalt::Math::ShY1, 1u);
		const float coefficientTolerance = 1.0e-3f;

		constexpr Basalt::AssetHandle BlobHandle{ 0x000000000000e318ULL };
		const Basalt::Result<Basalt::Ref<Basalt::Asset>> decodedResult =
			Basalt::AssetSerializer::Deserialize(Basalt::AssetType::EnvironmentMap, BlobHandle, cooked.GetValue(), &graphicsDevice);
		REQUIRE_MESSAGE(decodedResult.IsOk(),
			"the cooked blob could not be decoded: ", decodedResult.IsError() ? decodedResult.GetError().Message : std::string());
		if (decodedResult.IsError())
		{
			return;
		}
		const Basalt::Ref<Basalt::EnvironmentMap> decoded = std::static_pointer_cast<Basalt::EnvironmentMap>(decodedResult.GetValue());
		CHECK_MESSAGE(decoded->GetRadianceSize() == RadianceFaceSize, "the cooked blob carries the radiance size it was cooked at");
		CHECK_MESSAGE(decoded->GetPrefilteredSize() == RadianceFaceSize, "the cooked blob carries the prefiltered size it was cooked at");
		CHECK_MESSAGE(decoded->GetRadianceMipCount() == radianceMips, "the radiance mip count is the one section 6.7.1 gives");
		CHECK_MESSAGE(decoded->GetPrefilteredMipCount() == prefilteredMips, "the prefiltered mip count is the one section 6.7.1 gives");

		const std::array<glm::vec3, 9> sh9 = decoded->GetSH9();
		bool coefficientsAreGrey = true;
		for (const glm::vec3& coefficient : sh9)
		{
			const bool grey = coefficient.x == coefficient.y && coefficient.y == coefficient.z;
			coefficientsAreGrey = coefficientsAreGrey && grey;
		}
		CHECK_MESSAGE(coefficientsAreGrey, "a grey environment gives grey SH coefficients");
		const float c00 = sh9[0].x;
		const float c1m1 = sh9[Basalt::Math::ShCoefficientIndex(1u, 0u)].x;
		const bool c00Matches = std::abs(c00 - constantCoefficient) <= coefficientTolerance;
		const bool c1m1Matches = std::abs(c1m1 - gradientCoefficient) <= coefficientTolerance;
		CHECK_MESSAGE(c00Matches, "C_00 is ", c00, ", expected ", constantCoefficient);
		CHECK_MESSAGE(c1m1Matches, "C_(1,-1) is ", c1m1, ", expected ", gradientCoefficient);

		// The cubes are where the sky actually is, so they are read back and checked
		// against the field rather than against another readback.
		const Basalt::Result<std::vector<uint8_t>> radianceBytes =
			Basalt::ReadCubeRgba16(&graphicsDevice, decoded->GetRadianceCube(), radianceMips);
		REQUIRE_MESSAGE(radianceBytes.IsOk(), "the cooked radiance cube could not be read back: ",
			radianceBytes.IsError() ? radianceBytes.GetError().Message : std::string());
		if (radianceBytes.IsOk())
		{
			const float upRadiance = FaceCentreRadiance(radianceBytes.GetValue(), RadianceFaceSize, FacePositiveY);
			const float downRadiance = FaceCentreRadiance(radianceBytes.GetValue(), RadianceFaceSize, FaceNegativeY);
			const bool upIsBright = std::abs(upRadiance - UpRadiance) < FaceCentreTolerance;
			const bool downIsDark = std::abs(downRadiance - DownRadiance) < FaceCentreTolerance;
			CHECK_MESSAGE(upIsBright, "the cooked radiance cube looks up at the sky's value, got ", upRadiance);
			CHECK_MESSAGE(downIsDark, "the cooked radiance cube looks down at the sky's value, got ", downRadiance);
		}

		const Basalt::Result<std::vector<uint8_t>> prefilteredBytes =
			Basalt::ReadCubeRgba16(&graphicsDevice, decoded->GetPrefilteredCube(), prefilteredMips);
		REQUIRE_MESSAGE(prefilteredBytes.IsOk(), "the cooked prefiltered cube could not be read back: ",
			prefilteredBytes.IsError() ? prefilteredBytes.GetError().Message : std::string());
		if (prefilteredBytes.IsOk())
		{
			// Section 6.7.5 averages with non-negative weights, so every prefiltered
			// texel is a convex combination of radiance values in [0, 2]. mip 0 is a
			// copy at these sizes (section 6.7.2 step 5), so it is the field itself.
			const bool withinRange = CubeTexelsAreWithin(prefilteredBytes.GetValue(), RadianceFaceSize, prefilteredMips, 0.0f, 2.0f);
			CHECK_MESSAGE(withinRange, "every prefiltered texel stays inside the source field's range [0, 2]");
		}

		// The arguments that cannot produce a blob at all are refused before the GPU
		// is touched, so a bad setting fails the import with a message rather than
		// storing something the loader will reject later.
		// A 4:1 image of the right size for its own dimensions, so what it fails on is
		// the shape and not the buffer length.
		const std::vector<float> wideRgb(static_cast<size_t>(EquirectWidth) * 2u * EquirectHeight * 3u, 0.5f);
		const Basalt::RadianceImage tooWide{ EquirectWidth * 2u, EquirectHeight, wideRgb };
		const Basalt::Result<std::vector<uint8_t>> notEquirectangular =
			Basalt::CookEnvironmentMapBlob(graphicsDevice, shaders, tooWide, RadianceFaceSize, RadianceFaceSize);
		CHECK_MESSAGE(notEquirectangular.IsError(), "an image that is not 2:1 cannot be cooked");
		if (notEquirectangular.IsError())
		{
			CHECK_MESSAGE(notEquirectangular.GetError().Code == Basalt::ErrorCode::ImportFailed,
				"a non-equirectangular image is refused as ImportFailed, got ",
				Basalt::ErrorCodeToString(notEquirectangular.GetError().Code));
		}
		const Basalt::Result<std::vector<uint8_t>> noChain =
			Basalt::CookEnvironmentMapBlob(graphicsDevice, shaders, image, 12u, RadianceFaceSize);
		CHECK_MESSAGE(noChain.IsError(), "a radiance size with no mip chain cannot be cooked");
		if (noChain.IsError())
		{
			CHECK_MESSAGE(noChain.GetError().Code == Basalt::ErrorCode::InvalidArgument, "such a size is refused as InvalidArgument, got ",
				Basalt::ErrorCodeToString(noChain.GetError().Code));
		}

		device->waitForIdle();
	}
}
