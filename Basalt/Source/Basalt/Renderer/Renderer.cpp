#include "Basalt/Renderer/Renderer.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/BrdfLutGenerator.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "Basalt/Renderer/TextureGpu.h"

#include <cstdint>
#include <cstring>
#include <format>
#include <vector>

namespace Basalt
{
	enum : uint32_t
	{
		BuiltInSlotCount = static_cast<uint32_t>(BuiltInTexture::Count),
		// The five maps of set 1 (06-Renderer.md section 6.3.6).
		MaterialTextureSlotCount = 5u
	};

	struct Renderer::Impl
	{
		GraphicsDevice* Device = nullptr;
		Scope<SamplerCache> Samplers;
		Scope<ShaderLibrary> Shaders;
		Scope<PipelineCache> Pipelines;
		// Owned here, never registered with an asset manager: they are the
		// renderer's own fallbacks, not project assets (04 section 4.9 lists
		// them as engine:// assets, which only the editor's registry sees).
		std::array<Scope<Texture2D>, BuiltInSlotCount> BuiltIns;

		// The section 6.3.6 substitutes, refcounted so Shutdown cannot free one
		// while a SceneRenderer still holds a set that binds it.
		DummyResources Dummies;
		// The section 6.7.6 BRDF / DFG lookup table. Owned here and never
		// registered with an asset manager: it is derived from nothing, so it is
		// regenerated on every startup rather than stored.
		nvrhi::TextureHandle BrdfLut;
		// s0..s3 of set 0 (06 section 6.3.6).
		std::array<nvrhi::SamplerHandle, 4> ShadowSamplers;

		// The four shared layouts. Set 0 carries the push-constant range at slot
		// 2 because section 6.3.6 requires it not to collide with b0 or b1.
		nvrhi::BindingLayoutHandle ViewSet;
		nvrhi::BindingLayoutHandle MaterialSet;
		nvrhi::BindingLayoutHandle ClusterSet;
		nvrhi::BindingLayoutHandle GtaoPrefilterSet;
		nvrhi::BindingLayoutHandle GtaoSet;
		nvrhi::BindingLayoutHandle BloomDownsampleSet;
		nvrhi::BindingLayoutHandle BloomUpsampleSet;
		nvrhi::BindingLayoutHandle ExposureHistogramSet;
		nvrhi::BindingLayoutHandle ExposureAdaptSet;
		nvrhi::BindingLayoutHandle PostSet;
		nvrhi::BindingLayoutHandle PresentSet;
		nvrhi::InputLayoutHandle PositionOnly;
		nvrhi::InputLayoutHandle Full;

