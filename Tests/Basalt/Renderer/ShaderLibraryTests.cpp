// ShaderLibrary and the compiled shader library, docs/design/06-Renderer.md
// section 6.3 and docs/design/13-Testing.md section 13.3.2. "Every Shaders.cfg
// entry resolves" walks both config files (engine, and the editor's when it is
// built), loads every entry point and every permutation of every -D axis
// (06-Renderer.md section 6.3.3) through ShaderLibrary and creates a pipeline
// for it. These need a Vulkan device and the shader blobs built by
// BasaltShaders / EditorShaders, so they live in the Gpu suite.

#include "Basalt/Renderer/ShaderLibrary.h"

#include "Basalt/Core/Window.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#ifndef BS_TEST_SHADER_CFG_PATH
#error "ShaderLibraryTests needs BS_TEST_SHADER_CFG_PATH (Tests/CMakeLists.txt)"
#endif

namespace
{
	// One non-comment line of a Shaders.cfg: <file> -T <stage> -E <entry>
	// with zero or more -D NAME={v1,v2,...} axes.
	struct CfgEntry
	{
		std::string File;
		std::string Stage;
		std::string Entry;
		std::vector<std::pair<std::string, std::vector<int32_t>>> Axes;
	};

	std::vector<CfgEntry> ParseShaderConfig(const std::string& path)
	{
		std::vector<CfgEntry> entries;
		std::ifstream stream(path);
		REQUIRE_MESSAGE(stream.is_open(), "Cannot open shader config: " << path);
		std::string line;
		while (std::getline(stream, line))
		{
			std::istringstream tokens(line);
			std::vector<std::string> words;
			std::string word;
			while (tokens >> word)
			{
				words.push_back(word);
			}
			if (words.empty() || words[0].starts_with("//"))
			{
				continue;
			}
			CfgEntry entry;
			entry.File = words[0];
			for (size_t index = 1; index + 1 < words.size(); index += 2)
			{
				const bool knownToken = words[index] == "-T" || words[index] == "-E" || words[index] == "-D";
				REQUIRE_MESSAGE(knownToken, "Unexpected token in config line: " << line);
				if (words[index] == "-T")
				{
					entry.Stage = words[index + 1];
				}
				else if (words[index] == "-E")
				{
					entry.Entry = words[index + 1];
				}
				else
				{
					const std::string axis = words[index + 1];
					// Grammar: NAME={v1,v2,...}. ShaderMake keys a permutation as
					// "NAME=value", so the axis name is the part before '=' (not
					// before '{', which would keep the '=' and yield "NAME==value").
					const size_t equals = axis.find('=');
					const size_t brace = axis.find('{');
					const bool wellFormedAxis =
						equals != std::string::npos && brace != std::string::npos && equals + 1 == brace && axis.ends_with('}');
					REQUIRE_MESSAGE(wellFormedAxis, "Malformed -D axis in config line: " << line);
					std::vector<int32_t> values;
					std::istringstream valueStream(axis.substr(brace + 1, axis.size() - brace - 2));
					std::string value;
					while (std::getline(valueStream, value, ','))
					{
						values.push_back(std::stoi(value));
					}
					entry.Axes.emplace_back(axis.substr(0, equals), std::move(values));
				}
			}
			const bool hasStageAndEntry = !entry.Stage.empty() && !entry.Entry.empty();
			REQUIRE_MESSAGE(hasStageAndEntry, "Missing -T/-E in config line: " << line);
			entries.push_back(std::move(entry));
		}
		return entries;
	}

	nvrhi::ShaderType StageToShaderType(const std::string& stage)
	{
		if (stage == "vs") return nvrhi::ShaderType::Vertex;
		if (stage == "ps") return nvrhi::ShaderType::Pixel;
		if (stage == "cs") return nvrhi::ShaderType::Compute;
		FAIL_CHECK("Unknown shader stage: " << stage);
		return nvrhi::ShaderType::None;
	}

	std::vector<Basalt::ShaderDefine> MakeDefines(const CfgEntry& entry, size_t permutationIndex)
	{
		std::vector<Basalt::ShaderDefine> defines;
		size_t stride = 1;
		for (const auto& [name, values] : entry.Axes)
		{
			const size_t valueIndex = (permutationIndex / stride) % values.size();
			defines.push_back({ name, values[valueIndex] });
			stride *= values.size();
		}
		std::sort(defines.begin(), defines.end(),
			[](const Basalt::ShaderDefine& left, const Basalt::ShaderDefine& right) { return left.Name < right.Name; });
		return defines;
	}

	size_t PermutationCount(const CfgEntry& entry)
	{
		size_t count = 1;
		for (const auto& [name, values] : entry.Axes)
		{
			count *= values.size();
		}
		return count;
	}

