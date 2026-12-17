#include "Basalt/Renderer/CubeReadback.h"

#include "Basalt/Math/CubeMap.h"
#include "Basalt/Math/Half.h"
#include "Basalt/Renderer/GraphicsDevice.h"

namespace Basalt
{
	namespace
	{
		// Four binary16 channels per texel: the EENV stores RGBA16_FLOAT
		// (04-AssetSystem.md section 4.6.2), alpha included even though nothing in
		// the engine samples it, because the blob format is fixed and a format that
		// dropped alpha would not be a cube.
		constexpr size_t HalfTexelBytes = 8;

		// One source texel to one destination texel. The source is either already
		// binary16, in which case the four uint16s are copied, or float32, in which
		// case each channel is rounded (Math/Half.h).
		void ConvertTexels(const uint8_t* sourceRow, uint8_t* destinationRow, uint32_t texels, bool sourceIsHalf)
		{
			if (sourceIsHalf)
			{
				std::memcpy(destinationRow, sourceRow, static_cast<size_t>(texels) * HalfTexelBytes);
				return;
			}
			const float* floats = reinterpret_cast<const float*>(sourceRow);
			uint16_t* halves = reinterpret_cast<uint16_t*>(destinationRow);
			for (uint32_t texel = 0; texel < texels; ++texel)
			{
				const float* src = floats + static_cast<size_t>(texel) * 4u;
				uint16_t* dst = halves + static_cast<size_t>(texel) * 4u;
				for (uint32_t channel = 0; channel < 4u; ++channel)
				{
					dst[channel] = Math::FloatToHalf(src[channel]);
				}
			}
		}
	} // namespace

