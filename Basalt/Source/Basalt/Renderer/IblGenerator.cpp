#include "Basalt/Renderer/IblGenerator.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Math/CubeMap.h"
#include "Basalt/Renderer/ShaderInterop.h"
#include "Basalt/Renderer/ShaderLibrary.h"

#include <nvrhi/nvrhi.h>

#include <cmath>
#include <format>
#include <initializer_list>
#include <vector>

namespace Basalt
{
	namespace
	{
		// The intermediate of 06-Renderer.md section 6.7.2 step 2: six layers, one
		// per cube face, in the face order of 04-AssetSystem.md section 4.6.2. The one
		// definition of how many faces a cube has is Math/CubeMap.h -- the EENV readback
		// addresses the same layers through it, and two literals for one fact is how the
		// prefiltered mip count below drifted from every consumer of it.
		constexpr uint32_t CubeFaceCount = Math::CubeFaceCount;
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

		// The smallest prefiltered cube with a mip to prefilter, log2(16) - 2 = 2 of
		// them (06-Renderer.md section 6.7.1: PrefilteredMipCount = log2(P) - 2).
		constexpr uint32_t PrefilterMinimumFaceSize = 16;
		// Section 6.7.5: 512 importance samples per texel.
		constexpr uint32_t PrefilterSampleCount = 512;

		// Section 6.7.1's derived quantities, the ones the SH projection needs, and
		// the shape of section 6.7.4's two dispatches. The same numbers are in
		// Basalt/Shaders/IBL/ShProject.hlsl, which is what the dispatch has to match.
		constexpr uint32_t ShSourceFaceSize = 64;
		// An 8 x 8 thread group integrates one 8 x 8 block of texels, so 64 x 64
		// groups per face.
		constexpr uint32_t ShGroupsPerFace = 64;
		constexpr uint32_t ShGroupCount = 6u * ShGroupsPerFace;
		constexpr uint32_t ShAccumulators = 10;
		constexpr uint32_t ShCoefficientCount = 9;

		// log2(faceSize / 64): the radiance mip whose faces are 64 x 64. 0 when the
		// face size is 64.
		uint32_t ShSourceMip(uint32_t faceSize)
		{
			uint32_t mip = 0;
			for (uint32_t size = faceSize; size > ShSourceFaceSize; size >>= 1u)
			{
				++mip;
			}
			return mip;
		}

		nvrhi::BindingLayoutItem MakeLayoutItem(uint32_t slot, nvrhi::ResourceType type)
		{
			nvrhi::BindingLayoutItem item{};
			item.slot = slot;
			item.type = type;
			item.size = 1;
			return item;
		}

		// A layout declaring exactly `items`, one per pair of shaders that bind the
		// same descriptors. ShaderMake numbers the registers of a descriptor set by
		// letter, so a Texture_SRV and a StructuredBuffer_SRV at t0 are the same
		// binding and only one type can be declared there: no single layout can
		// serve both an image pass and a buffer pass.
		nvrhi::BindingLayoutHandle MakeLayout(nvrhi::IDevice* device, std::initializer_list<nvrhi::BindingLayoutItem> items)
		{
			nvrhi::BindingLayoutDesc description;
			description.setVisibility(nvrhi::ShaderType::Compute);
			description.setRegisterSpaceAndDescriptorSet(0);
			for (const nvrhi::BindingLayoutItem& item : items)
			{
				description.addItem(item);
			}
			return device->createBindingLayout(description);
		}
	} // namespace

	uint32_t IblGenerator::RadianceMipCount(uint32_t faceSize) noexcept
	{
		return IsPowerOfTwoAtLeast(faceSize, ThreadGroupSize) ? MipCountFrom(faceSize) : 0u;
	}

	uint32_t IblGenerator::PrefilteredMipCount(uint32_t faceSize) noexcept
	{
		if (!IsPowerOfTwoAtLeast(faceSize, PrefilterMinimumFaceSize))
		{
			return 0u;
		}
		// Section 6.7.1: log2(P) - 2, so the smallest mip of a 256 cube is mip 5 at
		// 8 x 8 and a 256 cube has 6 of them. MipCountFrom counts from the face size
		// down to 1x1, which is log2 + 1, so the chain gives up three of them here:
		// the copy that fills mip 0, the sharpest lobe, and the 1x1 a full chain would
		// reach. EnvironmentMap::GetPrefilteredMipCount states the same number and
		// SceneRenderer indexes the cube by it, so the two have to agree -- which they
		// did not while this subtracted two instead of three, leaving the generator one
		// mip longer than every consumer believed (the EENV blob of
		// 04-AssetSystem.md section 4.6.2 is what made it visible).
		return MipCountFrom(faceSize) - 3u;
	}

