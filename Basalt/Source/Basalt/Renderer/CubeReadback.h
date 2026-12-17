// The CPU readback of docs/design/06-Renderer.md section 6.7.2 step 6: a cube
// the IBL passes just produced becomes the bytes of the EENV blob
// (04-AssetSystem.md section 4.6.2).
//
// It lives here rather than in the environment-map importer for the same reason
// IblGenerator does -- it is GPU work with no dependency on the asset system --
// and because two callers need it: the importer's GPU stage, which has just
// generated the cubes, and AssetSerializer::Serialize, which has an asset whose
// cubes exist only on the GPU. The spherical-harmonic coefficients need none of
// this; section 6.7.2 makes that buffer CPU readable and it is 144 bytes.
//
// The conversion to binary16 happens on the CPU. A blob is cached derived data
// (04-AssetSystem.md section 4.5) that is built on one machine and loaded on
// another, so its bytes must not depend on which driver did the conversion.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;

	// Reads a cube's mip chain into host memory as RGBA16_FLOAT, laid out the way
	// the EENV blob wants it: for each mip from 0 to `mipCount` - 1, for each face
	// in CubeFace order -- which is both the blob's order and the order Vulkan
	// numbers cube layers -- `size` squared times 8 bytes, where `size` is the
	// face size of that mip.
	//
	// `cube` must be a cube of six faces with at least `mipCount` mip levels, in
	// RGBA16_FLOAT or RGBA32_FLOAT. A RGBA16_FLOAT source is copied through
	// unchanged; a RGBA32_FLOAT source -- what IblGenerator produces -- is
	// rounded to binary16 with round-to-nearest-even (Math/Half.h).
	//
	// This blocks. It records the copies, submits them, waits for the GPU and maps
	// the staging buffers, one face at a time so that the peak is a single face's
	// mip chain rather than the whole cube. Section 6.7.2 step 6 allows the wait
	// because an import is not a per-frame operation; nothing on the render loop
	// may call this.
	//
	// Fails with `InvalidArgument` for a null device or cube, a texture that is
	// not a six-face cube, a format outside the two above or a `mipCount` the
	// cube does not have, and with `OutOfMemory` when a staging buffer cannot be
	// created (04-AssetSystem.md section 4.4's out-of-GPU-memory case).
	[[nodiscard]] Result<std::vector<uint8_t>> ReadCubeRgba16(GraphicsDevice* device, nvrhi::ITexture* cube, uint32_t mipCount);
} // namespace Basalt