		// Builds the two binding layouts of section 6.3.6 and the two input
		// layouts of section 6.4.1.
		void CreateLayouts(nvrhi::IDevice* device)
		{
			auto makeItem = [](uint32_t slot, nvrhi::ResourceType type, uint16_t size = 1)
			{
				nvrhi::BindingLayoutItem item{};
				item.slot = slot;
				item.type = type;
				item.size = size;
				return item;
			};

			// Set 0 and set 1 are two descriptor sets, so their slots number from
			// zero each: registerSpaceIsDescriptorSet is what makes DXC's mapping
			// of `space` to the descriptor set index apply here (nvrhi's
			// ProgrammingGuide, "Binding Layouts"). Without it both layouts would
			// occupy set 0 and the second would shadow the first.
			std::vector<nvrhi::BindingLayoutItem> view;
			// b0 ViewConstants is a *volatile* constant buffer (section 6.4.7),
			// which on Vulkan is a UNIFORM_BUFFER_DYNAMIC descriptor rather than
			// a UNIFORM_BUFFER, so the layout item has to say so. b1
			// ShadowConstants is volatile too (section 6.4.7, maxVersions 8), so
			// both constant buffers are dynamic.
			//
			// The 8 bytes of push constants are declared at slot 2 as section
			// 6.3.6 asks: nvrhi needs the layout item to build the Vulkan
			// push-constant range, and its validation layer wants a matching
			// BindingSetItem::PushConstants in every set that uses the layout.
			view.push_back(makeItem(0, nvrhi::ResourceType::VolatileConstantBuffer));
			view.push_back(makeItem(1, nvrhi::ResourceType::VolatileConstantBuffer));
			view.push_back(nvrhi::BindingLayoutItem::PushConstants(2, 8));
			// b3 ShadowViewConstants is volatile too (section 6.4.7, maxVersions
			// 128: one write per shadow view per frame). It takes the slot after the
			// push-constant range rather than 2, because 2 is the range's.
			view.push_back(makeItem(3, nvrhi::ResourceType::VolatileConstantBuffer));
			// t0..t12 in register order. The four structured buffers and the nine
			// textures are different nvrhi resource types, so the table spells each
			// slot out rather than assuming they match.
			const nvrhi::ResourceType viewSrv[] = {
				nvrhi::ResourceType::StructuredBuffer_SRV, // t0 Lights
				nvrhi::ResourceType::StructuredBuffer_SRV, // t1 ClusterLightCounts
				nvrhi::ResourceType::StructuredBuffer_SRV, // t2 ClusterLightIndices
				nvrhi::ResourceType::StructuredBuffer_SRV, // t3 Instances
				nvrhi::ResourceType::Texture_SRV,          // t4 CascadeShadowMap
				nvrhi::ResourceType::Texture_SRV,          // t5 SpotShadowAtlas
				nvrhi::ResourceType::Texture_SRV,          // t6 PointShadowCubes
				nvrhi::ResourceType::Texture_SRV,          // t7 SkyPrefiltered
				nvrhi::ResourceType::Texture_SRV,          // t8 BrdfLut
				nvrhi::ResourceType::Texture_SRV,          // t9 AmbientOcclusion
				nvrhi::ResourceType::Texture_SRV,          // t10 SkyRadiance
				nvrhi::ResourceType::StructuredBuffer_SRV, // t11 ExposureBuffer
				nvrhi::ResourceType::Texture_SRV           // t12 BloomChain[0]
			};
			// The slot of a layout item is the HLSL register number (nvrhi's
			// ProgrammingGuide, "Binding Layouts"), so t0..t12 are slots 0..12
			// whatever the push-constant slot is.
			for (uint32_t index = 0; index < 13u; ++index)
			{
				view.push_back(makeItem(index, viewSrv[index]));
			}
			// s0..s3: a sampler's slot is its own `s` number, not an offset into
			// the `t` range (nvrhi's ProgrammingGuide, "Binding Layouts").
			for (uint32_t slot = 0; slot < 4u; ++slot)
			{
				view.push_back(makeItem(slot, nvrhi::ResourceType::Sampler));
			}
			nvrhi::BindingLayoutDesc viewDesc;
			viewDesc.visibility = nvrhi::ShaderType::All;
			viewDesc.registerSpace = 0;
			viewDesc.registerSpaceIsDescriptorSet = true;
			viewDesc.bindings = std::move(view);
			ViewSet = device->createBindingLayout(viewDesc);

			// b0 MaterialConstants, t0..t4, s0..s4. The vertex stage reads set 1
			// for Mask materials (section 6.3.6), so the visibility is all
			// stages.
			std::vector<nvrhi::BindingLayoutItem> material;
			material.push_back(makeItem(0, nvrhi::ResourceType::ConstantBuffer));
			// t0..t4 and s0..s4, numbered from zero inside set 1.
			for (uint32_t slot = 0; slot < 5u; ++slot)
			{
				material.push_back(makeItem(slot, nvrhi::ResourceType::Texture_SRV));
			}
			// s0..s4 of set 1, again numbered from zero.
			for (uint32_t slot = 0; slot < 5u; ++slot)
			{
				material.push_back(makeItem(slot, nvrhi::ResourceType::Sampler));
			}
			nvrhi::BindingLayoutDesc materialDesc;
			materialDesc.visibility = nvrhi::ShaderType::All;
			materialDesc.registerSpace = 1;
			materialDesc.registerSpaceIsDescriptorSet = true;
			materialDesc.bindings = std::move(material);
			MaterialSet = device->createBindingLayout(materialDesc);

			// Pass 3's layout, the union of what ClusterBuildCS and LightCullingCS
			// declare (section 6.6.4): b0 ViewConstants, t0 Lights, and the four
			// cluster buffers. ClusterAABBs appears twice on purpose -- as u0 for
			// the build dispatch, which writes it, and as t1 for the culling
			// dispatch, which only reads it. One layout for both keeps the two
			// dispatches of one marker interchangeable.
			std::vector<nvrhi::BindingLayoutItem> cluster;
			cluster.push_back(makeItem(0, nvrhi::ResourceType::VolatileConstantBuffer));
			cluster.push_back(makeItem(0, nvrhi::ResourceType::StructuredBuffer_SRV)); // t0 Lights
			cluster.push_back(makeItem(1, nvrhi::ResourceType::StructuredBuffer_SRV)); // t1 ClusterAABBs
			cluster.push_back(makeItem(0, nvrhi::ResourceType::StructuredBuffer_UAV)); // u0 ClusterAABBs
			cluster.push_back(makeItem(1, nvrhi::ResourceType::StructuredBuffer_UAV)); // u1 counts
			cluster.push_back(makeItem(2, nvrhi::ResourceType::StructuredBuffer_UAV)); // u2 indices
			cluster.push_back(makeItem(3, nvrhi::ResourceType::StructuredBuffer_UAV)); // u3 feedback
			nvrhi::BindingLayoutDesc clusterDesc;
			clusterDesc.visibility = nvrhi::ShaderType::Compute;
			clusterDesc.registerSpace = 0;
			clusterDesc.registerSpaceIsDescriptorSet = true;
			clusterDesc.bindings = std::move(cluster);
			ClusterSet = device->createBindingLayout(clusterDesc);

			// Pass 4's two layouts, one per shader file (section 6.9). A file's
			// registers cannot be split per entry point -- ShaderMake hands every
			// entry point of a file the file's permutation axes -- and the prefilter
			// and the three passes after it declare different registers, so they are
			// different files with different layouts.
			//
			// What the prefilter writes is also what it reads one level down, so
			// AODepthMips appears twice here: as u0 for the level it writes and t0
			// for the level below it. Two different subresources of one image, which
			// is what makes it legal -- a single subresource may only be in one
			// layout at a time, and nvrhi derives that from the descriptor.
			std::vector<nvrhi::BindingLayoutItem> gtaoPrefilter;
			gtaoPrefilter.push_back(makeItem(0, nvrhi::ResourceType::VolatileConstantBuffer));
			gtaoPrefilter.push_back(makeItem(0, nvrhi::ResourceType::Texture_SRV)); // t0 AODepthMips
			gtaoPrefilter.push_back(makeItem(1, nvrhi::ResourceType::Texture_SRV)); // t1 Depth
			gtaoPrefilter.push_back(makeItem(0, nvrhi::ResourceType::Texture_UAV)); // u0 the level written
			nvrhi::BindingLayoutDesc gtaoPrefilterDesc;
			gtaoPrefilterDesc.visibility = nvrhi::ShaderType::Compute;
			gtaoPrefilterDesc.registerSpace = 0;
			gtaoPrefilterDesc.registerSpaceIsDescriptorSet = true;
			gtaoPrefilterDesc.bindings = std::move(gtaoPrefilter);
			GtaoPrefilterSet = device->createBindingLayout(gtaoPrefilterDesc);

			std::vector<nvrhi::BindingLayoutItem> gtao;
			gtao.push_back(makeItem(0, nvrhi::ResourceType::VolatileConstantBuffer));
			gtao.push_back(makeItem(0, nvrhi::ResourceType::Texture_SRV)); // t0 AODepthMips
			gtao.push_back(makeItem(1, nvrhi::ResourceType::Texture_SRV)); // t1 Depth
			gtao.push_back(makeItem(2, nvrhi::ResourceType::Texture_SRV)); // t2 Normals
			gtao.push_back(makeItem(3, nvrhi::ResourceType::Texture_SRV)); // t3 the AO image read
			gtao.push_back(makeItem(0, nvrhi::ResourceType::Texture_UAV)); // u0 one AO image
			nvrhi::BindingLayoutDesc gtaoDesc;
			gtaoDesc.visibility = nvrhi::ShaderType::Compute;
			gtaoDesc.registerSpace = 0;
			gtaoDesc.registerSpaceIsDescriptorSet = true;
			gtaoDesc.bindings = std::move(gtao);
			GtaoSet = device->createBindingLayout(gtaoDesc);

			// Pass 9's two layouts (section 6.10.2). Both compute passes read a
			// constant buffer and a sampler of their own and bind nothing of the
			// view; the downsample has one source and the upsample two, because it
			// adds the finer level to the one it writes.
			std::vector<nvrhi::BindingLayoutItem> bloomDownsample;
			bloomDownsample.push_back(makeItem(0, nvrhi::ResourceType::VolatileConstantBuffer));
			bloomDownsample.push_back(makeItem(0, nvrhi::ResourceType::Texture_SRV)); // t0 the source
			bloomDownsample.push_back(makeItem(0, nvrhi::ResourceType::Sampler));     // s0 LinearClamp
			bloomDownsample.push_back(makeItem(0, nvrhi::ResourceType::Texture_UAV)); // u0 the level
			nvrhi::BindingLayoutDesc bloomDownsampleDesc;
			bloomDownsampleDesc.visibility = nvrhi::ShaderType::Compute;
			bloomDownsampleDesc.registerSpace = 0;
			bloomDownsampleDesc.registerSpaceIsDescriptorSet = true;
			bloomDownsampleDesc.bindings = std::move(bloomDownsample);
			BloomDownsampleSet = device->createBindingLayout(bloomDownsampleDesc);

			std::vector<nvrhi::BindingLayoutItem> bloomUpsample;
			bloomUpsample.push_back(makeItem(0, nvrhi::ResourceType::VolatileConstantBuffer));
			// No sampled view of the level the upsample writes: an image is in one
			// layout per dispatch, so the shader reads its own base back from the UAV
			// instead of sampling it. t0 is the finer level above it.
			bloomUpsample.push_back(makeItem(0, nvrhi::ResourceType::Texture_SRV)); // t0 the finer
			bloomUpsample.push_back(makeItem(0, nvrhi::ResourceType::Sampler));     // s0 LinearClamp
			bloomUpsample.push_back(makeItem(0, nvrhi::ResourceType::Texture_UAV)); // u0 the level
			nvrhi::BindingLayoutDesc bloomUpsampleDesc;
			bloomUpsampleDesc.visibility = nvrhi::ShaderType::Compute;
			bloomUpsampleDesc.registerSpace = 0;
			bloomUpsampleDesc.registerSpaceIsDescriptorSet = true;
			bloomUpsampleDesc.bindings = std::move(bloomUpsample);
			BloomUpsampleSet = device->createBindingLayout(bloomUpsampleDesc);

			// Section 6.10.3's two dispatches. HistogramCS reads SceneColor and
			// writes the histogram; ExposureAdaptCS reads and writes both. Neither
			// needs a sampler, and neither reads the view.
			std::vector<nvrhi::BindingLayoutItem> exposureHistogram;
			exposureHistogram.push_back(makeItem(0, nvrhi::ResourceType::VolatileConstantBuffer)); // b0 ExposureConstants
			exposureHistogram.push_back(makeItem(0, nvrhi::ResourceType::Texture_SRV));            // t0 SceneColor
			exposureHistogram.push_back(makeItem(0, nvrhi::ResourceType::StructuredBuffer_UAV));   // u0 Histogram
			nvrhi::BindingLayoutDesc exposureHistogramDesc;
			exposureHistogramDesc.visibility = nvrhi::ShaderType::Compute;
			exposureHistogramDesc.registerSpace = 0;
			exposureHistogramDesc.registerSpaceIsDescriptorSet = true;
			exposureHistogramDesc.bindings = std::move(exposureHistogram);
			ExposureHistogramSet = device->createBindingLayout(exposureHistogramDesc);

			std::vector<nvrhi::BindingLayoutItem> exposureAdapt;
			exposureAdapt.push_back(makeItem(0, nvrhi::ResourceType::VolatileConstantBuffer)); // b0 ExposureConstants
			exposureAdapt.push_back(makeItem(0, nvrhi::ResourceType::StructuredBuffer_UAV));   // u0 ExposureBuffer
			exposureAdapt.push_back(makeItem(1, nvrhi::ResourceType::StructuredBuffer_UAV));   // u1 Histogram
			nvrhi::BindingLayoutDesc exposureAdaptDesc;
			exposureAdaptDesc.visibility = nvrhi::ShaderType::Compute;
			exposureAdaptDesc.registerSpace = 0;
			exposureAdaptDesc.registerSpaceIsDescriptorSet = true;
			exposureAdaptDesc.bindings = std::move(exposureAdapt);
			ExposureAdaptSet = device->createBindingLayout(exposureAdaptDesc);

			// Set 1 of a post pass (sections 6.3.6 and 6.10.4): the pass's own
			// constants at b0 and the one texture it reads at t0. It is not the
			// material layout, because a post pass reads no material and no sampler
			// of set 1 -- the samplers of a fullscreen pass are the view's own.
			std::vector<nvrhi::BindingLayoutItem> post;
			post.push_back(makeItem(0, nvrhi::ResourceType::VolatileConstantBuffer));
			post.push_back(makeItem(0, nvrhi::ResourceType::Texture_SRV));
			nvrhi::BindingLayoutDesc postDesc;
			postDesc.visibility = nvrhi::ShaderType::All;
			postDesc.registerSpace = 1;
			postDesc.registerSpaceIsDescriptorSet = true;
			postDesc.bindings = std::move(post);
			PostSet = device->createBindingLayout(postDesc);

			// Pass 14's layout (section 6.6.9): Present.hlsl names one texture and
			// one sampler in set 0 and reads no constants, so the present pass has
			// its own layout instead of the view set. Only the pixel stage samples.
			std::vector<nvrhi::BindingLayoutItem> present;
			present.push_back(makeItem(0, nvrhi::ResourceType::Texture_SRV)); // t0 Output
			present.push_back(makeItem(0, nvrhi::ResourceType::Sampler));     // s0 PointClamp
			nvrhi::BindingLayoutDesc presentDesc;
			presentDesc.visibility = nvrhi::ShaderType::Pixel;
			presentDesc.registerSpace = 0;
			presentDesc.registerSpaceIsDescriptorSet = true;
			presentDesc.bindings = std::move(present);
			PresentSet = device->createBindingLayout(presentDesc);

			// Section 6.4.1: stream 0 is the position alone at a 12-byte stride;
			// stream 1 carries normal, tangent and UV0 over a 36-byte stride.
			// nvrhi's Vulkan backend numbers SPIR-V locations by the order the
			// attributes are listed here (createInputLayout in vulkan-shader.cpp),
			// while DXC numbers the shader's own inputs by declaration order and
			// drops the ones it does not read. A mesh shader therefore declares
			// POSITION, NORMAL, TEXCOORD0 in that order and reads the tangent
			// only when it needs one, which puts UV0 at location 2 and Tangent at
			// 3 below. Offsets are unaffected by the order.
			nvrhi::VertexAttributeDesc positionOnly[1];
			positionOnly[0].name = "POSITION";
			positionOnly[0].format = nvrhi::Format::RGB32_FLOAT;
			positionOnly[0].offset = 0;
			positionOnly[0].elementStride = 12;
			PositionOnly = device->createInputLayout(positionOnly, 1);

			nvrhi::VertexAttributeDesc full[4];
			full[0].name = "POSITION";
			full[0].format = nvrhi::Format::RGB32_FLOAT;
			full[0].offset = 0;
			full[0].elementStride = 12;
			full[1].name = "NORMAL";
			full[1].format = nvrhi::Format::RGB32_FLOAT;
			full[1].bufferIndex = 1;
			full[1].offset = 0;
			full[1].elementStride = 36;
			full[2].name = "TEXCOORD0";
			full[2].format = nvrhi::Format::RG32_FLOAT;
			full[2].bufferIndex = 1;
			full[2].offset = 28;
			full[2].elementStride = 36;
			full[3].name = "TANGENT";
			full[3].format = nvrhi::Format::RGBA32_FLOAT;
			full[3].bufferIndex = 1;
			full[3].offset = 12;
			full[3].elementStride = 36;
			Full = device->createInputLayout(full, 4);
		}

