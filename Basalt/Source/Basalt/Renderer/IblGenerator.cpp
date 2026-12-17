#include "Basalt/Renderer/IblGenerator.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/ShaderInterop.h"
#include "Basalt/Renderer/ShaderLibrary.h"

#include <nvrhi/nvrhi.h>

#include <cmath>
#include <format>
#include <vector>

namespace Basalt
{
	namespace
	{
		// The intermediate of 06-Renderer.md section 6.7.2 step 2: six layers,
		// one per cube face, in the face order of
		// 04-AssetSystem.md section 4.6.2.
		constexpr uint32_t CubeFaceCount = 6;
		// EquirectToCubeCS and CubeDownsampleCS both run 8 x 8 x 1.
		constexpr uint32_t ThreadGroupSize = 8;
		// One mip's worth of IblConstants. Section 6.7.3 fixes the buffer at
		// 32 bytes; maxVersions 16 matches the per-frame buffers of section
		// 6.4.7 so the two behave the same under nvrhi's state tracking.
		constexpr uint32_t ConstantBufferVersions = 16;

		// True for 8, 16, 32, ... Section 6.7.1's mip counts are log2 of the
		// face size, so anything else has no well-defined chain.
		bool IsPowerOfTwoAtLeast(uint32_t value, uint32_t minimum)
		{
			return value >= minimum && (value & (value - 1u)) == 0u;
		}

		// The mip count of a chain that starts at `faceSize` and halves until 1.
		uint32_t MipCountFrom(uint32_t faceSize)
		{
			uint32_t count = 0;
			for (uint32_t size = faceSize; size >= 1u; size >>= 1u)
			{
				++count;
			}
			return count;
		}
	} // namespace

	uint32_t IblGenerator::RadianceMipCount(uint32_t faceSize) noexcept
	{
		return IsPowerOfTwoAtLeast(faceSize, ThreadGroupSize) ? MipCountFrom(faceSize) : 0u;
	}

	struct IblGenerator::Impl
	{
		nvrhi::IDevice* Device = nullptr;
		ShaderLibrary* Shaders = nullptr;
		// Linear, wrap U, clamp V: u is an angle and v stops at the poles.
		nvrhi::SamplerHandle EquirectSampler;
		nvrhi::SamplerHandle PointSampler;
		// The binding layout both pipelines share, because both shaders bind the
		// same four descriptors in the same shape (section 6.7.2 step 3).
		//
		// Vulkan needs the layout to declare them even though nothing here binds a
		// descriptor set the pipeline was not created with: without a layout, the
		// set layout describes none of Equirect, LinearWrapUClampV, Faces or
		// IblConstantsBuffer, and vkCreateComputePipelines fails the VUID that
		// names each one (VUID-VkComputePipelineCreateInfo-layout-07988).
		nvrhi::BindingLayoutHandle Layout;
		nvrhi::ComputePipelineHandle ToCube;
		nvrhi::ComputePipelineHandle Downsample;
		// The mip chain of the last generation. The intermediate arrays are
		// referenced by the command list the caller records here and executes only
		// afterwards, and nvrhi frees a texture's memory the moment its last handle
		// dies (vulkan-allocator.cpp freeMemory), so releasing them here would free
		// memory the queued copies still read. They therefore live until the next
		// generation, which is the first point the caller has certainly finished
		// with them.
		std::vector<nvrhi::TextureHandle> Faces;
	};

	IblGenerator::IblGenerator(nvrhi::IDevice* device, ShaderLibrary* shaders) : m_Impl(std::make_unique<Impl>())
	{
		m_Impl->Device = device;
		m_Impl->Shaders = shaders;
		if (device == nullptr || shaders == nullptr)
		{
			// GenerateRadianceCube reports it; there is nothing to build here.
			return;
		}

		// Linear, wrap U, clamp V, mip 0 only: u is an angle, v stops at the poles
		// and EquirectToCubeCS samples the source at level 0 (section 6.7.2 step 2).
		nvrhi::SamplerDesc linearDescription;
		linearDescription.setAllFilters(true);
		linearDescription.setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);
		linearDescription.addressU = nvrhi::SamplerAddressMode::Wrap;
		m_Impl->EquirectSampler = device->createSampler(linearDescription);