	// BindingLayoutItem's bitfields make brace aggregation fragile; assign.
	nvrhi::BindingLayoutItem MakeLayoutItem(uint32_t slot, nvrhi::ResourceType type)
	{
		nvrhi::BindingLayoutItem item{};
		item.slot = slot;
		item.type = type;
		item.size = 1;
		return item;
	}

	// Copies <source> into <destination>, replacing any previous content.
	void CopyShaderDirectory(const std::filesystem::path& source, const std::filesystem::path& destination)
	{
		std::error_code code;
		std::filesystem::remove_all(destination, code);
		std::filesystem::create_directories(destination, code);
		std::filesystem::copy(source, destination, std::filesystem::copy_options::recursive, code);
		REQUIRE_MESSAGE(!code, "Cannot stage shader blobs into " << destination << ": " << code.message());
	}

	// One layout per descriptor set (06-Renderer.md section 6.3.6): register
	// spaces 0 and 1 with registerSpaceIsDescriptorSet. Each layout mirrors every
	// register of its set in Common/Bindings.hlsli. Declaring a superset of what
	// any single shader happens to use is allowed and keeps one layout valid for
	// every shader that includes the file; a pipeline layout that omits a
	// descriptor a shader declares is a validation error (the Vulkan validation
	// layer reports it as an undeclared binding).
	nvrhi::BindingLayoutHandle CreateViewLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Vertex | nvrhi::ShaderType::Pixel);
		desc.setRegisterSpaceAndDescriptorSet(0);
		// ViewConstants (b0), ShadowConstants (b1) and ShadowViewConstants (b3).
		// Slot 2 is the push-constant range below, not a constant buffer.
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::VolatileConstantBuffer));
		desc.addItem(MakeLayoutItem(1, nvrhi::ResourceType::VolatileConstantBuffer));
		desc.addItem(MakeLayoutItem(3, nvrhi::ResourceType::VolatileConstantBuffer));
		// Structured buffers: Lights, ClusterLightCounts, ClusterLightIndices,
		// Instances (t0-t3) and ExposureBuffer (t11).
		const uint32_t structuredSlots[] = { 0, 1, 2, 3, 11 };
		for (uint32_t slot : structuredSlots)
		{
			desc.addItem(MakeLayoutItem(slot, nvrhi::ResourceType::StructuredBuffer_SRV));
		}
		// Sampled textures: the shadow maps, the IBL / sky textures and the bloom
		// chain's finest level (t4-t10 and t12).
		for (uint32_t slot = 4; slot <= 10; ++slot)
		{
			desc.addItem(MakeLayoutItem(slot, nvrhi::ResourceType::Texture_SRV));
		}
		desc.addItem(MakeLayoutItem(12, nvrhi::ResourceType::Texture_SRV));
		// Samplers s0-s3.
		for (uint32_t slot = 0; slot <= 3; ++slot)
		{
			desc.addItem(MakeLayoutItem(slot, nvrhi::ResourceType::Sampler));
		}
		// g_Draw push constants (8 bytes). Slot 2, not 0: NVRHI validation maps
		// push constants onto the same (type, space, slot) key as constant
		// buffers, so slot 0 would collide with b0 (06-Renderer.md section 6.3.6).
		desc.addItem(nvrhi::BindingLayoutItem::PushConstants(2, 8));
		return device->createBindingLayout(desc);
	}

	nvrhi::BindingLayoutHandle CreateMaterialLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Vertex | nvrhi::ShaderType::Pixel);
		desc.setRegisterSpaceAndDescriptorSet(1);
		// MaterialConstants (b0).
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::ConstantBuffer));
		// The five material maps (t0-t4) and their samplers (s0-s4).
		for (uint32_t slot = 0; slot <= 4; ++slot)
		{
			desc.addItem(MakeLayoutItem(slot, nvrhi::ResourceType::Texture_SRV));
		}
		for (uint32_t slot = 0; slot <= 4; ++slot)
		{
			desc.addItem(MakeLayoutItem(slot, nvrhi::ResourceType::Sampler));
		}
		return device->createBindingLayout(desc);
	}

	// Present.hlsl is the one graphics shader that does not include
	// Common/Bindings.hlsli: it declares its own set-0 resources (the scene
	// colour texture and a point sampler). Its t0 is a Texture where the view
	// layout's t0 is a StructuredBuffer, so it needs its own layout. (M5.1's
	// PipelineCache will derive layouts from the engine's binding definitions
	// instead of special-casing files.)
	nvrhi::BindingLayoutHandle CreatePresentLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Pixel);
		desc.setRegisterSpaceAndDescriptorSet(0);
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_SRV));
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Sampler));
		return device->createBindingLayout(desc);
	}

	// Editor/ImGui.hlsl is the other graphics shader that declares its own set-0
	// resources: the font atlas at t0 with a linear clamp sampler and the ImGui
	// vertex transform as 16 bytes of push constants (10 section 10.1.5). Neither
	// matches the view layout, so it needs its own.
	nvrhi::BindingLayoutHandle CreateImGuiLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Vertex | nvrhi::ShaderType::Pixel);
		desc.setRegisterSpaceAndDescriptorSet(0);
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_SRV));
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Sampler));
		desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, 16));
		return device->createBindingLayout(desc);
	}

	// Editor/Outline.hlsl declares set 1 of its own: the entity ID buffer at t0 and the
	// selection's mask at t1 (06 section 6.12.3). Neither matches the material layout,
	// so it needs its own, over set 0 of section 6.3.6 which the shared fullscreen
	// vertex stage does not read.
	nvrhi::BindingLayoutHandle CreateOutlineLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Pixel);
		desc.setRegisterSpaceAndDescriptorSet(1);
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_SRV));
		desc.addItem(MakeLayoutItem(1, nvrhi::ResourceType::StructuredBuffer_SRV));
		return device->createBindingLayout(desc);
	}

	// Editor/Icons.hlsl declares set 1 of its own as well: the icon's atlas at t0, the
	// frame's depth at t1 and the sampler that reads the atlas (06 section 6.12.4). The
	// material layout's t0 is a base colour and its s0 a linear sampler, so pairing the
	// icon with it would leave the depth read unbound.
	nvrhi::BindingLayoutHandle CreateIconLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Pixel);
		desc.setRegisterSpaceAndDescriptorSet(1);
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_SRV));
		desc.addItem(MakeLayoutItem(1, nvrhi::ResourceType::Texture_SRV));
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Sampler));
		return device->createBindingLayout(desc);
	}

	// One compute layout for every compute entry in the config that writes a
	// buffer. Each pass shader declares a pass-local cbuffer at b0 and a
	// RWStructuredBuffer<float> at u0; ShaderInteropTest.hlsl instead reads the ten
	// shared interop structs as structured buffers at t0-t9 and writes u0, with no
	// cbuffer. Declaring the union (b0, t0-t9, u0) is a superset every one of those
	// shaders' usage fits. Pipeline creation never binds resources and no pass
	// dispatches with these.
	//
	// The IBL entries need their own layout (CreateIblComputeLayout): ShaderMake
	// numbers every UAV register from one base, so a Texture_UAV at slot 0 and a
	// StructuredBuffer_UAV at slot 0 are the same descriptor binding of the set
	// layout and only one type can be declared there.
	nvrhi::BindingLayoutHandle CreateStubComputeLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Compute);
		desc.setRegisterSpaceAndDescriptorSet(0);
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::ConstantBuffer));
		for (uint32_t slot = 0; slot <= 9; ++slot)
		{
			desc.addItem(MakeLayoutItem(slot, nvrhi::ResourceType::StructuredBuffer_SRV));
		}
		// u0..u3: the cluster pass writes four UAV buffers (ClusterAABBs, the
		// counts, the indices and RendererFeedback), which is the most any compute
		// shader in Shaders.cfg declares. A compute pipeline has to describe every
		// descriptor its stage reads (VUID-VkComputePipelineCreateInfo-layout-07988),
		// and this test never dispatches, so the layout only has to be a superset.
		for (uint32_t slot = 0; slot <= 3; ++slot)
		{
			desc.addItem(MakeLayoutItem(slot, nvrhi::ResourceType::StructuredBuffer_UAV));
		}
		// t0 and u0 as images, and s0: what the IBL shaders declare. A descriptor
		// type in the layout that does not match the shader's own is a VUID of its
		// own (VUID-VkComputePipelineCreateInfo-layout-07990), so the image slots
		// have to be declared as images and not only as structured buffers.
		return device->createBindingLayout(desc);
	}

	// The layout of the two IBL compute shaders of 06-Renderer.md section 6.7.2,
	// which are the only compute entries that write an image: EquirectToCubeCS and
	// CubeDownsampleCS read a Texture2D at t0 through a sampler at s0 and write a
	// RWTexture2DArray at u0, with the shared IblConstants cbuffer at b0. A pipeline
	// has to describe every descriptor its stage declares
	// (VUID-VkComputePipelineCreateInfo-layout-07990), and this test never binds or
	// dispatches, so the types only have to be the ones the shaders declare.
	nvrhi::BindingLayoutHandle CreateIblComputeLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Compute);
		desc.setRegisterSpaceAndDescriptorSet(0);
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::ConstantBuffer)); // b0 IblConstantsBuffer
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_SRV));    // t0 Equirect / SourceFaces
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Sampler));        // s0
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_UAV));    // u0 Faces
		return device->createBindingLayout(desc);
	}

	// The layout of IBL/ShProject.hlsl's ShProjectCS, the one compute entry of
	// 06-Renderer.md section 6.7.4 that samples an image and writes a structured
	// buffer: it reads the radiance cube at t0 through the sampler at s0 and
	// accumulates into PartialSums at u0. Its sibling ShReduceCS does not need it --
	// it reads a StructuredBuffer at t0, which CreateStubComputeLayout already
	// declares -- but the two cannot share a layout, because a descriptor binding
	// has exactly one type in a set layout and a pipeline has to declare the type
	// its own stage declares (VUID-VkComputePipelineCreateInfo-layout-07990).
	// The layout of IBL/BrdfLut.hlsl's BrdfLutCS (06-Renderer.md section 6.7.6),
	// the one IBL entry that neither samples an image nor writes a buffer: a
	// constant buffer and a texture UAV, and nothing else. CreateIblComputeLayout
	// would serve it too -- a pipeline layout may declare more than its stage uses
	// -- but declaring a sampled image and a sampler this entry does not have is
	// how a reader comes to believe it does.
	nvrhi::BindingLayoutHandle CreateBrdfLutLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Compute);
		desc.setRegisterSpaceAndDescriptorSet(0);
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::ConstantBuffer)); // b0 IblConstantsBuffer
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_UAV));    // u0 BrdfLut
		return device->createBindingLayout(desc);
	}

	// Pass 4's two layouts, mirroring Renderer::CreateLayouts: the depth prefilter of
	// 06-Renderer.md section 6.9.2 in one file and the three passes that read its
	// pyramid in the other, so each entry is paired with the layout of its own file.
	// The slot of an item is its HLSL register number, so t0..t3 are 0..3 and u0 is
	// 0: two textures of one type may not share a slot (nvrhi's ProgrammingGuide,
	// "Binding Layouts").
	nvrhi::BindingLayoutHandle CreateGtaoPrefilterLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Compute);
		desc.setRegisterSpaceAndDescriptorSet(0);
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::ConstantBuffer)); // b0 GTAOConstantsBuffer
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_SRV));    // t0 AODepthMips
		desc.addItem(MakeLayoutItem(1, nvrhi::ResourceType::Texture_SRV));    // t1 Depth
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_UAV));    // u0 the level written
		return device->createBindingLayout(desc);
	}

	nvrhi::BindingLayoutHandle CreateGtaoResolveLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Compute);
		desc.setRegisterSpaceAndDescriptorSet(0);
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::ConstantBuffer)); // b0 GTAOConstantsBuffer
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_SRV));    // t0 AODepthMips
		desc.addItem(MakeLayoutItem(1, nvrhi::ResourceType::Texture_SRV));    // t1 Depth
		desc.addItem(MakeLayoutItem(2, nvrhi::ResourceType::Texture_SRV));    // t2 Normals
		desc.addItem(MakeLayoutItem(3, nvrhi::ResourceType::Texture_SRV));    // t3 the AO image read
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_UAV));    // u0 one AO image
		return device->createBindingLayout(desc);
	}

	// Section 6.10.2's two entry points. They differ in the sampled view they read --
	// the downsample's source level, the upsample's finer one -- and both write a level
	// through a typed UAV, so each needs the layout the renderer builds for it.
	nvrhi::BindingLayoutHandle CreateBloomDownsampleLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Compute);
		desc.setRegisterSpaceAndDescriptorSet(0);
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::ConstantBuffer)); // b0 BloomConstants
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_SRV));    // t0 the source level
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Sampler));        // s0 LinearClamp
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_UAV));    // u0 the level below
		return device->createBindingLayout(desc);
	}

	nvrhi::BindingLayoutHandle CreateBloomUpsampleLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Compute);
		desc.setRegisterSpaceAndDescriptorSet(0);
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::ConstantBuffer)); // b0 BloomConstants
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_SRV));    // t0 the finer level
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Sampler));        // s0 LinearClamp
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_UAV));    // u0 the level, read and written
		return device->createBindingLayout(desc);
	}

	// Section 6.10.3's two dispatches. The histogram reads the scene and writes the
	// histogram; the adaptation reads and writes both.
	nvrhi::BindingLayoutHandle CreateExposureHistogramLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Compute);
		desc.setRegisterSpaceAndDescriptorSet(0);
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::ConstantBuffer));       // b0 ExposureConstants
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_SRV));          // t0 the scene colour
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::StructuredBuffer_UAV)); // u0 Histogram
		return device->createBindingLayout(desc);
	}

	nvrhi::BindingLayoutHandle CreateExposureAdaptLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Compute);
		desc.setRegisterSpaceAndDescriptorSet(0);
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::ConstantBuffer));       // b0 ExposureConstants
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::StructuredBuffer_UAV)); // u0 ExposureBuffer
		desc.addItem(MakeLayoutItem(1, nvrhi::ResourceType::StructuredBuffer_UAV)); // u1 Histogram
		return device->createBindingLayout(desc);
	}

	nvrhi::BindingLayoutHandle CreateShProjectLayout(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc desc;
		desc.setVisibility(nvrhi::ShaderType::Compute);
		desc.setRegisterSpaceAndDescriptorSet(0);
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::ConstantBuffer));       // b0 IblConstantsBuffer
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Texture_SRV));          // t0 Radiance
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::Sampler));              // s0 LinearClamp
		desc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::StructuredBuffer_UAV)); // u0 PartialSums
		return device->createBindingLayout(desc);
	}

	// The four vertex attributes of section 6.4.1's Full layout, in its order:
	// POSITION, NORMAL, TEXCOORD0, TANGENT at locations 0..3, which is what
	// NVRHI's numbering by attribute order gives. A graphics pipeline must
	// describe every location its vertex stage reads
	// (VUID-VkGraphicsPipelineCreateInfo-Input-07904), and this test never
	// draws, so the formats and the stride only have to be plausible. A layout
	// that is a superset of what a shader reads is what makes one layout serve
	// every entry in both configs.
	nvrhi::InputLayoutHandle CreateMeshInputLayout(nvrhi::IDevice* device)
	{
		constexpr size_t attributeCount = 4;
		nvrhi::VertexAttributeDesc attributes[attributeCount];
		const nvrhi::Format formats[attributeCount] = { nvrhi::Format::RGB32_FLOAT, nvrhi::Format::RGB32_FLOAT, nvrhi::Format::RG32_FLOAT,
			nvrhi::Format::RGB32_FLOAT };
		const char* names[attributeCount] = { "POSITION", "NORMAL", "TEXCOORD0", "TANGENT" };
		for (size_t index = 0; index < attributeCount; ++index)
		{
			attributes[index].name = names[index];
			attributes[index].format = formats[index];
			attributes[index].offset = 0;
			attributes[index].elementStride = 36;
		}
		return device->createInputLayout(attributes, attributeCount);
	}

	// Section 6.13.3's overlay vertex is the one entry whose four attributes are not
	// the mesh layout's: POSITION, TEXCOORD0, COLOR0 and a *uint* mode. A superset
	// layout cannot describe a uint location as an RGB32_FLOAT one, so this entry
	// gets the layout its shader really uses -- the same treatment Present, ImGui,
	// Icons and Outline get for their binding layouts below.
	nvrhi::InputLayoutHandle CreateTextVertexLayout(nvrhi::IDevice* device, bool withMode)
	{
		constexpr size_t attributeCount = 4;
		nvrhi::VertexAttributeDesc attributes[attributeCount];
		const nvrhi::Format formats[attributeCount] = { nvrhi::Format::RG32_FLOAT, nvrhi::Format::RG32_FLOAT, nvrhi::Format::RGBA32_FLOAT,
			nvrhi::Format::R32_UINT };
		const char* names[attributeCount] = { "POSITION", "TEXCOORD0", "COLOR0", "MODE0" };
		for (size_t index = 0; index < attributeCount; ++index)
		{
			attributes[index].name = names[index];
			attributes[index].format = formats[index];
			attributes[index].offset = 0;
			attributes[index].elementStride = 36;
		}
		if (!withMode)
		{
			// Section 6.13.5's world text is three attributes: its corners are
			// already in world space, so there is no mode to carry.
			nvrhi::VertexAttributeDesc worldText[3];
			worldText[0].name = "POSITION";
			worldText[0].format = nvrhi::Format::RGB32_FLOAT;
			worldText[0].offset = 0;
			worldText[0].elementStride = 36;
			worldText[1].name = "TEXCOORD0";
			worldText[1].format = nvrhi::Format::RG32_FLOAT;
			worldText[1].offset = 0;
			worldText[1].elementStride = 36;
			worldText[2].name = "COLOR0";
			worldText[2].format = nvrhi::Format::RGBA32_FLOAT;
			worldText[2].offset = 0;
			worldText[2].elementStride = 36;
			return device->createInputLayout(worldText, 3);
		}
		return device->createInputLayout(attributes, attributeCount);
	}

	// The complementary graphics stage of the same config file (the pixel stage
	// for a vertex entry and vice versa), or nullptr when the file declares only
	// one graphics stage.
	const CfgEntry* FindPartnerStage(const std::vector<CfgEntry>& entries, const CfgEntry& entry)
	{
		const std::string wanted = entry.Stage == "vs" ? "ps" : "vs";
		for (const CfgEntry& candidate : entries)
		{
			if (candidate.File == entry.File && candidate.Stage == wanted)
			{
				return &candidate;
			}
		}
		return nullptr;
	}

	// Loads every entry and permutation of one config and creates a pipeline for
	// each, as 13-Testing.md section 13.3.2 words it. Entries are expanded with
	// their own -D axes, never a file-wide set: two entries of one file can carry
	// different axes (Shadow.hlsl has ShadowVS with ALPHA_MODE and ShadowMaskPS
	// with none). A graphics pipeline needs both a vertex and a pixel stage, so
	// each graphics entry is paired with its file's complementary stage; a
	// post-processing pixel stage with no vertex stage of its own pairs with the
	// shared fullscreen triangle vertex shader (Common/Fullscreen.hlsl), exactly
	// as the renderer does. <filePrefix> prefixes the ShaderLibrary file key, so
	// the editor entries resolve to engine://Shaders/Editor/... (the runtime file
	// layout); the fullscreen vertex shader always resolves to the engine copy.
	void ResolveAllEntries(nvrhi::IDevice* device, Basalt::ShaderLibrary& library, const std::string& configPath,
		const std::string& filePrefix, const std::string& configName)
	{
		nvrhi::BindingLayoutHandle viewLayout = CreateViewLayout(device);
		nvrhi::BindingLayoutHandle materialLayout = CreateMaterialLayout(device);
		nvrhi::BindingLayoutHandle presentLayout = CreatePresentLayout(device);
		nvrhi::BindingLayoutHandle imguiLayout = CreateImGuiLayout(device);
		nvrhi::BindingLayoutHandle outlineLayout = CreateOutlineLayout(device);
		nvrhi::BindingLayoutHandle iconLayout = CreateIconLayout(device);
		nvrhi::BindingLayoutHandle computeLayout = CreateStubComputeLayout(device);
		nvrhi::BindingLayoutHandle iblComputeLayout = CreateIblComputeLayout(device);
		nvrhi::BindingLayoutHandle shProjectLayout = CreateShProjectLayout(device);
		nvrhi::BindingLayoutHandle brdfLutLayout = CreateBrdfLutLayout(device);
		nvrhi::BindingLayoutHandle gtaoPrefilterLayout = CreateGtaoPrefilterLayout(device);
		nvrhi::BindingLayoutHandle gtaoResolveLayout = CreateGtaoResolveLayout(device);
		nvrhi::BindingLayoutHandle bloomDownsampleLayout = CreateBloomDownsampleLayout(device);
		nvrhi::BindingLayoutHandle bloomUpsampleLayout = CreateBloomUpsampleLayout(device);
		nvrhi::BindingLayoutHandle exposureHistogramLayout = CreateExposureHistogramLayout(device);
		nvrhi::BindingLayoutHandle exposureAdaptLayout = CreateExposureAdaptLayout(device);
		nvrhi::InputLayoutHandle meshInputLayout = CreateMeshInputLayout(device);
		nvrhi::InputLayoutHandle overlayInputLayout = CreateTextVertexLayout(device, true);
		nvrhi::InputLayoutHandle worldTextInputLayout = CreateTextVertexLayout(device, false);

		// The shared fullscreen vertex shader, paired with every post-processing
		// pixel stage that has no vertex stage of its own. It has no permutations,
		// so it is loaded once and reused.
		nvrhi::ShaderHandle fullscreenVS = library.Get("Common/Fullscreen.hlsl", "FullscreenVS", nvrhi::ShaderType::Vertex);
		REQUIRE_MESSAGE(fullscreenVS != nullptr, "Fullscreen vertex shader did not resolve: " << configName);

		const std::vector<CfgEntry> parsed = ParseShaderConfig(configPath);

		for (const CfgEntry& entry : parsed)
		{
			const std::string libraryFile = filePrefix + entry.File;
			const size_t permutationCount = PermutationCount(entry);

			for (size_t permutation = 0; permutation < permutationCount; ++permutation)
			{
				const std::vector<Basalt::ShaderDefine> defines = MakeDefines(entry, permutation);
				std::span<const Basalt::ShaderDefine> defineSpan(defines);
				nvrhi::ShaderHandle shader = library.Get(libraryFile, entry.Entry, StageToShaderType(entry.Stage), defineSpan);
				REQUIRE_MESSAGE(
					shader != nullptr, "Shader entry did not resolve: " << configName << " " << entry.File << " " << entry.Entry);

				if (entry.Stage == "cs")
				{
					nvrhi::ComputePipelineDesc desc;
					desc.CS = shader;
					// What decides is what the entry declares, not the folder. Of the
					// six IBL entries, four write an image through a typed UAV (three
					// through a Texture2DArray and BrdfLutCS through a Texture2D), one --
					// section 6.7.4's ShProjectCS -- samples an image into a structured
					// buffer, and one (ShReduceCS) reads a structured buffer and writes
					// a structured buffer like every other pass in the config.
					if (entry.File == "IBL/BrdfLut.hlsl")
					{
						desc.bindingLayouts.push_back(brdfLutLayout);
					}
					else if (entry.File == "IBL/EquirectToCube.hlsl" || entry.File == "IBL/CubeDownsample.hlsl" ||
						entry.File == "IBL/PrefilterSpecular.hlsl")
					{
						desc.bindingLayouts.push_back(iblComputeLayout);
					}
					else if (entry.File == "GTAO.hlsl")
					{
						desc.bindingLayouts.push_back(gtaoPrefilterLayout);
					}
					else if (entry.File == "GTAOResolve.hlsl")
					{
						desc.bindingLayouts.push_back(gtaoResolveLayout);
					}
					else if (entry.Entry == "BloomDownsampleCS")
					{
						desc.bindingLayouts.push_back(bloomDownsampleLayout);
					}
					else if (entry.Entry == "BloomUpsampleCS")
					{
						desc.bindingLayouts.push_back(bloomUpsampleLayout);
					}
					else if (entry.Entry == "HistogramCS")
					{
						desc.bindingLayouts.push_back(exposureHistogramLayout);
					}
					else if (entry.Entry == "ExposureAdaptCS")
					{
						desc.bindingLayouts.push_back(exposureAdaptLayout);
					}
					else if (entry.Entry == "ShProjectCS")
					{
						desc.bindingLayouts.push_back(shProjectLayout);
					}
					else
					{
						desc.bindingLayouts.push_back(computeLayout);
					}
					CHECK(device->createComputePipeline(desc) != nullptr);
					continue;
				}

				nvrhi::GraphicsPipelineDesc desc;
				if (entry.File == "Present.hlsl")
				{
					// Present.hlsl declares its own set-0 resources instead of
					// including Common/Bindings.hlsli (CreatePresentLayout).
					desc.bindingLayouts.push_back(presentLayout);
				}
				else if (entry.File == "ImGui.hlsl")
				{
					// The editor's ImGui shaders are in the editor config, which
					// this test walks with the engine prefixes (CreateImGuiLayout).
					desc.bindingLayouts.push_back(imguiLayout);
				}
				else if (entry.File == "Icons.hlsl")
				{
					// Section 6.12.4's icon reads its atlas, the frame's depth and a
					// sampler, all of set 1 (CreateIconLayout).
					desc.bindingLayouts.push_back(viewLayout);
					desc.bindingLayouts.push_back(iconLayout);
				}
				else if (entry.File == "Outline.hlsl")
				{
					// Section 6.12.3's outline reads the entity ID buffer and the
					// selection's mask, both of set 1 (CreateOutlineLayout).
					desc.bindingLayouts.push_back(viewLayout);
					desc.bindingLayouts.push_back(outlineLayout);
				}
				else
				{
					desc.bindingLayouts.push_back(viewLayout);
					desc.bindingLayouts.push_back(materialLayout);
				}
				if (entry.File == "Overlay.hlsl")
				{
					desc.inputLayout = overlayInputLayout;
				}
				else if (entry.File == "WorldText.hlsl")
				{
					desc.inputLayout = worldTextInputLayout;
				}
				else
				{
					desc.inputLayout = meshInputLayout;
				}
				// This test only proves the shader forms a pipeline; it never
				// draws. The default depth-stencil state enables depth testing,
				// which would demand a depth attachment the empty framebuffer
				// does not have, so depth/stencil is turned off here.
				desc.renderState.depthStencilState.setDepthTestEnable(false);
				desc.renderState.depthStencilState.setDepthWriteEnable(false);

				const CfgEntry* partner = FindPartnerStage(parsed, entry);
				if (entry.Stage == "vs")
				{
					desc.VS = shader;
					if (partner != nullptr)
					{
						const size_t partnerPermutation = std::min(permutation, PermutationCount(*partner) - 1);
						const std::vector<Basalt::ShaderDefine> partnerDefines = MakeDefines(*partner, partnerPermutation);
						nvrhi::ShaderHandle partnerShader = library.Get(filePrefix + partner->File, partner->Entry,
							StageToShaderType(partner->Stage), std::span<const Basalt::ShaderDefine>(partnerDefines));
						REQUIRE_MESSAGE(partnerShader != nullptr,
							"Partner stage did not resolve: " << configName << " " << partner->File << " " << partner->Entry);
						desc.PS = partnerShader;
					}
				}
				else
				{
					desc.PS = shader;
					if (partner != nullptr)
					{
						const size_t partnerPermutation = std::min(permutation, PermutationCount(*partner) - 1);
						const std::vector<Basalt::ShaderDefine> partnerDefines = MakeDefines(*partner, partnerPermutation);
						nvrhi::ShaderHandle partnerShader = library.Get(filePrefix + partner->File, partner->Entry,
							StageToShaderType(partner->Stage), std::span<const Basalt::ShaderDefine>(partnerDefines));
						REQUIRE_MESSAGE(partnerShader != nullptr,
							"Partner stage did not resolve: " << configName << " " << partner->File << " " << partner->Entry);
						desc.VS = partnerShader;
					}
					else
					{
						// Post-processing stage with no vertex stage of its own:
						// draw it over the shared fullscreen triangle.
						desc.VS = fullscreenVS;
					}
				}

				nvrhi::FramebufferInfo framebuffer;
				CHECK(device->createGraphicsPipeline(desc, framebuffer) != nullptr);
			}
		}
	}
}

