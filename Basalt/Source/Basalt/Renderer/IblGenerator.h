// The IBL radiance cube, docs/design/06-Renderer.md section 6.7.2 steps 1 to 3:
// an equirectangular radiance image becomes the radiance cube with its whole mip
// chain, on the GPU.
//
// It lives in the engine rather than in the environment-map importer because it
// is GPU work with no dependency on the asset system, and because the GPU tests
// of 13-Testing.md section 13.3 drive it directly (BasaltTests links Basalt and
// never the editor). The importer calls it from its GPU stage; the runtime never
// does, because an exported game carries the cooked cube.
//
// The dispatches write a six-layer `Texture2DArray` per mip and the generator
// then copies every (mip, face) pair into the cube, because a compute shader can
// only reach one layer of a cube image through a `RWTexture2D` view and this
// nvrhi backend creates no such view (see Basalt/Shaders/IBL/EquirectToCube.hlsl).
// The chain is `RGBA32_FLOAT` end to end: the shaders write through a typed UAV,
// whose declared format is part of its contract (06-Renderer.md section 6.3.9).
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

	// The radiance-cube half of section 6.7.2. `device` and `shaders` are
	// non-owning and must outlive the generator; both are needed at construction
	// only, so a generator can be kept alive across a shader reload.
	class IblGenerator
	{
	public:
		// The mip count of the radiance cube, log2(FaceSize) + 1
		// (06-Renderer.md section 6.7.1). 0 for a size that is not a power of
		// two of at least 8.
		[[nodiscard]] static uint32_t RadianceMipCount(uint32_t faceSize) noexcept;

		IblGenerator(const IblGenerator&) = delete;
		IblGenerator& operator=(const IblGenerator&) = delete;
		IblGenerator(IblGenerator&&) = delete;
		IblGenerator& operator=(IblGenerator&&) = delete;

		IblGenerator(nvrhi::IDevice* device, ShaderLibrary* shaders);
		~IblGenerator();

		// Records section 6.7.2 steps 2 and 3 into `list` and returns the radiance
		// cube: RGBA32_FLOAT, `faceSize` per face, `RadianceMipCount` mips, a
		// shader resource. The caller submits `list` and owns the returned handle.
		//
		// The per-mip arrays the shaders write into are *not* released here: nvrhi
		// frees a texture's memory when its last reference goes, which would be
		// before the caller has executed `list`. They are kept until the next call
		// on this generator, or until it is destroyed.
		//
		// `equirect` is the sanitised source of step 1: RGBA32_FLOAT, 2:1, no mips.
		// Fails with `ImportFailed` when `faceSize` is not a power of two of at
		// least 8, when a resource cannot be created or when the two shaders do
		// not resolve (06-Renderer.md section 6.7.2 errors, section 6.16).
		[[nodiscard]] Result<nvrhi::TextureHandle> GenerateRadianceCube(
			nvrhi::ICommandList& list, nvrhi::TextureHandle equirect, uint32_t faceSize);

	private:
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
	};
} // namespace Basalt