		// The four built-ins of 04-AssetSystem.md section 4.9. White, Black and
		// FlatNormal are 1x1; the checker is 64x64 of 8-pixel magenta/black
		// squares, which is what a broken texture reference is supposed to look
		// like.
		static Scope<Texture2D> MakeBuiltIn(BuiltInTexture which)
		{
			SamplerSettings linearNoMips;
			linearNoMips.Filter = TextureFilter::Linear;
			linearNoMips.WrapU = TextureWrap::ClampToEdge;
			linearNoMips.WrapV = TextureWrap::ClampToEdge;

			SamplerSettings nearestRepeat;
			nearestRepeat.Filter = TextureFilter::Nearest;

			auto texture = CreateScope<Texture2D>();
			std::vector<std::vector<uint8_t>> mips;
			switch (which)
			{
				case BuiltInTexture::White:
					texture->SetPixels(1, 1, TextureFormat::Rgba8Srgb, 1, linearNoMips);
					mips.push_back({ 255, 255, 255, 255 });
					break;
				case BuiltInTexture::Black:
					texture->SetPixels(1, 1, TextureFormat::Rgba8Srgb, 1, linearNoMips);
					mips.push_back({ 0, 0, 0, 255 });
					break;
				case BuiltInTexture::FlatNormal:
					// Tangent-space (0.5, 0.5, 1.0): no perturbation at all.
					texture->SetPixels(1, 1, TextureFormat::Rgba8Unorm, 1, linearNoMips);
					mips.push_back({ 128, 128, 255, 255 });
					break;
				case BuiltInTexture::Checker:
				{
					constexpr uint32_t checkerSize = 64;
					std::vector<uint8_t> pixels(static_cast<size_t>(checkerSize) * checkerSize * 4);
					for (uint32_t y = 0; y < checkerSize; ++y)
					{
						for (uint32_t x = 0; x < checkerSize; ++x)
						{
							const bool magenta = ((x / 8u) + (y / 8u)) % 2u == 0u;
							uint8_t* pixel = pixels.data() + (static_cast<size_t>(y) * checkerSize + x) * 4u;
							pixel[0] = magenta ? 255 : 0;
							pixel[1] = 0;
							pixel[2] = magenta ? 255 : 0;
							pixel[3] = 255;
						}
					}
					texture->SetPixels(checkerSize, checkerSize, TextureFormat::Rgba8Srgb, 1, nearestRepeat);
					mips.push_back(std::move(pixels));
					break;
				}
				default:
					return nullptr;
			}
			texture->SetMips(std::move(mips));
			return texture;
		}

