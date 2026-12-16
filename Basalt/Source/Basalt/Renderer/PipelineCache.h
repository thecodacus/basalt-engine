// PipelineCache and SamplerCache, docs/design/06-Renderer.md section 6.3.5.
//
// Pipelines and samplers are expensive to create and every pass wants the same
// handful of them, so both are cached by their description. A key is hashed
// field by field and compared with full equality: nvrhi's RenderState has no
// operator== and carries padding, so neither a byte-wise hash nor a memcmp is
// sound here.
//
// Main-thread only (06 section 6.1.6). Creation is lazy; a key that fails to
// create is remembered and not retried until Clear, so a broken permutation
// logs once instead of every frame.

#pragma once

#include "Basalt/Core/Base.h"

#include <nvrhi/nvrhi.h>

#include <array>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Basalt
{
	// Everything that makes one graphics pipeline distinct from another
	// (06 section 6.3.5).
	struct GraphicsPipelineKey
	{
		nvrhi::ShaderHandle VertexShader;
		nvrhi::ShaderHandle PixelShader;
		// Null for the fullscreen passes, which read no vertex buffers.
		nvrhi::InputLayoutHandle InputLayout;
		nvrhi::PrimitiveType Topology = nvrhi::PrimitiveType::TriangleList;
		nvrhi::RenderState State;
		// Set 0 and set 1 (06 section 6.3.6); null where a set is unused.
		std::array<nvrhi::BindingLayoutHandle, 2> BindingLayouts{ nullptr, nullptr };
		// The PositionOnly and Full input layouts of 06 section 6.4.1 are built
		// once by Renderer::Initialize and shared by every pass (06 section
		// 6.14.3: device-lifetime resources live on the Renderer facade).
		nvrhi::FramebufferInfo FramebufferInfo;
	};

	bool operator==(const GraphicsPipelineKey& left, const GraphicsPipelineKey& right);

	// The hash of a key, for the map below. Not stable across runs.
	size_t HashGraphicsPipelineKey(const GraphicsPipelineKey& key);

	// Caches graphics and compute pipelines by their description
	// (06 section 6.3.5).
	class PipelineCache
	{
	public:
		explicit PipelineCache(nvrhi::IDevice* device) : m_Device(device) {}

		PipelineCache(const PipelineCache&) = delete;
		PipelineCache& operator=(const PipelineCache&) = delete;

		// Creates the pipeline on first use and returns the cached handle after
		// that. Null when creation fails, logged once per key.
		nvrhi::GraphicsPipelineHandle GetGraphics(const GraphicsPipelineKey& key);

		// The same for a compute pipeline, keyed by its shader and binding
		// layouts.
		nvrhi::ComputePipelineHandle GetCompute(nvrhi::ShaderHandle shader, std::span<const nvrhi::BindingLayoutHandle> layouts);

		// Drops every cached pipeline. ShaderLibrary::Reload must follow with
		// this (06 section 6.3.4); pipelines are then recreated lazily.
		void Clear();

		[[nodiscard]] size_t GetGraphicsCount() const { return m_Graphics.size(); }
		[[nodiscard]] size_t GetComputeCount() const { return m_Compute.size(); }

	private:
		struct GraphicsEntry
		{
			nvrhi::GraphicsPipelineHandle Pipeline;
			bool FailureLogged = false;
		};

		struct ComputeEntry
		{
			nvrhi::ComputePipelineHandle Pipeline;
			std::vector<nvrhi::BindingLayoutHandle> Layouts;
			bool FailureLogged = false;
		};

		nvrhi::IDevice* m_Device = nullptr;
		// Chained buckets: a key-hash collision must not replace an equal key's
		// entry, so each bucket is searched and the key compared in full.
		std::unordered_map<size_t, std::vector<std::pair<GraphicsPipelineKey, GraphicsEntry>>> m_Graphics;
		std::unordered_map<size_t, std::vector<ComputeEntry>> m_Compute;
	};

	// One sampler per distinct description (06 section 6.3.5). Samplers are
	// shared by every texture with the same settings, so a scene with a hundred
	// linear-repeat textures creates one.
	class SamplerCache
	{
	public:
		explicit SamplerCache(nvrhi::IDevice* device) : m_Device(device) {}

		SamplerCache(const SamplerCache&) = delete;
		SamplerCache& operator=(const SamplerCache&) = delete;

		nvrhi::SamplerHandle Get(const nvrhi::SamplerDesc& description);

		void Clear();

		[[nodiscard]] size_t GetCount() const { return m_Samplers.size(); }

	private:
		struct Entry
		{
			nvrhi::SamplerDesc Description;
			nvrhi::SamplerHandle Sampler;
		};

		nvrhi::IDevice* m_Device = nullptr;
		std::vector<Entry> m_Samplers;
	};
} // namespace Basalt
