#include "Basalt/Renderer/PipelineCache.h"

#include "Basalt/Core/Log.h"

#include <cstring>
#include <type_traits>
#include <utility>

namespace Basalt
{
	namespace
	{
		// FNV-1a, field by field. Every field goes in on its own so a struct's
		// padding never reaches the hash: nvrhi's RasterState has alignment
		// holes around its int and float members, and hashing its bytes would
		// make two equal keys hash differently between builds.
		struct KeyHash
		{
			uint64_t Value = 1469598103934665603ULL;

			void Add(uint64_t value)
			{
				for (int byte = 0; byte < 8; ++byte)
				{
					Value ^= (value >> (byte * 8)) & 0xFFULL;
					Value *= 1099511628211ULL;
				}
			}

			// Enums go in as their underlying value, floats as their bit pattern
			// (so 0.0 and -0.0 stay distinct) and everything else widens.
			template<typename T>
			void Add(T value)
			{
				if constexpr (std::is_enum_v<T>)
				{
					Add(static_cast<uint64_t>(static_cast<std::underlying_type_t<T>>(value)));
				}
				else if constexpr (std::is_floating_point_v<T>)
				{
					static_assert(sizeof(T) == sizeof(uint32_t), "only float32 is hashed");
					uint32_t bits = 0;
					std::memcpy(&bits, &value, sizeof(bits));
					Add(static_cast<uint64_t>(bits));
				}
				else
				{
					Add(static_cast<uint64_t>(value));
				}
			}

			void AddPointer(const void* pointer) { Add(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pointer))); }

			template<typename T, size_t N>
			void AddArray(const std::array<T, N>& values)
			{
				for (const T& value : values)
					Add(value);
			}

			template<typename T, size_t N>
			void AddCArray(const T (&values)[N])
			{
				for (const T& value : values)
					Add(value);
			}