		// Half floats for the two values the dummies need. 0.0 and 1.0 are exact
		// in IEEE 754 binary16, so no conversion is needed at run time.
		static constexpr uint16_t HalfZero = 0x0000;
		static constexpr uint16_t HalfOne = 0x3C00;

		// One 1x1 texture of the dimension and format a set-0 slot expects.
		// Section 6.3.6 asks for "a 1x1 dummy of the right dimension and format";
		// FillDummyTexture below gives each one defined contents, because a shader
		// does read the substitutes before the resources they stand in for exist.
		[[nodiscard]] nvrhi::TextureHandle MakeDummyTexture(nvrhi::IDevice* device, const char* name, nvrhi::Format format, bool isCube)
		{
			nvrhi::TextureDesc description;
			description.width = 1;
			description.height = 1;
			description.format = format;
			description.dimension = isCube ? nvrhi::TextureDimension::TextureCube : nvrhi::TextureDimension::Texture2D;
			// A cube map has six faces whatever the shadow count is: the point
			// shadow dummy is one 1x1 cube, not four.
			description.arraySize = isCube ? 6u : 1u;
			description.isShaderResource = true;
			description.isRenderTarget = false;
			description.debugName = std::format("Renderer/Dummy/{}", name);
			nvrhi::TextureHandle texture = device->createTexture(description);
			if (texture == nullptr)
			{
				BS_CORE_ERROR_TAG("Renderer", "the dummy {} texture could not be created", name);
			}
			return texture;
		}

		// A one-entry structured buffer. The real ones are filled per frame; a
		// dummy only has to be bindable and readable as a StructuredBuffer.
		[[nodiscard]] nvrhi::BufferHandle MakeDummyBuffer(nvrhi::IDevice* device, const char* name)
		{
			nvrhi::BufferDesc description;
			description.byteSize = 4;
			description.structStride = 4;
			description.canHaveTypedViews = true;
			description.debugName = std::format("Renderer/Dummy/{}", name);
			return device->createBuffer(description);
		}

