#include "Basalt/Renderer/BrdfLutGenerator.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/ShaderInterop.h"
#include "Basalt/Renderer/ShaderLibrary.h"

#include <nvrhi/nvrhi.h>

#include <initializer_list>

namespace Basalt
{
	namespace
	{
		// BrdfLutCS runs 8 x 8 x 1 (06-Renderer.md section 6.7.6), so a 256 x 256
		// table is 32 x 32 x 1 groups.
		constexpr uint32_t ThreadGroupSize = 8;

		nvrhi::BindingLayoutItem MakeLayoutItem(uint32_t slot, nvrhi::ResourceType type)
		{
			nvrhi::BindingLayoutItem item{};
			item.slot = slot;
			item.type = type;
			item.size = 1;
			return item;
		}

		// BrdfLutCS declares a constant buffer and a texture UAV and nothing else,
		// which is the layout this builds. The other IBL entries declare a sampled
		// image and a sampler between them, and ShaderMake numbers a descriptor
		// set's registers by letter, so one layout cannot serve both kinds: no
		// single layout can carry a Texture_SRV at t0 and nothing else.
		nvrhi::BindingLayoutHandle MakeLayout(nvrhi::IDevice* device)
		{
			nvrhi::BindingLayoutDesc description;
			description.setVisibility(nvrhi::ShaderType::Compute);
			description.setRegisterSpaceAndDescriptorSet(0);
			description.addItem(MakeLayoutItem(0, nvrhi::ResourceType::VolatileConstantBuffer)); // b0
			description.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_UAV));            // u0
			return device->createBindingLayout(description);
		}
	} // namespace

	struct BrdfLutGenerator::Impl
	{
		nvrhi::IDevice* Device = nullptr;
		ShaderLibrary* Shaders = nullptr;
		nvrhi::BindingLayoutHandle Layout;
		nvrhi::ComputePipelineHandle Pipeline;
	};

	BrdfLutGenerator::BrdfLutGenerator(nvrhi::IDevice* device, ShaderLibrary* shaders) : m_Impl(std::make_unique<Impl>())
	{
		m_Impl->Device = device;
		m_Impl->Shaders = shaders;
		if (device == nullptr || shaders == nullptr)
		{
			// Generate reports it; there is nothing to build here.
			return;
		}

		m_Impl->Layout = MakeLayout(device);
		const nvrhi::ShaderHandle shader = shaders->Get("IBL/BrdfLut", "BrdfLutCS", nvrhi::ShaderType::Compute);
		if (shader)
		{
			nvrhi::ComputePipelineDesc description;
			description.CS = shader.Get();
			description.addBindingLayout(m_Impl->Layout.Get());
			m_Impl->Pipeline = device->createComputePipeline(description);
		}
	}

	BrdfLutGenerator::~BrdfLutGenerator() = default;

	Result<nvrhi::TextureHandle> BrdfLutGenerator::Generate(nvrhi::ICommandList& list)
	{
		nvrhi::IDevice* device = m_Impl->Device;
		if (device == nullptr || m_Impl->Shaders == nullptr)
		{
			return MakeError(ErrorCode::InvalidState, "the BRDF LUT generator has no device or no shaders");
		}
		if (m_Impl->Pipeline == nullptr)
		{
			return MakeError(ErrorCode::ImportFailed, "the BRDF LUT shader IBL/BrdfLut.BrdfLutCS did not resolve");
		}

		nvrhi::TextureDesc description;
		description.width = Size;
		description.height = Size;
		// RGBA32_FLOAT, not the RGBA16_FLOAT an earlier revision of section 6.7.6
		// named: BrdfLutCS writes it through a typed UAV, and `RWTexture2D<float4>`
		// declares R32G32B32A32_SFLOAT in the SPIR-V, which the validation layer
		// requires the image view to match -- a 16-bit view under a 32-bit declaration
		// is Undefined-Value-StorageImage-FormatMismatch-ImageView, and the spec's
		// own words for it are "any loads or stores with the variable will produce
		// undefined values". The radiance cube made this call first (IblGenerator's
		// step 2); the table follows it, and 06-Renderer.md section 6.7.6 now says
		// RGBA32_FLOAT for the same reason. Only `.rg` is read, so the extra 8 bits
		// cost 512 KB of memory and nothing else.
		description.format = nvrhi::Format::RGBA32_FLOAT;
		description.mipLevels = 1;
		description.isShaderResource = true;
		// The one image of the IBL chain that is written where it ends up: a 2D
		// image is bindable as a UAV, unlike a face of a cube (06-Renderer.md
		// section 6.3.9).
		description.isUAV = true;
		description.debugName = "Basalt/BrdfLutGenerator/Table";
		nvrhi::TextureHandle table = device->createTexture(description);
		if (table == nullptr)
		{
			return MakeError(ErrorCode::OutOfMemory, "out of GPU memory while creating the BRDF LUT");
		}

		// A fresh image has no state, and nvrhi's state tracking wants that declared
		// by the first list that touches it rather than assumed.
		list.beginTrackingTextureState(table.Get(), nvrhi::TextureSubresourceSet(0, 1, 0, 1), nvrhi::ResourceStates::Common);

		// Section 6.7.6 step 1's two inputs. The table's edge doubles as the face
		// size of section 6.7.3's IblConstants, which is the field BrdfLutCS reads
		// it from; the rest of the struct is written 0 as that section says.
		IblConstants constants{};
		constants.FaceSize = Size;
		constants.SampleCount = SampleCount;

		nvrhi::BufferDesc constantsDescription;
		constantsDescription.byteSize = sizeof(IblConstants);
		constantsDescription.isConstantBuffer = true;
		constantsDescription.isVolatile = true;
		constantsDescription.maxVersions = 1;
		constantsDescription.initialState = nvrhi::ResourceStates::Common;
		constantsDescription.debugName = "Basalt/BrdfLutGenerator/Constants";
		nvrhi::BufferHandle constantBuffer = device->createBuffer(constantsDescription);
		if (constantBuffer == nullptr)
		{
			return MakeError(ErrorCode::OutOfMemory, "out of GPU memory while creating the BRDF LUT constants");
		}
		// A volatile buffer may not be bound before the list that binds it has
		// written it, so the write comes first (section 6.4.7).
		list.writeBuffer(constantBuffer.Get(), &constants, sizeof(IblConstants));

		nvrhi::BindingSetDesc bindings;
		bindings.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, constantBuffer.Get()));
		bindings.addItem(nvrhi::BindingSetItem::Texture_UAV(0, table.Get()));
		const nvrhi::BindingSetHandle bindingSet = device->createBindingSet(bindings, m_Impl->Layout.Get());
		if (bindingSet == nullptr)
		{
			return MakeError(ErrorCode::OutOfMemory, "out of GPU memory while binding the BRDF LUT");
		}

		nvrhi::ComputeState state;
		state.setPipeline(m_Impl->Pipeline.Get());
		state.addBindingSet(bindingSet.Get());
		list.setComputeState(state);
		list.dispatch(Size / ThreadGroupSize, Size / ThreadGroupSize, 1u);

		// The dispatch left the table in whatever state a UAV write ends in; the
		// only thing that is ever done to it afterwards is sampling it, so it is
		// left here as a shader resource. Whether it becomes a *permanent* one --
		// 06-Renderer.md section 6.2.4, so that no later list has to declare a
		// prior state -- is the owner's decision, and the renderer's is yes.
		list.setTextureState(table.Get(), nvrhi::TextureSubresourceSet(0, 1, 0, 1), nvrhi::ResourceStates::ShaderResource);

		return table;
	}
} // namespace Basalt
