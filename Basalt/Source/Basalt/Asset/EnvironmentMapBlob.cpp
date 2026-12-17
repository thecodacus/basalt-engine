#include "Basalt/Asset/EnvironmentMapBlob.h"

#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/EnvironmentMap.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/IblGenerator.h"
#include "Basalt/Renderer/ShaderLibrary.h"

#include <glm/ext/vector_float3.hpp>
#include <nvrhi/nvrhi.h>

namespace Basalt
{
	namespace
	{
		// Section 6.7.2 step 1 uploads the image as RGBA32_FLOAT with alpha = 1, so
		// the source's three floats per texel become four here. The alpha is never
		// sampled -- section 4.4.3 drops it when decoding -- but the format's
		// channel count is part of the shader's contract (section 6.3.9).
		std::vector<float> ToRgba(const RadianceImage& image)
		{
			std::vector<float> texels(static_cast<size_t>(image.Width) * image.Height * 4u, 0.0f);
			for (size_t texel = 0; texel < texels.size() / 4u; ++texel)
			{
				texels[texel * 4u + 3u] = 1.0f;
				for (uint32_t channel = 0; channel < 3u; ++channel)
				{
					texels[texel * 4u + channel] = image.Rgb[texel * 3u + channel];
				}
			}
			return texels;
		}

		// Section 6.7.2 step 6: the SH buffer is CPU readable, and its w is unused,
		// so the rgb of each of the nine float4s is one coefficient.
		Result<std::array<glm::vec3, 9>> ReadShCoefficients(nvrhi::IDevice* impl, nvrhi::BufferHandle buffer)
		{
			std::array<glm::vec3, 9> coefficients{};
			const float* mapped = static_cast<const float*>(impl->mapBuffer(buffer, nvrhi::CpuAccessMode::Read));
			if (mapped == nullptr)
			{
				return MakeError(ErrorCode::DeviceError, "the SH coefficients could not be mapped");
			}
			for (size_t index = 0; index < coefficients.size(); ++index)
			{
				coefficients[index] = glm::vec3(mapped[index * 4u], mapped[index * 4u + 1u], mapped[index * 4u + 2u]);
			}
			impl->unmapBuffer(buffer);
			return coefficients;
		}
	} // namespace