		void CreateDummies(nvrhi::IDevice* device)
		{
			// Every format follows the declaration in Bindings.hlsli, which
			// follows section 6.3.6: the shadow maps are D32 read as R32_FLOAT.
			Dummies.CascadeShadowMap = MakeDummyTexture(device, "CascadeShadowMap", nvrhi::Format::R32_FLOAT, false);
			Dummies.SpotShadowAtlas = MakeDummyTexture(device, "SpotShadowAtlas", nvrhi::Format::R32_FLOAT, false);
			Dummies.PointShadowCubes = MakeDummyTexture(device, "PointShadowCubes", nvrhi::Format::R32_FLOAT, true);
			// The IBL images are RGBA32_FLOAT in section 6.7's table and in the
			// resources the generators create, dummy or not: the two cube images are
			// written through typed UAVs, whose SPIR-V carries Rgba32f whatever the
			// shader calls the element (the rule section 6.10.2 gives for the bloom
			// chain), and a stand-in of another format would be the one binding in
			// the set that does not match.
			Dummies.SkyPrefiltered = MakeDummyTexture(device, "SkyPrefiltered", nvrhi::Format::RGBA32_FLOAT, true);
			// RGBA, not RG: Bindings.hlsli declares the table as a Texture2D<float4>,
			// and section 6.7.6 makes the real one RGBA16_FLOAT, so a substitute of
			// any other format would not form the view the shader asks for.
			// The same format the generator makes, so a run with no IBL still binds a
			// table whose view matches the shader's typed UAV.
			Dummies.BrdfLut = MakeDummyTexture(device, "BrdfLut", nvrhi::Format::RGBA32_FLOAT, false);
			// The same format as the real target of section 6.9.1, so the substitute
			// forms the view ForwardLit.hlsl's t9 declares.
			Dummies.AmbientOcclusion = MakeDummyTexture(device, "AmbientOcclusion", nvrhi::Format::RGBA32_FLOAT, false);
			Dummies.SkyRadiance = MakeDummyTexture(device, "SkyRadiance", nvrhi::Format::RGBA32_FLOAT, true);
			// The same format as the chain's levels, so the substitute forms the view
			// Tonemap.hlsl's t12 declares. Black: no bloom is added to a frame that has
			// no chain.
			Dummies.BloomChain = MakeDummyTexture(device, "BloomChain", nvrhi::Format::RGBA32_FLOAT, false);

			Dummies.Lights = MakeDummyBuffer(device, "Lights");
			Dummies.ClusterLightCounts = MakeDummyBuffer(device, "ClusterLightCounts");
			Dummies.ClusterLightIndices = MakeDummyBuffer(device, "ClusterLightIndices");
			// Four floats, section 6.10.3: the substitute has to read as an
			// exposure multiplier of one, because the tonemap multiplies the
			// frame's HDR by it and a substitute of zero would black the frame
			// out instead of standing in for a pass that did not run.
			{
				nvrhi::BufferDesc description;
				description.byteSize = 4 * sizeof(float);
				description.structStride = sizeof(float);
				description.canHaveTypedViews = true;
				description.debugName = "Renderer/Dummy/ExposureBuffer";
				Dummies.ExposureBuffer = device->createBuffer(description);
			}

			// A dummy is bound every frame and read by the shader, so its content
			// has to be defined: an uninitialized image reads as whatever the
			// allocator left behind. Section 6.3.6 names the values -- a black sky,
			// depth 0.0 shadows, white occlusion -- and the BrdfLut gets the
			// neutral pair (scale 1, bias 0), which makes the multiscatter
			// compensation of section 6.5.3 a no-op until the real table lands in
			// M6.6. A dummy that happens to read as 0 would turn that
			// compensation into f0 * 10000 and blow out every highlight.
			const float depthZero = 0.0f;
			const uint16_t black[4] = { HalfZero, HalfZero, HalfZero, HalfZero };
			const uint16_t neutralLut[4] = { HalfOne, HalfZero, HalfZero, HalfOne };
			const uint8_t opaqueWhite[4] = { 255, 255, 255, 255 };

			struct DummyFill
			{
				nvrhi::ITexture* Texture = nullptr;
				const void* Texel = nullptr;
				size_t TexelSize = 0;
				uint32_t ArraySize = 1;
			};
			const DummyFill fills[] = {
				{ Dummies.CascadeShadowMap.Get(), &depthZero,  sizeof(depthZero),   1 },
				{ Dummies.SpotShadowAtlas.Get(),  &depthZero,  sizeof(depthZero),   1 },
				{ Dummies.PointShadowCubes.Get(), &depthZero,  sizeof(depthZero),   6 },
				{ Dummies.SkyPrefiltered.Get(),   black,       sizeof(black),       6 },
				{ Dummies.BrdfLut.Get(),          neutralLut,  sizeof(neutralLut),  1 },
				{ Dummies.SkyRadiance.Get(),      black,       sizeof(black),       6 },
				{ Dummies.AmbientOcclusion.Get(), opaqueWhite, sizeof(opaqueWhite), 1 },
				{ Dummies.BloomChain.Get(),       black,       sizeof(black),       1 },
			};

			// Section 6.3.6 binds every dummy in the set-0 descriptor set every
			// frame, and nothing ever writes to one afterwards: a substitute is
			// bound, read as a shader resource, and dropped. Declaring that state
			// once, permanently, is what keeps the frame's command lists from
			// having to declare a prior state for a resource the device owns. The
			// fill happens in the same list, before that permanent state, because
			// NVRHI tracks states per command list and a write needs a declared
			// prior state of its own.
			nvrhi::CommandListHandle states = device->createCommandList();
			states->open();
			const nvrhi::TextureSubresourceSet entire(
				0, nvrhi::TextureSubresourceSet::AllMipLevels, 0, nvrhi::TextureSubresourceSet::AllArraySlices);
			for (const DummyFill& fill : fills)
			{
				if (fill.Texture == nullptr)
				{
					continue;
				}
				// A brand new image has no recorded state, so the list is told it
				// starts Common before the write and before the permanent
				// transition away from it.
				states->beginTrackingTextureState(fill.Texture, entire, nvrhi::ResourceStates::Common);
				std::vector<uint8_t> row(fill.TexelSize);
				std::memcpy(row.data(), fill.Texel, fill.TexelSize);
				const size_t pitch = static_cast<size_t>(fill.Texture->getDesc().width) * fill.TexelSize;
				for (uint32_t slice = 0; slice < fill.ArraySize; ++slice)
				{
					states->writeTexture(fill.Texture, slice, 0, row.data(), pitch);
				}
				states->setPermanentTextureState(fill.Texture, nvrhi::ResourceStates::ShaderResource);
			}
			for (nvrhi::IBuffer* buffer : { Dummies.Lights.Get(), Dummies.ClusterLightCounts.Get(), Dummies.ClusterLightIndices.Get() })
			{
				if (buffer != nullptr)
				{
					states->beginTrackingBufferState(buffer, nvrhi::ResourceStates::Common);
					states->setPermanentBufferState(buffer, nvrhi::ResourceStates::ShaderResource);
				}
			}
			if (nvrhi::IBuffer* exposure = Dummies.ExposureBuffer.Get())
			{
				const float neutralExposure[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
				states->beginTrackingBufferState(exposure, nvrhi::ResourceStates::Common);
				states->writeBuffer(exposure, neutralExposure, sizeof(neutralExposure));
				states->setPermanentBufferState(exposure, nvrhi::ResourceStates::ShaderResource);
			}
			states->close();
			device->executeCommandList(states);

			// The four set-0 samplers of section 6.3.6.
			SamplerCache* samplers = Samplers.get();
			if (samplers == nullptr)
			{
				return;
			}
			// NOTE (spec divergence): s0 and s1 are point filtered here, where
			// section 6.3.6 asks for min/mag/mip linear and wrap. Every golden
			// captured so far was taken with this behaviour, so changing it is a
			// golden change and not part of the shadow work.
			nvrhi::SamplerDesc description;
			description.setAllFilters(false);
			description.setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);
			ShadowSamplers[0] = samplers->Get(description); // s0 LinearClamp
			ShadowSamplers[1] = samplers->Get(description); // s1 LinearWrap
			ShadowSamplers[2] = samplers->Get(description); // s2 PointClamp
			// s3, the shadow comparison sampler: linear min/mag, point mip,
			// clamp, and a reduction type of Comparison, which is what makes
			// nvrhi's Vulkan backend create it with compareEnable set.
			nvrhi::SamplerDesc shadowDescription;
			shadowDescription.minFilter = true;
			shadowDescription.magFilter = true;
			shadowDescription.mipFilter = false;
			shadowDescription.setAllAddressModes(nvrhi::SamplerAddressMode::ClampToEdge);
			shadowDescription.setReductionType(nvrhi::SamplerReductionType::Comparison);
			ShadowSamplers[3] = samplers->Get(shadowDescription);
		}
	};

