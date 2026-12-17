// The BRDF / DFG lookup table of docs/design/06-Renderer.md section 6.7.6: one
// 256 x 256 RGBA16_FLOAT image of the two split-sum integrals, generated once at
// startup and sampled by every specular pixel (06-Renderer.md section 6.5.5).
//
// It is a generator rather than part of IblGenerator because it has nothing to do
// with an environment map: it depends on no asset, runs before any project is
// loaded and is the same table on every device. The GPU tests of
// 13-Testing.md section 13.3.2 drive it directly, for the same reason they drive
// IblGenerator.
//
// Main-thread only, like everything else that touches nvrhi (06-Renderer.md
// section 6.1.6).

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <memory>

namespace Basalt
{
	class ShaderLibrary;

	class BrdfLutGenerator
	{
	public:
		// The table's edge in texels (06-Renderer.md section 6.7.6).
		static constexpr uint32_t Size = 256u;
		// Importance samples per texel, the same count the prefilter uses.
		static constexpr uint32_t SampleCount = 1024u;

		BrdfLutGenerator(const BrdfLutGenerator&) = delete;
		BrdfLutGenerator& operator=(const BrdfLutGenerator&) = delete;
		BrdfLutGenerator(BrdfLutGenerator&&) = delete;
		BrdfLutGenerator& operator=(BrdfLutGenerator&&) = delete;

		BrdfLutGenerator(nvrhi::IDevice* device, ShaderLibrary* shaders);
		~BrdfLutGenerator();

		// Records the dispatch into `list` and returns the table: Size x Size,
		// RGBA16_FLOAT, one mip, a shader resource and a UAV. The caller submits
		// `list` and owns the returned handle.
		//
		// Fails with `ImportFailed` when the shader does not resolve or the image
		// cannot be created (06-Renderer.md section 6.16).
		[[nodiscard]] Result<nvrhi::TextureHandle> Generate(nvrhi::ICommandList& list);

	private:
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
	};
} // namespace Basalt