	uint32_t IblGenerator::PrefilterBaseMip(uint32_t radianceFaceSize, uint32_t prefilteredFaceSize) noexcept
	{
		uint32_t mip = 0;
		for (uint32_t size = radianceFaceSize; size > prefilteredFaceSize; size >>= 1u)
		{
			++mip;
		}
		return mip;
	}

	struct IblGenerator::Impl
	{
		nvrhi::IDevice* Device = nullptr;
		ShaderLibrary* Shaders = nullptr;
		// Linear, wrap U, clamp V: u is an angle and v stops at the poles.
		nvrhi::SamplerHandle EquirectSampler;
		nvrhi::SamplerHandle PointSampler;
		nvrhi::SamplerHandle LinearClampSampler;
		// One layout per pair of shaders that bind the same descriptors (section
		// 6.7.2 step 3 and 6.7.4). Vulkan needs a layout to declare them: without
		// one, the set layout describes none of Equirect, LinearWrapUClampV, Faces
		// or IblConstantsBuffer and vkCreateComputePipelines fails the VUID that
		// names each one (VUID-VkComputePipelineCreateInfo-layout-07988).
		nvrhi::BindingLayoutHandle ImageLayout;
		nvrhi::BindingLayoutHandle ShProjectLayout;
		nvrhi::BindingLayoutHandle ShReduceLayout;
		nvrhi::ComputePipelineHandle ToCube;
		nvrhi::ComputePipelineHandle Downsample;
		nvrhi::ComputePipelineHandle ShProject;
		nvrhi::ComputePipelineHandle ShReduce;
		nvrhi::ComputePipelineHandle Prefilter;
		// The mip chain of the last generation. The intermediate arrays are
		// referenced by the command list the caller records here and executes only
		// afterwards, and nvrhi frees a texture's memory the moment its last handle
		// dies (vulkan-allocator.cpp freeMemory), so releasing them here would free
		// memory the queued copies still read. They therefore live until the next
		// generation, which is the first point the caller has certainly finished
		// with them.
		std::vector<nvrhi::TextureHandle> Faces;
		// Section 6.7.4's PartialSums of the last projection, for the same reason:
		// ShReduceCS reads it from a command list the caller has not executed yet.
		nvrhi::BufferHandle PartialSums;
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

		m_Impl->ImageLayout = MakeLayout(device,
			{
				MakeLayoutItem(0, nvrhi::ResourceType::VolatileConstantBuffer), // b0
				MakeLayoutItem(0, nvrhi::ResourceType::Texture_SRV),            // t0
				MakeLayoutItem(0, nvrhi::ResourceType::Sampler),                // s0
				MakeLayoutItem(0, nvrhi::ResourceType::Texture_UAV),            // u0
			});
		m_Impl->ShProjectLayout = MakeLayout(device,
			{
				MakeLayoutItem(0, nvrhi::ResourceType::VolatileConstantBuffer), // b0
				MakeLayoutItem(0, nvrhi::ResourceType::Texture_SRV),            // t0 Radiance
				MakeLayoutItem(0, nvrhi::ResourceType::Sampler),                // s0
				MakeLayoutItem(0, nvrhi::ResourceType::StructuredBuffer_UAV),   // u0 PartialSums
			});
		m_Impl->ShReduceLayout = MakeLayout(device,
			{
				MakeLayoutItem(0, nvrhi::ResourceType::StructuredBuffer_SRV), // t0 PartialSums
				MakeLayoutItem(0, nvrhi::ResourceType::StructuredBuffer_UAV), // u0 ShResult
			});