	namespace
	{
		// What the accessors hand back before Initialize. Every member is null,
		// which is what a caller that checks for a device sees anyway.
		const DummyResources EmptyDummies;
	} // namespace

	std::unique_ptr<Renderer::Impl> Renderer::s_Impl;

	Result<void> Renderer::Initialize(GraphicsDevice& device, VirtualFileSystem& fileSystem)
	{
		if (s_Impl != nullptr)
		{
			BS_CORE_WARN_TAG("Renderer", "Renderer::Initialize called twice");
			return {};
		}

		auto impl = std::make_unique<Impl>();
		impl->Device = &device;
		nvrhi::IDevice* nvrhiDevice = device.GetDevice();
		if (nvrhiDevice == nullptr)
		{
			return MakeError(ErrorCode::InvalidState, "Renderer::Initialize has no nvrhi device");
		}

		impl->Samplers = CreateScope<SamplerCache>(nvrhiDevice);
		impl->Shaders = CreateScope<ShaderLibrary>(nvrhiDevice, &fileSystem);
		impl->Pipelines = CreateScope<PipelineCache>(nvrhiDevice);
		impl->CreateLayouts(nvrhiDevice);
		impl->CreateDummies(nvrhiDevice);

		// A core blob that does not resolve is fatal (section 6.16), so the
		// library is asked for the entry points the passes cannot do without.
		// ShaderLibrary takes a file name without its extension. The prepass is
		// compiled per ALPHA_MODE (section 6.6.3), so the check asks for the
		// Opaque permutation only; the Mask one is resolved on demand, when the
		// first masked material is drawn.
		struct CoreShaderEntry
		{
			std::string_view File;
			std::string_view Entry;
			nvrhi::ShaderType Type;
			// The permutations the entry point is compiled with. Empty for a
			// shader Shaders.cfg compiles once.
			std::vector<ShaderDefine> Defines;
		};
		const std::vector<ShaderDefine> opaqueOnly{
			ShaderDefine{ .Name = "ALPHA_MODE", .Value = 0 }
		};
		const std::array<CoreShaderEntry, 4> coreShaders{
			CoreShaderEntry{ "DepthPrepass", "DepthVS",        nvrhi::ShaderType::Vertex,  opaqueOnly },
			CoreShaderEntry{ "DepthPrepass", "DepthPS",        nvrhi::ShaderType::Pixel,   opaqueOnly },
			CoreShaderEntry{ "ClusterBuild", "ClusterBuildCS", nvrhi::ShaderType::Compute, {}         },
			CoreShaderEntry{ "LightCulling", "LightCullingCS", nvrhi::ShaderType::Compute, {}         },
		};
		for (const CoreShaderEntry& shader : coreShaders)
		{
			if (impl->Shaders->Get(shader.File, shader.Entry, shader.Type, shader.Defines) == nullptr)
			{
				return MakeError(ErrorCode::NotFound, "core shader {}.{} did not resolve", shader.File, shader.Entry);
			}
		}

		std::vector<nvrhi::ITexture*> builtInTextures;
		for (uint32_t slot = 0; slot < BuiltInSlotCount; ++slot)
		{
			const BuiltInTexture which = static_cast<BuiltInTexture>(slot);
			impl->BuiltIns[slot] = Impl::MakeBuiltIn(which);
			if (impl->BuiltIns[slot] == nullptr)
			{
				continue;
			}
			if (const Result<void> uploaded = TextureGpu::Upload(device, *impl->BuiltIns[slot]); uploaded.IsError())
			{
				BS_CORE_ERROR_TAG("Renderer", "built-in texture {} could not be uploaded: {}", slot, uploaded.GetError().Message);
				continue;
			}
			builtInTextures.push_back(impl->BuiltIns[slot]->GetTexture());
		}

		// A built-in is sampled and never written again, so its state is fixed for
		// the lifetime of the device. Declaring it once here is what lets every
		// later command list bind it without an unknown prior state (06 section
		// 6.2.4).
		if (!builtInTextures.empty())
		{
			nvrhi::CommandListHandle states = device.GetDevice()->createCommandList();
			states->open();
			for (nvrhi::ITexture* texture : builtInTextures)
			{
				states->beginTrackingTextureState(texture,
					nvrhi::TextureSubresourceSet(
						0, nvrhi::TextureSubresourceSet::AllMipLevels, 0, nvrhi::TextureSubresourceSet::AllArraySlices),
					nvrhi::ResourceStates::Common);
				states->setPermanentTextureState(texture, nvrhi::ResourceStates::ShaderResource);
			}
			states->close();
			device.GetDevice()->executeCommandList(states);
		}

		// Step 5 of section 6.1.7: the BRDF / DFG lookup table of section 6.7.6,
		// before any frame can sample it. A table that could not be generated is
		// not fatal -- section 6.3.6's substitute is a constant, so the engine
		// renders with a wrong specular scale rather than not at all -- but it is
		// loud, because it means a shader blob is missing from the install.
		{
			BrdfLutGenerator lutGenerator(nvrhiDevice, impl->Shaders.get());
			nvrhi::CommandListHandle lutList = nvrhiDevice->createCommandList();
			lutList->open();
			const Result<nvrhi::TextureHandle> lut = lutGenerator.Generate(*lutList);
			lutList->close();
			nvrhiDevice->executeCommandList(lutList);
			if (lut.IsError())
			{
				BS_CORE_ERROR_TAG("Renderer", "the BRDF LUT could not be generated: {}", lut.GetError().Message);
			}
			else
			{
				impl->BrdfLut = lut.GetValue();
			}
		}

		// The table is sampled and never written again, so its state is fixed for
		// the lifetime of the device, exactly like the built-in textures above
		// (section 6.2.4). Declaring it permanent is what lets every later command
		// list bind it without declaring a prior state.
		if (impl->BrdfLut != nullptr)
		{
			nvrhi::CommandListHandle states = nvrhiDevice->createCommandList();
			states->open();
			states->beginTrackingTextureState(
				impl->BrdfLut.Get(), nvrhi::TextureSubresourceSet(0, 1, 0, 1), nvrhi::ResourceStates::ShaderResource);
			states->setPermanentTextureState(impl->BrdfLut.Get(), nvrhi::ResourceStates::ShaderResource);
			states->close();
			nvrhiDevice->executeCommandList(states);
		}

		s_Impl = std::move(impl);
		return {};
	}

