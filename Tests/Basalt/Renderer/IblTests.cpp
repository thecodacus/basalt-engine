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

#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/IblGenerator.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "Common/GpuTestContext.h"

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
	constexpr uint32_t FaceNegativeZ = 5;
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

	// One face of the cube's mip 0, read back through a staging texture of its own:
	// a cube face is addressed by arraySlice, and mapping a staging texture
	// addresses one slice at a time.
	FaceSummary ReadBackFace(nvrhi::IDevice* device, nvrhi::TextureHandle cube, uint32_t face)
	{
		nvrhi::TextureDesc stagingDescription;
		stagingDescription.setDebugName(std::format("IblTestsReadback{}", face));
		stagingDescription.setWidth(RadianceFaceSize);
		stagingDescription.setHeight(RadianceFaceSize);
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
		commandList->beginTrackingTextureState(cube.Get(), nvrhi::TextureSubresourceSet(0, 1, face, 1), nvrhi::ResourceStates::Common);
		nvrhi::TextureSlice destination;
		nvrhi::TextureSlice source;
		source.arraySlice = face;
		commandList->copyTexture(staging, destination, cube.Get(), source);
		commandList->close();
		device->executeCommandList(commandList);
		// The staging texture is released when its handle dies below, so the device
		// must be idle first.
		device->waitForIdle();

		FaceSummary summary;
		float weightedColumn = 0.0f;
		float weightedRow = 0.0f;
		const size_t rowFloats = static_cast<size_t>(RadianceFaceSize) * 4u;
		std::vector<float> texels(rowFloats * RadianceFaceSize, 0.0f);
		size_t rowPitch = 0;
		const float* mapped =
			static_cast<const float*>(device->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch));
		REQUIRE_MESSAGE(mapped != nullptr, "could not map the readback staging texture");
		if (mapped != nullptr)
		{
			const size_t rowFloats2 = rowPitch / sizeof(float);
			for (uint32_t row = 0; row < RadianceFaceSize; ++row)
			{
				std::memcpy(&texels[static_cast<size_t>(row) * rowFloats], mapped + static_cast<size_t>(row) * rowFloats2,
					rowFloats * sizeof(float));
			}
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
		}
		device->unmapStagingTexture(staging);
		if (summary.TotalRadiance > 0.0f)
		{
			summary.CentreOfMassX = weightedColumn / summary.TotalRadiance;
			summary.CentreOfMassY = weightedRow / summary.TotalRadiance;
		}
		return summary;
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
			{ "the centre of the image",     0.5f,                  0.5f,                 FaceNegativeZ, 0,  0  },
			// Its top edge is +Y: face 2, at its centre.
			{ "the top edge of the image",   0.5f,                  0.0f,                 FacePositiveY, 0,  0  },
			// Two texels below the centre is world -Y of -Z, and v grows downward
			// on every face, so the feature lands above the centre row of face 5.
			{ "two texels below the centre", 0.5f,                  0.5f + 2.0f * texelV, FaceNegativeZ, 0,  -1 },
			// Two texels past the middle of the image is world +X of +Z, and u
			// grows towards -x on face 0, so it lands left of the centre column.
			{ "two texels past the middle",  0.75f + 2.0f * texelU, 0.5f,                 FacePositiveX, -1, 0  },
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
}