TEST_SUITE("Gpu")
{
	TEST_CASE("ShaderLibrary: every Shaders.cfg entry resolves")
	{
		// A miss inside ShaderLibrary logs an error, which TestEnvironment
		// turns into a failure (13-Testing.md section 13.2.1).
		Basalt::Testing::TestEnvironment env;

		Basalt::WindowSpecification windowSpec;
		windowSpec.Title = "ShaderLibraryTest";
		windowSpec.Width = 640;
		windowSpec.Height = 480;
		Basalt::Result<Basalt::Scope<Basalt::Window>> windowResult = Basalt::Window::Create(windowSpec, true);
		REQUIRE(windowResult.IsOk());
		Basalt::Scope<Basalt::Window> window = std::move(windowResult).GetValue();

		Basalt::GraphicsDeviceSpecification deviceSpec;
		deviceSpec.EnableValidation = true;
		Basalt::Result<Basalt::Scope<Basalt::GraphicsDevice>> deviceResult = Basalt::GraphicsDevice::Create(*window, deviceSpec);
		REQUIRE(deviceResult.IsOk());
		Basalt::Scope<Basalt::GraphicsDevice> device = std::move(deviceResult).GetValue();
		nvrhi::IDevice* nvrhiDevice = device->GetDevice();
		REQUIRE(nvrhiDevice != nullptr);

		// ShaderLibrary reads engine://Shaders/..., so stage the built blobs
		// into a temporary tree with exactly that layout and mount it.
		const std::filesystem::path stageRoot = std::filesystem::temp_directory_path() / "BasaltShaderLibraryTests";
		CopyShaderDirectory(BS_TEST_ENGINE_SHADER_BLOB_DIR, stageRoot / "Shaders");
#ifdef BS_TEST_EDITOR_SHADER_BLOB_DIR
		CopyShaderDirectory(BS_TEST_EDITOR_SHADER_BLOB_DIR, stageRoot / "Shaders" / "Editor");
#endif

		Basalt::VirtualFileSystem fileSystem;
		Basalt::Result<void> mountResult = fileSystem.MountDirectory("engine", stageRoot, false);
		REQUIRE(mountResult.IsOk());

		Basalt::ShaderLibrary library(nvrhiDevice, &fileSystem);

		ResolveAllEntries(nvrhiDevice, library, BS_TEST_SHADER_CFG_PATH, "", "engine config");
#ifdef BS_TEST_EDITOR_SHADER_CFG_PATH
		ResolveAllEntries(nvrhiDevice, library, BS_TEST_EDITOR_SHADER_CFG_PATH, "Editor/", "editor config");
#endif

		// The cached-handle path and Reload (06-Renderer.md section 6.3.4).
		const Basalt::ShaderDefine opaqueDefine{ "ALPHA_MODE", 0 };
		nvrhi::ShaderHandle first = library.Get("DepthPrepass.hlsl", "DepthPS", nvrhi::ShaderType::Pixel, std::span(&opaqueDefine, 1));
		nvrhi::ShaderHandle second = library.Get("DepthPrepass.hlsl", "DepthPS", nvrhi::ShaderType::Pixel, std::span(&opaqueDefine, 1));
		CHECK(first != nullptr);
		CHECK(first == second);
		library.Reload();
		nvrhi::ShaderHandle afterReload =
			library.Get("DepthPrepass.hlsl", "DepthPS", nvrhi::ShaderType::Pixel, std::span(&opaqueDefine, 1));
		CHECK(afterReload != nullptr);
		CHECK(afterReload != first);

		device->WaitIdle();
	}
}