	Result<std::vector<uint8_t>> ReadCubeRgba16(GraphicsDevice* device, nvrhi::ITexture* cube, uint32_t mipCount)
	{
		if (device == nullptr)
		{
			return MakeError(ErrorCode::InvalidArgument, "reading a cube back needs a graphics device");
		}
		if (cube == nullptr)
		{
			return MakeError(ErrorCode::InvalidArgument, "there is no cube to read back");
		}

		nvrhi::IDevice* impl = device->GetDevice();
		if (impl == nullptr)
		{
			return MakeError(ErrorCode::InvalidArgument, "the graphics device has no backend");
		}

		const nvrhi::TextureDesc& description = cube->getDesc();
		if (description.dimension != nvrhi::TextureDimension::TextureCube || description.arraySize != Math::CubeFaceCount)
		{
			return MakeError(
				ErrorCode::InvalidArgument, "a cube readback wants a cube of six faces, got {} layer(s)", description.arraySize);
		}
		if (mipCount == 0u || mipCount > description.mipLevels)
		{
			return MakeError(
				ErrorCode::InvalidArgument, "the cube has {} mip level(s) and {} were asked for", description.mipLevels, mipCount);
		}
		const bool sourceIsHalf = description.format == nvrhi::Format::RGBA16_FLOAT;
		if (!sourceIsHalf && description.format != nvrhi::Format::RGBA32_FLOAT)
		{
			return MakeError(ErrorCode::InvalidArgument, "a cube readback wants RGBA16_FLOAT or RGBA32_FLOAT, got format {}",
				static_cast<uint32_t>(description.format));
		}

		const uint32_t faceSize = description.width;
		if (faceSize != description.height || (faceSize >> (mipCount - 1u)) < 1u)
		{
			return MakeError(ErrorCode::InvalidArgument, "the cube's mip chain does not close at 1x1");
		}

		// The whole chain in the blob's layout, computed before anything is copied so
		// that a short allocation cannot leave a half-filled buffer behind.
		size_t totalBytes = 0;
		for (uint32_t mip = 0; mip < mipCount; ++mip)
		{
			const size_t side = static_cast<size_t>(faceSize >> mip);
			totalBytes += Math::CubeFaceCount * side * side * HalfTexelBytes;
		}
		std::vector<uint8_t> result(totalBytes, 0);

		// The offset of one (mip, face) block, mip-major because that is the order
		// section 4.6.2 lists the radiance data in.
		const auto blockOffset = [faceSize](uint32_t mip, size_t face) -> size_t
		{
			size_t offset = 0;
			for (uint32_t earlier = 0; earlier < mip; ++earlier)
			{
				const size_t side = static_cast<size_t>(faceSize >> earlier);
				offset += Math::CubeFaceCount * side * side * HalfTexelBytes;
			}
			return offset + face * static_cast<size_t>(faceSize >> mip) * static_cast<size_t>(faceSize >> mip) * HalfTexelBytes;
		};

		// One staging buffer per face, so the peak is a single face's mip chain.
		// The buffer is indexed by mip only: its arraySize is 1 and the face is
		// selected on the source side of the copy, which writes into a plain buffer
		// anyway.
		for (size_t face = 0; face < Math::CubeFaceCount; ++face)
		{
			nvrhi::TextureDesc stagingDescription;
			stagingDescription.width = faceSize;
			stagingDescription.height = faceSize;
			stagingDescription.format = description.format;
			stagingDescription.mipLevels = mipCount;
			stagingDescription.arraySize = 1u;
			stagingDescription.debugName = "CubeReadback/Staging";
			nvrhi::StagingTextureHandle staging = impl->createStagingTexture(stagingDescription, nvrhi::CpuAccessMode::Read);
			if (staging == nullptr)
			{
				return MakeError(ErrorCode::OutOfMemory, "out of memory while reading a cube back");
			}

			nvrhi::CommandListHandle list = impl->createCommandList();
			list->open();
			// nvrhi tracks resource state per command list and a fresh list knows nothing,
			// so the state has to be declared before anything can copy from the cube.
			// ResourceStates::Common is the state for "unknown", which is all this function
			// can honestly claim: the caller may pass a cube an IBL pass just made, one the
			// EENV codec just uploaded, or one a shader sampled in an earlier command list.
			// It is what IblGenerator declares for its own resources, and what
			// IblTests.cpp's ReadBackCubeFace declares for this same copy. Declaring
			// ShaderResource instead -- the state the engine's IBL passes do leave the cubes
			// in -- makes the validation layer report VUID-vkCmdDraw-None-09600 against the
			// descriptor the SH projection wrote, on a list that records no draws at all.
			list->beginTrackingTextureState(
				cube, nvrhi::TextureSubresourceSet(0, mipCount, 0, Math::CubeFaceCount), nvrhi::ResourceStates::Common);
			for (uint32_t mip = 0; mip < mipCount; ++mip)
			{
				nvrhi::TextureSlice source;
				source.mipLevel = mip;
				source.arraySlice = static_cast<uint32_t>(face);
				nvrhi::TextureSlice destination;
				destination.mipLevel = mip;
				list->copyTexture(staging.Get(), destination, cube, source);
			}
			list->close();
			impl->executeCommandList(list);

			// Section 6.7.2 step 6: the wait is allowed here because an import is
			// not a per-frame operation. Ordering the copies after this call would
			// not be enough -- nvrhi only waits on the command list a resource was
			// last used by, and these were submitted by a previous list.
			device->WaitIdle();

			for (uint32_t mip = 0; mip < mipCount; ++mip)
			{
				const uint32_t side = faceSize >> mip;
				nvrhi::TextureSlice slice;
				slice.mipLevel = mip;
				size_t rowPitch = 0;
				void* mapped = impl->mapStagingTexture(staging.Get(), slice, nvrhi::CpuAccessMode::Read, &rowPitch);
				if (mapped == nullptr)
				{
					return MakeError(ErrorCode::DeviceError, "a cube readback could not be mapped");
				}
				const uint8_t* sourceRows = static_cast<const uint8_t*>(mapped);
				uint8_t* destination = result.data() + blockOffset(mip, face);
				for (uint32_t row = 0; row < side; ++row)
				{
					ConvertTexels(sourceRows + static_cast<size_t>(row) * rowPitch,
						destination + static_cast<size_t>(row) * static_cast<size_t>(side) * HalfTexelBytes, side, sourceIsHalf);
				}
				impl->unmapStagingTexture(staging.Get());
			}
		}

		// The copies left the cube in the transfer-source layout, and the cubes this
		// reads are shader resources -- that is the state assumed above and the one
		// the engine's IBL passes leave them in. Put it back: a cube left in
		// TRANSFER_SRC_OPTIMAL that the skybox then samples is a validation error, and
		// an import is exactly the moment a later frame would do that.
		{
			nvrhi::CommandListHandle restore = impl->createCommandList();
			restore->open();
			// A command list starts with no idea what state anything is in, and
			// setTextureState verifies the prior state before it barriers, so the copy
			// source layout the copies left behind has to be declared first. Declaring
			// anything else would barrier from a layout the image is not in.
			restore->beginTrackingTextureState(
				cube, nvrhi::TextureSubresourceSet(0, mipCount, 0, Math::CubeFaceCount), nvrhi::ResourceStates::CopySource);
			restore->setTextureState(
				cube, nvrhi::TextureSubresourceSet(0, mipCount, 0, Math::CubeFaceCount), nvrhi::ResourceStates::ShaderResource);
			restore->close();
			impl->executeCommandList(restore);
		}

		return result;
	}
} // namespace Basalt