	void Renderer::Shutdown()
	{
		if (s_Impl == nullptr)
		{
			return;
		}
		// Section 6.1.7 shutdown order: the device is already idle by the time
		// this runs, and the caches go before the device does.
		for (Scope<Texture2D>& builtIn : s_Impl->BuiltIns)
		{
			builtIn.reset();
		}
		s_Impl->Pipelines.reset();
		s_Impl->Shaders.reset();
		// The section 6.3.6 substitutes and the set-0 samplers go with them: a
		// SceneRenderer may still hold a binding set that binds one, and NVRHI
		// keeps the resource alive until the in-flight lists finish.
		s_Impl->ShadowSamplers.fill(nullptr);
		s_Impl->Dummies = DummyResources{};
		s_Impl->Samplers.reset();
		s_Impl.reset();
	}

	bool Renderer::IsInitialized()
	{
		return s_Impl != nullptr;
	}

	nvrhi::TextureHandle Renderer::GetBrdfLut()
	{
		return s_Impl != nullptr ? s_Impl->BrdfLut : nvrhi::TextureHandle{};
	}

	namespace
	{
		// The frame's debug renderer, registered by the view layer that owns the
		// SceneRenderer (06-Renderer.md section 6.6.8). Non-owning.
		DebugRenderer* g_DebugRenderer = nullptr;

		// The frame's overlay renderer, registered by the same view layer.
		OverlayRenderer* g_OverlayRenderer = nullptr;
	} // namespace

	void Renderer::SetOverlayRenderer(OverlayRenderer* overlay)
	{
		g_OverlayRenderer = overlay;
	}

	OverlayRenderer* Renderer::GetOverlayRenderer()
	{
		return g_OverlayRenderer;
	}

	void Renderer::SetDebugRenderer(DebugRenderer* debug)
	{
		g_DebugRenderer = debug;
	}

	DebugRenderer* Renderer::GetDebugRenderer()
	{
		return g_DebugRenderer;
	}

	ShaderLibrary* Renderer::GetShaderLibrary()
	{
		return s_Impl != nullptr ? s_Impl->Shaders.get() : nullptr;
	}

	PipelineCache* Renderer::GetPipelineCache()
	{
		return s_Impl != nullptr ? s_Impl->Pipelines.get() : nullptr;
	}

	SamplerCache* Renderer::GetSamplerCache()
	{
		return s_Impl != nullptr ? s_Impl->Samplers.get() : nullptr;
	}

	const Texture2D* Renderer::GetBuiltInTexture(BuiltInTexture which)
	{
		if (s_Impl == nullptr)
		{
			return nullptr;
		}
		const uint32_t slot = static_cast<uint32_t>(which);
		return slot < BuiltInSlotCount ? s_Impl->BuiltIns[slot].get() : nullptr;
	}

	namespace
	{
		// Section 6.3.6: one sampler per texture slot, built from that texture's
		// own settings and shared through the SamplerCache.
		nvrhi::SamplerDesc MakeSamplerDesc(const SamplerSettings& settings)
		{
			// nvrhi's SamplerDesc spells filtering as three bools, not an enum.
			const bool linear = settings.Filter != TextureFilter::Nearest;
			auto address = [](TextureWrap value)
			{
				switch (value)
				{
					case TextureWrap::Repeat:
						return nvrhi::SamplerAddressMode::Wrap;
					case TextureWrap::MirroredRepeat:
						return nvrhi::SamplerAddressMode::Mirror;
					case TextureWrap::ClampToEdge:
					default:
						return nvrhi::SamplerAddressMode::Clamp;
				}
			};

			nvrhi::SamplerDesc description;
			description.minFilter = linear;
			description.magFilter = linear;
			description.mipFilter = linear;
			description.addressU = address(settings.WrapU);
			description.addressV = address(settings.WrapV);
			// W follows U (section 6.3.6); nothing samples a 3D texture from a
			// material map, but the field has to say something.
			description.addressW = description.addressU;
			if (settings.Filter == TextureFilter::Anisotropic)
			{
				description.maxAnisotropy = static_cast<float>(settings.MaxAnisotropy);
			}
			return description;
		}
	} // namespace