		// All four pipelines are created once and reused: an import is not a
		// per-frame cost, and a null handle here is what makes GenerateRadianceCube
		// and GenerateShCoefficients fail rather than skip.
		const auto makeComputePipeline = [device, this](const char* file, const char* entry, nvrhi::BindingLayoutHandle layout)
		{
			const nvrhi::ShaderHandle shader = m_Impl->Shaders->Get(file, entry, nvrhi::ShaderType::Compute);
			if (!shader)
			{
				return nvrhi::ComputePipelineHandle{};
			}
			nvrhi::ComputePipelineDesc description;
			description.CS = shader.Get();
			description.addBindingLayout(layout.Get());
			return device->createComputePipeline(description);
		};
		m_Impl->ToCube = makeComputePipeline("IBL/EquirectToCube", "EquirectToCubeCS", m_Impl->ImageLayout);
		m_Impl->Downsample = makeComputePipeline("IBL/CubeDownsample", "CubeDownsampleCS", m_Impl->ImageLayout);
		m_Impl->ShProject = makeComputePipeline("IBL/ShProject", "ShProjectCS", m_Impl->ShProjectLayout);
		m_Impl->ShReduce = makeComputePipeline("IBL/ShProject", "ShReduceCS", m_Impl->ShReduceLayout);
		m_Impl->Prefilter = makeComputePipeline("IBL/PrefilterSpecular", "PrefilterSpecularCS", m_Impl->ImageLayout);
		// The LinearClamp sampler ShProjectCS samples the radiance cube with: a cube
		// texel at its own centre is an exact texel, and a cube image has no edge for
		// a direction to wrap across.
		nvrhi::SamplerDesc clampDescription;
		clampDescription.setAllFilters(true);
		clampDescription.setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);
		m_Impl->LinearClampSampler = device->createSampler(clampDescription);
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
		// written mip by mip. The previous radiance chain goes now, not earlier; the
		// prefiltered chain of the last prefilter stays until then, which costs a few
		// megabytes and keeps alive the arrays a command list may still refer to.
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
			const nvrhi::BindingSetHandle bindingSet = device->createBindingSet(bindings, m_Impl->ImageLayout.Get());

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
			const nvrhi::BindingSetHandle bindingSet = device->createBindingSet(bindings, m_Impl->ImageLayout.Get());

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

		// The copies leave the cube in the copy-destination state, and every consumer
		// of section 6.7 samples it: the skybox, the prefilter and the SH projection.
		// Transitioning it here, exactly as BrdfLutGenerator does for its table, is
		// what lets a later command list bind the cube without declaring a prior
		// state -- and what stops the driver from sampling an image still in
		// VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL.
		list.setTextureState(
			cube.Get(), nvrhi::TextureSubresourceSet(0, mipCount, 0, CubeFaceCount), nvrhi::ResourceStates::ShaderResource);