	Result<std::vector<uint8_t>> CookEnvironmentMapBlob(
		GraphicsDevice& device, ShaderLibrary& shaders, const RadianceImage& image, uint32_t radianceFaceSize, uint32_t prefilteredFaceSize)
	{
		nvrhi::IDevice* impl = device.GetDevice();
		if (impl == nullptr)
		{
			return MakeError(ErrorCode::InvalidState, "cooking an environment map needs a graphics device");
		}
		if (image.Width == 0u || image.Height == 0u || image.Rgb.empty())
		{
			return MakeError(ErrorCode::InvalidArgument, "the radiance image has no texels");
		}
		if (image.Rgb.size() != static_cast<size_t>(image.Width) * image.Height * 3u)
		{
			return MakeError(ErrorCode::InvalidArgument, "the radiance image holds {} floats and {} texels need {}", image.Rgb.size(),
				static_cast<size_t>(image.Width) * image.Height, static_cast<size_t>(image.Width) * image.Height * 3u);
		}
		// Section 4.4.3: "width = 2 x height (+-1 pixel)". One pixel of slack is
		// there for HDRIs whose height is off by one from a strict doubling, which
		// real files do have.
		const uint32_t doubled = image.Height * 2u;
		const bool equirectangular = image.Width == doubled || image.Width == doubled + 1u || image.Width + 1u == doubled;
		if (!equirectangular)
		{
			return MakeError(
				ErrorCode::ImportFailed, "Environment map must be equirectangular (2:1), got {}x{}", image.Width, image.Height);
		}

		const uint32_t radianceMips = IblGenerator::RadianceMipCount(radianceFaceSize);
		const uint32_t prefilteredMips = IblGenerator::PrefilteredMipCount(prefilteredFaceSize);
		if (radianceMips == 0u)
		{
			return MakeError(ErrorCode::InvalidArgument, "the radiance size {} has no mip chain (section 6.7.1)", radianceFaceSize);
		}
		if (prefilteredMips == 0u)
		{
			return MakeError(ErrorCode::InvalidArgument, "the prefiltered size {} has no mip chain (section 6.7.1)", prefilteredFaceSize);
		}

		const std::vector<float> texels = ToRgba(image);

		// Step 1: the source image. It is uploaded through the same command list
		// that records the dispatches, so one barrier chain covers all of it.
		nvrhi::TextureDesc sourceDescription;
		sourceDescription.setDebugName("EnvironmentMapSource");
		sourceDescription.setWidth(image.Width);
		sourceDescription.setHeight(image.Height);
		sourceDescription.setFormat(nvrhi::Format::RGBA32_FLOAT);
		nvrhi::TextureHandle source = impl->createTexture(sourceDescription);
		if (source == nullptr)
		{
			return MakeError(ErrorCode::OutOfMemory, "the equirectangular source could not be created");
		}

		IblGenerator generator(impl, &shaders);
		nvrhi::CommandListHandle commandList = impl->createCommandList();
		if (commandList == nullptr)
		{
			return MakeError(ErrorCode::DeviceError, "the generation command list could not be created");
		}
		commandList->open();
		// A fresh image starts in ResourceStates::Common, so this records a real
		// UNDEFINED-to-TRANSFER_DST barrier (see OrientationTests.cpp).
		commandList->beginTrackingTextureState(source, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::Common);
		commandList->writeTexture(source.Get(), 0, 0, texels.data(), static_cast<size_t>(image.Width) * 4u * sizeof(float));

		// Steps 2 to 5.
		Result<nvrhi::TextureHandle> radianceResult = generator.GenerateRadianceCube(*commandList, source, radianceFaceSize);
		if (radianceResult.IsError())
		{
			return MakeError(radianceResult.GetError().Code, "{}", radianceResult.GetError().Message);
		}
		const nvrhi::TextureHandle radianceCube = std::move(radianceResult).GetValue();

		Result<nvrhi::BufferHandle> shResult = generator.GenerateShCoefficients(*commandList, radianceCube);
		if (shResult.IsError())
		{
			return MakeError(shResult.GetError().Code, "{}", shResult.GetError().Message);
		}
		const nvrhi::BufferHandle coefficients = std::move(shResult).GetValue();

		Result<nvrhi::TextureHandle> prefilterResult = generator.GeneratePrefilteredCube(*commandList, radianceCube, prefilteredFaceSize);
		if (prefilterResult.IsError())
		{
			return MakeError(prefilterResult.GetError().Code, "{}", prefilterResult.GetError().Message);
		}
		const nvrhi::TextureHandle prefilteredCube = std::move(prefilterResult).GetValue();

		commandList->close();
		impl->executeCommandList(commandList);
		commandList = nullptr;

		// Section 6.7.2 step 6 waits here, and the wait is load bearing rather than
		// belt and braces: nvrhi's Vulkan mapBuffer waits for the command list that last
		// used a buffer but records a TODO that it cannot insert the host-read barrier,
		// so mapping the coefficients without this reads memory the dispatches may not
		// have made visible yet. The cube readbacks in the codec below stage through
		// textures and wait on their own.
		device.WaitIdle();

		// Step 6 for the SH buffer: it is CPU readable, so mapping it is the whole
		// readback. The two cubes are read back by the codec below, which is the one
		// place section 6.7.2 step 6's copy is implemented; reading them here as well
		// would put a 1024 cube through staging twice.
		const Result<std::array<glm::vec3, 9>> sh9 = ReadShCoefficients(impl, coefficients);
		if (sh9.IsError())
		{
			return MakeError(sh9.GetError().Code, "{}", sh9.GetError().Message);
		}

		// The asset is the codec's input and the blob is the asset's bytes, so the
		// loader's checks see exactly what an import produces and there is no second
		// implementation of the format to disagree with the first.
		auto environment = CreateRef<EnvironmentMap>();
		environment->SetSizes(radianceFaceSize, prefilteredFaceSize);
		environment->SetSH9(sh9.GetValue());
		environment->SetCubes(radianceCube.Get(), prefilteredCube.Get());
		Result<std::vector<uint8_t>> blob = AssetSerializer::Serialize(*environment, &device);
		if (blob.IsError())
		{
			return MakeError(blob.GetError().Code, "{}", blob.GetError().Message);
		}

		// The codec copied what it needed into `blob`, so everything above goes out of
		// scope and nvrhi frees the cubes, the buffer and the source. The order matters
		// and is the reverse of the declarations: `environment` holds the cubes by raw
		// pointer and owns nothing, so it is destroyed before the handles that point at
		// them, and nothing outside this function ever sees either.
		return blob;
	}
} // namespace Basalt