		// Point, clamp: CubeDownsampleCS reads the four children of a texel at exact
		// centres through SampleLevel (DXC has no Load overload for an arrayed
		// texture), which is a point fetch.
		nvrhi::SamplerDesc pointDescription;
		pointDescription.setAllFilters(false);
		pointDescription.setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);
		m_Impl->PointSampler = device->createSampler(pointDescription);

		// Both pipelines are created once and reused: an import is not a
		// per-frame cost, and a null handle here is what makes
		// GenerateRadianceCube fail rather than skip.
		{
			const auto makeItem = [](uint32_t slot, nvrhi::ResourceType type)
			{
				nvrhi::BindingLayoutItem item;
				item.slot = slot;
				item.type = type;
				item.size = 1;
				return item;
			};
			nvrhi::BindingLayoutDesc layoutDescription;
			layoutDescription.setVisibility(nvrhi::ShaderType::Compute);
			layoutDescription.setRegisterSpaceAndDescriptorSet(0);
			layoutDescription.addItem(makeItem(0, nvrhi::ResourceType::VolatileConstantBuffer)); // b0
			layoutDescription.addItem(makeItem(0, nvrhi::ResourceType::Texture_SRV));            // t0
			layoutDescription.addItem(makeItem(0, nvrhi::ResourceType::Sampler));                // s0
			layoutDescription.addItem(makeItem(0, nvrhi::ResourceType::Texture_UAV));            // u0
			m_Impl->Layout = device->createBindingLayout(layoutDescription);
		}
		if (nvrhi::ShaderHandle shader = shaders->Get("IBL/EquirectToCube", "EquirectToCubeCS", nvrhi::ShaderType::Compute))
		{
			nvrhi::ComputePipelineDesc description;
			description.CS = shader.Get();
			description.addBindingLayout(m_Impl->Layout.Get());
			m_Impl->ToCube = device->createComputePipeline(description);
		}
		if (nvrhi::ShaderHandle shader = shaders->Get("IBL/CubeDownsample", "CubeDownsampleCS", nvrhi::ShaderType::Compute))
		{
			nvrhi::ComputePipelineDesc description;
			description.CS = shader.Get();
			description.addBindingLayout(m_Impl->Layout.Get());
			m_Impl->Downsample = device->createComputePipeline(description);
		}
	}

	IblGenerator::~IblGenerator() = default;

	Result<nvrhi::TextureHandle> IblGenerator::GenerateRadianceCube(
		nvrhi::ICommandList& list, nvrhi::TextureHandle equirect, uint32_t faceSize)
	{
		nvrhi::IDevice* device = m_Impl->Device;
		if (device == nullptr || m_Impl->Shaders == nullptr || equirect == nullptr)
		{
			return MakeError(ErrorCode::InvalidState, "the IBL generator has no device, no shaders or no source image");
		}
		if (m_Impl->ToCube == nullptr || m_Impl->Downsample == nullptr || m_Impl->EquirectSampler == nullptr ||
			m_Impl->PointSampler == nullptr)
		{
			return MakeError(ErrorCode::ImportFailed, "IBL shaders not found");
		}
		const uint32_t mipCount = RadianceMipCount(faceSize);
		if (mipCount == 0u)
		{
			return MakeError(
				ErrorCode::InvalidArgument, "the radiance face size {} is not a power of two of at least {}", faceSize, ThreadGroupSize);
		}

		// Step 2's destination. A cube image, so that every consumer of section
		// 6.7 -- the skybox, the prefilter and the SH projection -- samples it
		// with the hardware's own face layout.
		nvrhi::TextureDesc cubeDescription;
		cubeDescription.width = faceSize;
		cubeDescription.height = faceSize;
		// RGBA32_FLOAT, not the RGBA16_FLOAT of section 6.7.2 step 2: the compute
		// shader writes it through a typed UAV, and `RWTexture2D<float4>` declares
		// R32G32B32A32_SFLOAT in the SPIR-V, which Vulkan requires the image view
		// to match (section 6.3.9). The copies into it share the format, so the
		// intermediate has to be the same.
		cubeDescription.format = nvrhi::Format::RGBA32_FLOAT;
		cubeDescription.dimension = nvrhi::TextureDimension::TextureCube;
		cubeDescription.arraySize = CubeFaceCount;
		cubeDescription.mipLevels = mipCount;
		cubeDescription.isShaderResource = true;
		cubeDescription.debugName = "IblGenerator/RadianceCube";
		nvrhi::TextureHandle cube = device->createTexture(cubeDescription);
		if (cube == nullptr)
		{
			return MakeError(ErrorCode::OutOfMemory, "out of GPU memory while building the radiance cube");
		}
		// The copies into it are state-tracked transitions, so every subresource
		// the copies touch has to be tracked before they are recorded, and the
		// default subresource set is one mip of one layer.
		list.beginTrackingTextureState(
			cube.Get(), nvrhi::TextureSubresourceSet(0, mipCount, 0, CubeFaceCount), nvrhi::ResourceStates::Common);

		// One six-layer array per mip: nvrhi has no texture view API, so a bound
		// texture addresses its own mip 0 and a multi-mip array could not be
		// written mip by mip. The previous generation's chain goes now, not earlier.
		m_Impl->Faces.clear();
		std::vector<nvrhi::TextureHandle>& faces = m_Impl->Faces;
		faces.reserve(mipCount);
		for (uint32_t mip = 0; mip < mipCount; ++mip)
		{
			const uint32_t size = faceSize >> mip;
			nvrhi::TextureDesc description;
			description.width = size;
			description.height = size;
			// The format the typed UAV of section 6.7.2 step 2 declares.
			description.format = nvrhi::Format::RGBA32_FLOAT;
			description.dimension = nvrhi::TextureDimension::Texture2DArray;
			description.arraySize = CubeFaceCount;
			description.mipLevels = 1;
			description.isShaderResource = true;
			description.isUAV = true;
			description.debugName = std::format("IblGenerator/RadianceFaces{}", mip);
			nvrhi::TextureHandle texture = device->createTexture(description);
			if (texture == nullptr)
			{
				return MakeError(ErrorCode::OutOfMemory, "out of GPU memory while building the radiance faces");
			}
			// A fresh image has no state nvrhi knows, so the dispatch that writes it
			// needs the transition recorded here (06-Renderer.md section 6.2.3).
			list.beginTrackingTextureState(
				texture.Get(), nvrhi::TextureSubresourceSet(0, 1, 0, CubeFaceCount), nvrhi::ResourceStates::Common);
			faces.push_back(texture);
		}

		// Step 2: the equirectangular source into face mip 0.
		{
			IblConstants constants{};
			constants.FaceSize = faceSize;
			constants.SourceWidth = equirect->getDesc().width;
			constants.SourceHeight = equirect->getDesc().height;

			nvrhi::BufferDesc constantsDescription;
			constantsDescription.byteSize = sizeof(IblConstants);
			constantsDescription.isConstantBuffer = true;
			constantsDescription.isVolatile = true;
			constantsDescription.maxVersions = ConstantBufferVersions;
			constantsDescription.initialState = nvrhi::ResourceStates::Common;
			constantsDescription.debugName = "IblGenerator/EquirectToCubeConstants";
			nvrhi::BufferHandle constantBuffer = device->createBuffer(constantsDescription);
			if (constantBuffer == nullptr)
			{
				return MakeError(ErrorCode::OutOfMemory, "out of GPU memory while building the equirect constants");
			}
			// A volatile buffer may not be bound before the list that binds it has
			// written it, so the write comes first (section 6.4.7).
			list.writeBuffer(constantBuffer.Get(), &constants, sizeof(IblConstants));

			nvrhi::BindingSetDesc bindings;
			bindings.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, constantBuffer.Get()));
			bindings.addItem(nvrhi::BindingSetItem::Texture_SRV(0, equirect.Get()));
			bindings.addItem(nvrhi::BindingSetItem::Sampler(0, m_Impl->EquirectSampler.Get()));
			bindings.addItem(nvrhi::BindingSetItem::Texture_UAV(0, faces[0].Get()));
			const nvrhi::BindingSetHandle bindingSet = device->createBindingSet(bindings, m_Impl->Layout.Get());

			nvrhi::ComputeState state;
			state.setPipeline(m_Impl->ToCube.Get());
			state.addBindingSet(bindingSet.Get());
			list.setComputeState(state);
			list.dispatch(
				(faceSize + ThreadGroupSize - 1u) / ThreadGroupSize, (faceSize + ThreadGroupSize - 1u) / ThreadGroupSize, CubeFaceCount);
		}

		// Step 3: the rest of the chain, one dispatch per mip.
		for (uint32_t mip = 1; mip < mipCount; ++mip)
		{
			const uint32_t size = faceSize >> mip;

			IblConstants constants{};
			constants.FaceSize = size;
			constants.MipLevel = mip;

			nvrhi::BufferDesc constantsDescription;
			constantsDescription.byteSize = sizeof(IblConstants);
			constantsDescription.isConstantBuffer = true;
			constantsDescription.isVolatile = true;
			constantsDescription.maxVersions = ConstantBufferVersions;
			constantsDescription.initialState = nvrhi::ResourceStates::Common;
			constantsDescription.debugName = std::format("IblGenerator/CubeDownsampleConstants{}", mip);
			nvrhi::BufferHandle constantBuffer = device->createBuffer(constantsDescription);
			if (constantBuffer == nullptr)
			{
				return MakeError(ErrorCode::OutOfMemory, "out of GPU memory while building the downsample constants");
			}
			list.writeBuffer(constantBuffer.Get(), &constants, sizeof(IblConstants));

			nvrhi::BindingSetDesc bindings;
			bindings.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, constantBuffer.Get()));
			bindings.addItem(nvrhi::BindingSetItem::Texture_SRV(0, faces[mip - 1].Get()));
			bindings.addItem(nvrhi::BindingSetItem::Sampler(0, m_Impl->PointSampler.Get()));
			bindings.addItem(nvrhi::BindingSetItem::Texture_UAV(0, faces[mip].Get()));
			const nvrhi::BindingSetHandle bindingSet = device->createBindingSet(bindings, m_Impl->Layout.Get());

			nvrhi::ComputeState state;
			state.setPipeline(m_Impl->Downsample.Get());
			state.addBindingSet(bindingSet.Get());
			list.setComputeState(state);
			list.dispatch((size + ThreadGroupSize - 1u) / ThreadGroupSize, (size + ThreadGroupSize - 1u) / ThreadGroupSize, CubeFaceCount);
		}

		// The copies the two dispatches could not do themselves: layer f of every
		// mip into face f of the cube. A cube image is a 2D image with six layers
		// as far as vkCmdCopyImage is concerned, so this is an ordinary copy.
		for (uint32_t mip = 0; mip < mipCount; ++mip)
		{
			for (uint32_t face = 0; face < CubeFaceCount; ++face)
			{
				nvrhi::TextureSlice destination;
				destination.mipLevel = mip;
				destination.arraySlice = face;
				nvrhi::TextureSlice source;
				source.mipLevel = 0;
				source.arraySlice = face;
				list.copyTexture(cube.Get(), destination, faces[mip].Get(), source);
			}
		}

		return cube;
	}
} // namespace Basalt