		return cube;
	}

	Result<nvrhi::BufferHandle> IblGenerator::GenerateShCoefficients(nvrhi::ICommandList& list, nvrhi::TextureHandle radianceCube)
	{
		nvrhi::IDevice* device = m_Impl->Device;
		if (device == nullptr || m_Impl->Shaders == nullptr || radianceCube == nullptr)
		{
			return MakeError(ErrorCode::InvalidState, "the IBL generator has no device, no shaders or no radiance cube");
		}
		if (m_Impl->ShProject == nullptr || m_Impl->ShReduce == nullptr || m_Impl->LinearClampSampler == nullptr)
		{
			return MakeError(ErrorCode::ImportFailed, "IBL shaders not found");
		}
		const uint32_t faceSize = radianceCube->getDesc().width;
		if (!IsPowerOfTwoAtLeast(faceSize, ShSourceFaceSize))
		{
			return MakeError(ErrorCode::InvalidArgument,
				"the radiance cube is {} texels per face; the SH source of section 6.7.1 needs at least {}", faceSize, ShSourceFaceSize);
		}

		// Section 6.7.4's PartialSums: 8 x 8 thread groups per face over six faces,
		// 10 float4 each. ShProjectCS writes them and ShReduceCS reads them, and the
		// caller executes the list only after this returns, so the buffer has to
		// outlive this call exactly like the intermediate faces do.
		m_Impl->PartialSums = nullptr;
		nvrhi::BufferDesc partialSumsDescription;
		partialSumsDescription.byteSize = static_cast<uint64_t>(ShGroupCount) * ShAccumulators * 4u * sizeof(float);
		partialSumsDescription.structStride = 4u * sizeof(float);
		partialSumsDescription.canHaveTypedViews = true;
		partialSumsDescription.canHaveUAVs = true;
		partialSumsDescription.initialState = nvrhi::ResourceStates::UnorderedAccess;
		partialSumsDescription.keepInitialState = true;
		partialSumsDescription.debugName = "IblGenerator/ShPartialSums";
		nvrhi::BufferHandle partialSums = device->createBuffer(partialSumsDescription);
		if (partialSums == nullptr)
		{
			return MakeError(ErrorCode::OutOfMemory, "out of GPU memory while building the SH partial sums");
		}
		m_Impl->PartialSums = partialSums;

		// The 9 coefficients. CPU readable, so mapping it is the readback of
		// section 6.7.2 step 6 for this result: nvrhi waits for the caller's command
		// list and inserts the host-read barrier itself, and 144 bytes are not worth
		// a staging copy.
		nvrhi::BufferDesc resultDescription;
		resultDescription.byteSize = static_cast<uint64_t>(ShCoefficientCount) * 4u * sizeof(float);
		resultDescription.structStride = 4u * sizeof(float);
		resultDescription.canHaveTypedViews = true;
		resultDescription.canHaveUAVs = true;
		resultDescription.cpuAccess = nvrhi::CpuAccessMode::Read;
		resultDescription.initialState = nvrhi::ResourceStates::UnorderedAccess;
		resultDescription.keepInitialState = true;
		resultDescription.debugName = "IblGenerator/ShResult";
		nvrhi::BufferHandle result = device->createBuffer(resultDescription);
		if (result == nullptr)
		{
			return MakeError(ErrorCode::OutOfMemory, "out of GPU memory while building the SH result");
		}

		// ShProjectCS: 8 x 8 thread groups per face, one group per 8 x 8 texels.
		{
			IblConstants constants{};
			constants.FaceSize = ShSourceFaceSize;
			constants.MipLevel = ShSourceMip(faceSize);

			nvrhi::BufferDesc constantsDescription;
			constantsDescription.byteSize = sizeof(IblConstants);
			constantsDescription.isConstantBuffer = true;
			constantsDescription.isVolatile = true;
			constantsDescription.maxVersions = ConstantBufferVersions;
			constantsDescription.initialState = nvrhi::ResourceStates::Common;
			constantsDescription.debugName = "IblGenerator/ShProjectConstants";
			nvrhi::BufferHandle constantBuffer = device->createBuffer(constantsDescription);
			if (constantBuffer == nullptr)
			{
				return MakeError(ErrorCode::OutOfMemory, "out of GPU memory while building the SH constants");
			}
			list.writeBuffer(constantBuffer.Get(), &constants, sizeof(IblConstants));

			nvrhi::BindingSetDesc bindings;
			bindings.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, constantBuffer.Get()));
			bindings.addItem(nvrhi::BindingSetItem::Texture_SRV(0, radianceCube.Get()));
			bindings.addItem(nvrhi::BindingSetItem::Sampler(0, m_Impl->LinearClampSampler.Get()));
			bindings.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(0, partialSums.Get()));
			const nvrhi::BindingSetHandle bindingSet = device->createBindingSet(bindings, m_Impl->ShProjectLayout.Get());

			nvrhi::ComputeState state;
			state.setPipeline(m_Impl->ShProject.Get());
			state.addBindingSet(bindingSet.Get());
			list.setComputeState(state);
			// Groups, not threads: 8 x 8 thread groups per face, because a group is
			// 8 x 8 threads and one thread integrates one texel of a 64 x 64 face.
			// ShGroupsPerFace is the 64 of those, which is what ShReduceCS walks.
			const uint32_t groupsPerAxis = ShSourceFaceSize / ThreadGroupSize;
			list.dispatch(groupsPerAxis, groupsPerAxis, CubeFaceCount);
		}

		// ShReduceCS: one group of 64 threads and no constants at all -- section
		// 6.7.4's cosine lobe and Hanning window are compile-time.
		{
			nvrhi::BindingSetDesc bindings;
			bindings.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, partialSums.Get()));
			bindings.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(0, result.Get()));
			const nvrhi::BindingSetHandle bindingSet = device->createBindingSet(bindings, m_Impl->ShReduceLayout.Get());

			nvrhi::ComputeState state;
			state.setPipeline(m_Impl->ShReduce.Get());
			state.addBindingSet(bindingSet.Get());
			list.setComputeState(state);
			list.dispatch(1, 1, 1);
		}

		return result;
	}

	Result<nvrhi::TextureHandle> IblGenerator::GeneratePrefilteredCube(
		nvrhi::ICommandList& list, nvrhi::TextureHandle radianceCube, uint32_t prefilteredSize)
	{
		nvrhi::IDevice* device = m_Impl->Device;
		if (device == nullptr || m_Impl->Shaders == nullptr || radianceCube == nullptr)
		{
			return MakeError(ErrorCode::InvalidState, "the IBL generator has no device, no shaders or no radiance cube");
		}
		if (m_Impl->Prefilter == nullptr || m_Impl->LinearClampSampler == nullptr)
		{
			return MakeError(ErrorCode::ImportFailed, "the specular prefilter shader did not resolve");
		}
		const uint32_t radianceFaceSize = radianceCube->getDesc().width;
		const uint32_t mipCount = PrefilteredMipCount(prefilteredSize);
		if (mipCount == 0u)
		{
			return MakeError(ErrorCode::InvalidArgument, "the prefiltered face size {} is not a power of two of at least {}",
				prefilteredSize, PrefilterMinimumFaceSize);
		}
		if (!IsPowerOfTwoAtLeast(radianceFaceSize, prefilteredSize))
		{
			return MakeError(ErrorCode::InvalidArgument,
				"the radiance cube is {} texels per face, below the prefiltered cube's {}: a copy cannot change an image's format",
				radianceFaceSize, prefilteredSize);
		}
		const uint32_t baseMip = PrefilterBaseMip(radianceFaceSize, prefilteredSize);

		// Section 6.7.2 step 5's destination.
		nvrhi::TextureDesc cubeDescription;
		cubeDescription.width = prefilteredSize;
		cubeDescription.height = prefilteredSize;
		// RGBA32_FLOAT for the reason section 6.7.2 step 2 gives: the prefilter
		// writes it through a typed UAV, and mip 0 arrives by copy from a cube of
		// the same format (section 6.3.9).
		cubeDescription.format = nvrhi::Format::RGBA32_FLOAT;
		cubeDescription.dimension = nvrhi::TextureDimension::TextureCube;
		cubeDescription.arraySize = CubeFaceCount;
		cubeDescription.mipLevels = mipCount;
		cubeDescription.isShaderResource = true;
		cubeDescription.debugName = "IblGenerator/PrefilteredCube";
		nvrhi::TextureHandle cube = device->createTexture(cubeDescription);
		if (cube == nullptr)
		{
			return MakeError(ErrorCode::OutOfMemory, "out of GPU memory while building the prefiltered cube");
		}
		list.beginTrackingTextureState(
			cube.Get(), nvrhi::TextureSubresourceSet(0, mipCount, 0, CubeFaceCount), nvrhi::ResourceStates::Common);

		// One six-layer array per prefiltered mip, mips 1 and up, for the reason
		// section 6.7.2 step 2 gives: a face of a cube image is not bindable as a
		// UAV. They join the generator's retained intermediates rather than forming
		// a chain of their own, so that a command list which still refers to them
		// cannot outlive their memory.
		std::vector<nvrhi::TextureHandle> prefilteredFaces;
		prefilteredFaces.reserve(mipCount - 1u);
		for (uint32_t mip = 1; mip < mipCount; ++mip)
		{
			const uint32_t size = prefilteredSize >> mip;
			nvrhi::TextureDesc description;
			description.width = size;
			description.height = size;
			description.format = nvrhi::Format::RGBA32_FLOAT;
			description.dimension = nvrhi::TextureDimension::Texture2DArray;
			description.arraySize = CubeFaceCount;
			description.mipLevels = 1;
			description.isShaderResource = true;
			description.isUAV = true;
			description.debugName = std::format("IblGenerator/PrefilteredFaces{}", mip);
			nvrhi::TextureHandle texture = device->createTexture(description);
			if (texture == nullptr)
			{
				return MakeError(ErrorCode::OutOfMemory, "out of GPU memory while building the prefiltered faces");
			}
			list.beginTrackingTextureState(
				texture.Get(), nvrhi::TextureSubresourceSet(0, 1, 0, CubeFaceCount), nvrhi::ResourceStates::Common);
			prefilteredFaces.push_back(texture);
			m_Impl->Faces.push_back(texture);
		}

		// Section 6.7.5's constants that are not per texel. The source texel's solid
		// angle is the whole sphere over the six faces of the radiance cube's mip 0,
		// and the deepest mip a sample may be read from is the last of that chain.
		const float sourceTexelSolidAngle = 4.0f * 3.14159265358979323846f /
			(static_cast<float>(CubeFaceCount) * static_cast<float>(radianceFaceSize) * static_cast<float>(radianceFaceSize));
		const float sourceMaxMip = static_cast<float>(RadianceMipCount(radianceFaceSize) - 1u);

		for (uint32_t mip = 1; mip < mipCount; ++mip)
		{
			const uint32_t size = prefilteredSize >> mip;

			IblConstants constants{};
			constants.FaceSize = size;
			constants.MipLevel = mip;
			// Perceptual roughness of the mip: 0 at the copy's lobe and 1 at the
			// last, and alpha is its square in the shader.
			constants.Roughness = static_cast<float>(mip) / static_cast<float>(mipCount - 1u);
			constants.SampleCount = PrefilterSampleCount;
			constants.SourceTexelSolidAngle = sourceTexelSolidAngle;
			constants.SourceMaxMip = sourceMaxMip;

			nvrhi::BufferDesc constantsDescription;
			constantsDescription.byteSize = sizeof(IblConstants);
			constantsDescription.isConstantBuffer = true;
			constantsDescription.isVolatile = true;
			constantsDescription.maxVersions = ConstantBufferVersions;
			constantsDescription.initialState = nvrhi::ResourceStates::Common;
			constantsDescription.debugName = std::format("IblGenerator/PrefilterConstants{}", mip);
			nvrhi::BufferHandle constantBuffer = device->createBuffer(constantsDescription);
			if (constantBuffer == nullptr)
			{
				return MakeError(ErrorCode::OutOfMemory, "out of GPU memory while building the prefilter constants");
			}
			list.writeBuffer(constantBuffer.Get(), &constants, sizeof(IblConstants));

			nvrhi::BindingSetDesc bindings;
			bindings.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, constantBuffer.Get()));
			bindings.addItem(nvrhi::BindingSetItem::Texture_SRV(0, radianceCube.Get()));
			bindings.addItem(nvrhi::BindingSetItem::Sampler(0, m_Impl->LinearClampSampler.Get()));
			bindings.addItem(nvrhi::BindingSetItem::Texture_UAV(0, prefilteredFaces[mip - 1u].Get()));
			const nvrhi::BindingSetHandle bindingSet = device->createBindingSet(bindings, m_Impl->ImageLayout.Get());

			nvrhi::ComputeState state;
			state.setPipeline(m_Impl->Prefilter.Get());
			state.addBindingSet(bindingSet.Get());
			list.setComputeState(state);
			list.dispatch((size + ThreadGroupSize - 1u) / ThreadGroupSize, (size + ThreadGroupSize - 1u) / ThreadGroupSize, CubeFaceCount);
		}

		for (uint32_t mip = 1; mip < mipCount; ++mip)
		{
			for (uint32_t face = 0; face < CubeFaceCount; ++face)
			{
				nvrhi::TextureSlice destination;
				destination.mipLevel = mip;
				destination.arraySlice = face;
				nvrhi::TextureSlice source;
				source.mipLevel = 0;
				source.arraySlice = face;
				list.copyTexture(cube.Get(), destination, prefilteredFaces[mip - 1u].Get(), source);
			}
		}

		// Mip 0: the sharpest lobe, which is the radiance cube at the size of this
		// cube's own faces. A copy cannot resample, so it has to be a mip of the
		// radiance chain and not a dispatch of its own (section 6.3.9).
		for (uint32_t face = 0; face < CubeFaceCount; ++face)
		{
			nvrhi::TextureSlice destination;
			destination.mipLevel = 0;
			destination.arraySlice = face;
			nvrhi::TextureSlice source;
			source.mipLevel = baseMip;
			source.arraySlice = face;
			list.copyTexture(cube.Get(), destination, radianceCube.Get(), source);
		}

		// As in GenerateRadianceCube: the last thing this cube sees is a copy, and
		// what reads it next is a sampler.
		list.setTextureState(
			cube.Get(), nvrhi::TextureSubresourceSet(0, mipCount, 0, CubeFaceCount), nvrhi::ResourceStates::ShaderResource);

		return cube;
	}
} // namespace Basalt