			// Raw bytes, for arrays whose elements hash field by field.
			void AddBytes(const void* bytes, size_t count)
			{
				const auto* source = static_cast<const unsigned char*>(bytes);
				for (size_t index = 0; index < count; ++index)
					Add(static_cast<uint64_t>(source[index]));
			}
		};

		void HashRenderTarget(KeyHash& hash, const nvrhi::BlendState::RenderTarget& target)
		{
			hash.Add(target.blendEnable);
			hash.Add(target.srcBlend);
			hash.Add(target.destBlend);
			hash.Add(target.blendOp);
			hash.Add(target.srcBlendAlpha);
			hash.Add(target.destBlendAlpha);
			hash.Add(target.blendOpAlpha);
			hash.Add(target.colorWriteMask);
		}

		void HashStencil(KeyHash& hash, const nvrhi::DepthStencilState::StencilOpDesc& stencil)
		{
			hash.Add(stencil.failOp);
			hash.Add(stencil.depthFailOp);
			hash.Add(stencil.passOp);
			hash.Add(stencil.stencilFunc);
		}

		void HashRenderState(KeyHash& hash, const nvrhi::RenderState& state)
		{
			hash.Add(state.blendState.alphaToCoverageEnable);
			for (const nvrhi::BlendState::RenderTarget& target : state.blendState.targets)
				HashRenderTarget(hash, target);

			const nvrhi::DepthStencilState& depth = state.depthStencilState;
			hash.Add(depth.depthTestEnable);
			hash.Add(depth.depthWriteEnable);
			hash.Add(depth.depthFunc);
			hash.Add(depth.stencilEnable);
			hash.Add(depth.stencilReadMask);
			hash.Add(depth.stencilWriteMask);
			hash.Add(depth.stencilRefValue);
			hash.Add(depth.dynamicStencilRef);
			HashStencil(hash, depth.frontFaceStencil);
			HashStencil(hash, depth.backFaceStencil);

			const nvrhi::RasterState& raster = state.rasterState;
			hash.Add(raster.fillMode);
			hash.Add(raster.cullMode);
			hash.Add(raster.frontCounterClockwise);
			hash.Add(raster.depthClipEnable);
			hash.Add(raster.scissorEnable);
			hash.Add(raster.multisampleEnable);
			hash.Add(raster.antialiasedLineEnable);
			hash.Add(raster.depthBias);
			hash.Add(raster.depthBiasClamp);
			hash.Add(raster.slopeScaledDepthBias);
			hash.Add(raster.forcedSampleCount);
			hash.Add(raster.programmableSamplePositionsEnable);
			hash.Add(raster.conservativeRasterEnable);
			hash.Add(raster.quadFillEnable);
			hash.AddCArray(raster.samplePositionsX);
			hash.AddCArray(raster.samplePositionsY);

			hash.Add(state.singlePassStereo.enabled);
			hash.Add(state.singlePassStereo.independentViewportMask);
			hash.Add(state.singlePassStereo.renderTargetIndexOffset);
		}

		bool StencilEqual(const nvrhi::DepthStencilState::StencilOpDesc& left, const nvrhi::DepthStencilState::StencilOpDesc& right)
		{
			return left.failOp == right.failOp && left.depthFailOp == right.depthFailOp && left.passOp == right.passOp &&
				left.stencilFunc == right.stencilFunc;
		}

		bool RasterStatesEqual(const nvrhi::RasterState& left, const nvrhi::RasterState& right)
		{
			// nvrhi gives RasterState no operator==, and its sample-position
			// arrays are plain char[16], so the comparison is written out.
			return left.fillMode == right.fillMode && left.cullMode == right.cullMode &&
				left.frontCounterClockwise == right.frontCounterClockwise && left.depthClipEnable == right.depthClipEnable &&
				left.scissorEnable == right.scissorEnable && left.multisampleEnable == right.multisampleEnable &&
				left.antialiasedLineEnable == right.antialiasedLineEnable && left.depthBias == right.depthBias &&
				left.depthBiasClamp == right.depthBiasClamp && left.slopeScaledDepthBias == right.slopeScaledDepthBias &&
				left.forcedSampleCount == right.forcedSampleCount &&
				left.programmableSamplePositionsEnable == right.programmableSamplePositionsEnable &&
				left.conservativeRasterEnable == right.conservativeRasterEnable && left.quadFillEnable == right.quadFillEnable &&
				std::memcmp(left.samplePositionsX, right.samplePositionsX, sizeof(left.samplePositionsX)) == 0 &&
				std::memcmp(left.samplePositionsY, right.samplePositionsY, sizeof(left.samplePositionsY)) == 0;
		}

		bool DepthStencilStatesEqual(const nvrhi::DepthStencilState& left, const nvrhi::DepthStencilState& right)
		{
			return left.depthTestEnable == right.depthTestEnable && left.depthWriteEnable == right.depthWriteEnable &&
				left.depthFunc == right.depthFunc && left.stencilEnable == right.stencilEnable &&
				left.stencilReadMask == right.stencilReadMask && left.stencilWriteMask == right.stencilWriteMask &&
				left.stencilRefValue == right.stencilRefValue && left.dynamicStencilRef == right.dynamicStencilRef &&
				StencilEqual(left.frontFaceStencil, right.frontFaceStencil) && StencilEqual(left.backFaceStencil, right.backFaceStencil);
		}

		bool RenderStatesEqual(const nvrhi::RenderState& left, const nvrhi::RenderState& right)
		{
			bool blendEqual = left.blendState.alphaToCoverageEnable == right.blendState.alphaToCoverageEnable;
			for (size_t index = 0; blendEqual && index < std::size(left.blendState.targets); ++index)
				blendEqual = left.blendState.targets[index] == right.blendState.targets[index];

			return blendEqual && DepthStencilStatesEqual(left.depthStencilState, right.depthStencilState) &&
				RasterStatesEqual(left.rasterState, right.rasterState) && left.singlePassStereo == right.singlePassStereo;
		}

		bool SamplersEqual(const nvrhi::SamplerDesc& left, const nvrhi::SamplerDesc& right)
		{
			return left.borderColor.r == right.borderColor.r && left.borderColor.g == right.borderColor.g &&
				left.borderColor.b == right.borderColor.b && left.borderColor.a == right.borderColor.a &&
				left.maxAnisotropy == right.maxAnisotropy && left.mipBias == right.mipBias && left.minFilter == right.minFilter &&
				left.magFilter == right.magFilter && left.mipFilter == right.mipFilter && left.addressU == right.addressU &&
				left.addressV == right.addressV && left.addressW == right.addressW && left.reductionType == right.reductionType;
		}
	} // namespace

	namespace
	{
		// nvrhi's handles have no operator==, so the pair is compared by pointer.
		bool BindingLayoutsEqual(
			const std::array<nvrhi::BindingLayoutHandle, 2>& left, const std::array<nvrhi::BindingLayoutHandle, 2>& right)
		{
			return left[0].Get() == right[0].Get() && left[1].Get() == right[1].Get();
		}
	} // namespace

	bool operator==(const GraphicsPipelineKey& left, const GraphicsPipelineKey& right)
	{
		return left.VertexShader == right.VertexShader && left.PixelShader == right.PixelShader && left.InputLayout == right.InputLayout &&
			left.Topology == right.Topology && RenderStatesEqual(left.State, right.State) &&
			BindingLayoutsEqual(left.BindingLayouts, right.BindingLayouts) && left.FramebufferInfo == right.FramebufferInfo;
	}

	size_t HashGraphicsPipelineKey(const GraphicsPipelineKey& key)
	{
		KeyHash hash;
		hash.AddPointer(key.VertexShader.Get());
		hash.AddPointer(key.PixelShader.Get());
		hash.AddPointer(key.InputLayout.Get());
		hash.Add(key.Topology);
		HashRenderState(hash, key.State);
		for (const nvrhi::BindingLayoutHandle& layout : key.BindingLayouts)
			hash.AddPointer(layout.Get());
		for (const nvrhi::Format& format : key.FramebufferInfo.colorFormats)
			hash.Add(format);
		hash.Add(key.FramebufferInfo.depthFormat);
		hash.Add(key.FramebufferInfo.sampleCount);
		hash.Add(key.FramebufferInfo.sampleQuality);
		return static_cast<size_t>(hash.Value);
	}

	nvrhi::GraphicsPipelineHandle PipelineCache::GetGraphics(const GraphicsPipelineKey& key)
	{
		auto& bucket = m_Graphics[HashGraphicsPipelineKey(key)];
		for (auto& [cachedKey, entry] : bucket)
		{
			if (cachedKey == key) return entry.Pipeline;
		}

		GraphicsEntry entry;
		// A vertex shader alone is a whole pipeline: the shadow pass of section
		// 6.8.2 draws its Opaque casters with ShadowVS and no pixel shader, into a
		// depth-only framebuffer. A pipeline cache that only built VS+PS pairs would
		// silently refuse it, so the pixel shader is optional here and the framebuffer
		// description in the key is what says whether one is needed.
		if (key.VertexShader)
		{
			nvrhi::GraphicsPipelineDesc description;
			description.primType = key.Topology;
			description.inputLayout = key.InputLayout;
			description.VS = key.VertexShader;
			if (key.PixelShader)
			{
				description.PS = key.PixelShader;
			}
			description.renderState = key.State;
			for (const nvrhi::BindingLayoutHandle& layout : key.BindingLayouts)
				if (layout) description.addBindingLayout(layout.Get());
			entry.Pipeline = m_Device->createGraphicsPipeline(description, key.FramebufferInfo);
		}

		if (!entry.Pipeline && !entry.FailureLogged)
		{
			// Once per key (06 section 6.16): a permutation that cannot compile
			// must not log every frame it is asked for.
			entry.FailureLogged = true;
			BS_CORE_ERROR_TAG("Renderer", "createGraphicsPipeline failed for a pipeline key; it will not be retried");
		}
		bucket.emplace_back(key, std::move(entry));
		return bucket.back().second.Pipeline;
	}

	nvrhi::ComputePipelineHandle PipelineCache::GetCompute(nvrhi::ShaderHandle shader, std::span<const nvrhi::BindingLayoutHandle> layouts)
	{
		KeyHash hash;
		hash.AddPointer(shader.Get());
		for (const nvrhi::BindingLayoutHandle& layout : layouts)
			hash.AddPointer(layout.Get());
		const size_t hashValue = static_cast<size_t>(hash.Value);

		std::vector<ComputeEntry>& bucket = m_Compute[hashValue];
		for (ComputeEntry& entry : bucket)
		{
			if (entry.Layouts.size() == layouts.size())
			{
				bool equal = true;
				for (size_t index = 0; equal && index < layouts.size(); ++index)
					equal = entry.Layouts[index].Get() == layouts[index].Get();
				if (equal) return entry.Pipeline;
			}
		}

		ComputeEntry entry;
		entry.Layouts.assign(layouts.begin(), layouts.end());
		if (shader)
		{
			nvrhi::ComputePipelineDesc description;
			description.CS = shader;
			for (const nvrhi::BindingLayoutHandle& layout : entry.Layouts)
				if (layout) description.addBindingLayout(layout.Get());
			entry.Pipeline = m_Device->createComputePipeline(description);
		}

		if (!entry.Pipeline && !entry.FailureLogged)
		{
			entry.FailureLogged = true;
			BS_CORE_ERROR_TAG("Renderer", "createComputePipeline failed for a compute key; it will not be retried");
		}
		bucket.push_back(std::move(entry));
		return bucket.back().Pipeline;
	}

	void PipelineCache::Clear()
	{
		m_Graphics.clear();
		m_Compute.clear();
	}

	nvrhi::SamplerHandle SamplerCache::Get(const nvrhi::SamplerDesc& description)
	{
		// A handful of distinct samplers exists in a whole session, so the list
		// is scanned rather than hashed: the comparison is exact and the loop is
		// never long.
		for (const Entry& entry : m_Samplers)
		{
			if (SamplersEqual(entry.Description, description)) return entry.Sampler;
		}

		Entry entry;
		entry.Description = description;
		entry.Sampler = m_Device->createSampler(description);
		if (!entry.Sampler)
		{
			BS_CORE_ERROR_TAG("Renderer", "createSampler failed for a sampler description");
			return {};
		}
		m_Samplers.push_back(std::move(entry));
		return m_Samplers.back().Sampler;
	}

	void SamplerCache::Clear()
	{
		m_Samplers.clear();
	}
} // namespace Basalt