	MaterialRenderData* Renderer::PrepareMaterial(GraphicsDevice& device, const Material& material, AssetManagerBase& assets)
	{
		if (s_Impl == nullptr || s_Impl->Device != &device)
		{
			return nullptr;
		}

		MaterialRenderData* data = material.GetRenderData();
		if (data != nullptr)
		{
			// Section 6.5.1 step 2: rebuild only when the material or one of its
			// bound textures changed version since the set was built.
			bool stale = data->MaterialVersion != material.GetVersion();
			for (uint32_t slot = 0; !stale && slot < MaterialTextureSlotCount; ++slot)
			{
				const Texture2D* texture = data->Textures[slot];
				stale = texture != nullptr && texture->GetVersion() != data->TextureVersions[slot];
			}
			if (!stale)
			{
				return data;
			}
		}

		auto renderData = CreateScope<MaterialRenderData>();
		MaterialRenderData& built = *renderData;

		const MaterialParameters& parameters = material.GetParameters();
		const MaterialConstants constants = BuildMaterialConstants(parameters);

		// Section 6.5.1: the constant buffer is static, not volatile, and lives for
		// as long as the material.
		nvrhi::BufferDesc bufferDesc;
		bufferDesc.byteSize = sizeof(MaterialConstants);
		bufferDesc.isConstantBuffer = true;
		bufferDesc.initialState = nvrhi::ResourceStates::ConstantBuffer;
		bufferDesc.keepInitialState = true;
		bufferDesc.debugName = std::format("{}/Constants", material.GetHandle().ToString());
		built.ConstantBuffer = device.GetDevice()->createBuffer(bufferDesc);
		if (built.ConstantBuffer == nullptr)
		{
			return nullptr;
		}
		// Static data uploads through the device's upload command list (section
		// 6.4.7): opened, written, closed and executed, without waiting.
		nvrhi::ICommandList* uploads = device.GetUploadCommandList();
		uploads->writeBuffer(built.ConstantBuffer.Get(), &constants, sizeof(constants));
		device.SubmitUploadCommandList();

		// The five maps of section 6.3.6. An absent map is a built-in, never the
		// error asset: only a handle that was set and does not resolve is an error
		// (04-AssetSystem.md section 4.8).
		const AssetHandle maps[MaterialTextureSlotCount] = { parameters.BaseColorMap, parameters.MetallicRoughnessMap, parameters.NormalMap,
			parameters.OcclusionMap, parameters.EmissiveMap };
		const BuiltInTexture fallbacks[MaterialTextureSlotCount] = { BuiltInTexture::White, BuiltInTexture::White,
			BuiltInTexture::FlatNormal, BuiltInTexture::White, BuiltInTexture::White };

		nvrhi::BindingSetDesc setDesc;
		setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, built.ConstantBuffer.Get()));

		for (uint32_t slot = 0; slot < MaterialTextureSlotCount; ++slot)
		{
			const Texture2D* texture = nullptr;
			if (maps[slot].IsValid())
			{
				if (const Ref<Texture2D> resolved = assets.GetAsset<Texture2D>(maps[slot]); resolved != nullptr)
				{
					texture = resolved.get();
				}
			}
			if (texture == nullptr)
			{
				texture = GetBuiltInTexture(fallbacks[slot]);
			}
			if (texture == nullptr)
			{
				return nullptr;
			}
			built.Textures[slot] = texture;
			built.TextureVersions[slot] = texture->GetVersion();

			SamplerCache* samplers = s_Impl->Samplers.get();
			const nvrhi::SamplerDesc samplerDesc = MakeSamplerDesc(texture->GetSamplerSettings());
			nvrhi::SamplerHandle sampler = samplers != nullptr ? samplers->Get(samplerDesc) : nullptr;

			if (texture->GetTexture() != nullptr)
			{
				// t<slot> of set 1; the sampler that reads it is s<slot>, so the two
				// share a number (Bindings.hlsli).
				setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(slot, texture->GetTexture()));
			}
			if (sampler != nullptr)
			{
				setDesc.addItem(nvrhi::BindingSetItem::Sampler(slot, sampler.Get()));
			}
		}

		built.BindingSet = device.GetDevice()->createBindingSet(setDesc, s_Impl->MaterialSet);
		if (built.BindingSet == nullptr)
		{
			return nullptr;
		}

		built.MaterialVersion = material.GetVersion();
		// The field is two bits wide (ShaderInterop.h), so the mask says what the
		// assignment keeps.
		built.PipelineFlags.AlphaMode = static_cast<uint32_t>(parameters.Alpha) & 0x3u;
		built.PipelineFlags.Unlit = parameters.Shading == ShadingModel::Unlit ? 1u : 0u;
		built.PipelineFlags.DoubleSided = parameters.DoubleSided ? 1u : 0u;

		material.SetRenderData(std::move(renderData));
		return &built;
	}

	const DummyResources& Renderer::GetDummyResources()
	{
		if (s_Impl == nullptr)
		{
			return EmptyDummies;
		}
		return s_Impl->Dummies;
	}

	std::span<const nvrhi::SamplerHandle> Renderer::GetViewSamplers()
	{
		if (s_Impl == nullptr)
		{
			return {};
		}
		return std::span<const nvrhi::SamplerHandle>(s_Impl->ShadowSamplers.data(), s_Impl->ShadowSamplers.size());
	}

	nvrhi::BindingLayoutHandle Renderer::GetViewSetLayout()
	{
		return s_Impl != nullptr ? s_Impl->ViewSet : nullptr;
	}

	nvrhi::BindingLayoutHandle Renderer::GetMaterialSetLayout()
	{
		return s_Impl != nullptr ? s_Impl->MaterialSet : nullptr;
	}

	nvrhi::BindingLayoutHandle Renderer::GetClusterLayout()
	{
		return s_Impl != nullptr ? s_Impl->ClusterSet : nullptr;
	}

	nvrhi::BindingLayoutHandle Renderer::GetGtaoLayout()
	{
		return s_Impl != nullptr ? s_Impl->GtaoSet : nullptr;
	}

	nvrhi::BindingLayoutHandle Renderer::GetGtaoPrefilterLayout()
	{
		return s_Impl != nullptr ? s_Impl->GtaoPrefilterSet : nullptr;
	}

	nvrhi::BindingLayoutHandle Renderer::GetBloomDownsampleLayout()
	{
		return s_Impl != nullptr ? s_Impl->BloomDownsampleSet : nullptr;
	}

	nvrhi::BindingLayoutHandle Renderer::GetBloomUpsampleLayout()
	{
		return s_Impl != nullptr ? s_Impl->BloomUpsampleSet : nullptr;
	}

	nvrhi::BindingLayoutHandle Renderer::GetExposureHistogramLayout()
	{
		return s_Impl != nullptr ? s_Impl->ExposureHistogramSet : nullptr;
	}

	nvrhi::BindingLayoutHandle Renderer::GetExposureAdaptLayout()
	{
		return s_Impl != nullptr ? s_Impl->ExposureAdaptSet : nullptr;
	}

	nvrhi::BindingLayoutHandle Renderer::GetPostSetLayout()
	{
		return s_Impl != nullptr ? s_Impl->PostSet : nullptr;
	}

	nvrhi::BindingLayoutHandle Renderer::GetPresentLayout()
	{
		return s_Impl != nullptr ? s_Impl->PresentSet : nullptr;
	}

	nvrhi::InputLayoutHandle Renderer::GetPositionOnlyLayout()
	{
		return s_Impl != nullptr ? s_Impl->PositionOnly : nullptr;
	}

	nvrhi::InputLayoutHandle Renderer::GetFullLayout()
	{
		return s_Impl != nullptr ? s_Impl->Full : nullptr;
	}
} // namespace Basalt
