// The GPU import stage of docs/design/04-AssetSystem.md section 4.4.3: a
// sanitised equirectangular radiance image becomes the `EENV` blob
// (section 4.6.2) that section 4.2.2's EnvironmentMap is stored as.
//
// It lives in the engine rather than inside EnvironmentMapImporter for the same
// reason Renderer/IblGenerator.h does. The environment map's GPU stage is the
// only import that produces a blob no CPU can compute, and BasaltEditorTests has
// no Vulkan device (13-Testing.md section 13.2.3), so a stage that lived in the
// editor could not be tested at all. Here the GPU tests of section 13.3.2 drive
// the whole path -- image, cubes, spherical harmonics, blob, decode -- and the
// editor's stage is a call.
//
// Main-thread only, like everything that touches nvrhi (06-Renderer.md section
// 6.1.6): the importer runs it on the main thread after its CPU part
// (04-AssetSystem.md section 4.4 step 4), and it blocks.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <cstdint>
#include <span>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;
	class ShaderLibrary;

	// The CPU stage's output (04-AssetSystem.md section 4.4.3): the decoded,
	// 2:1, firefly-clamped image, three floats per texel in 0..1 rows top to
	// bottom, so UV (0,0) is the top-left texel. Section 6.7.2 step 1's convention
	// is the same one: v = 0 is straight up and the image's centre faces world
	// -Z.
	struct RadianceImage
	{
		uint32_t Width = 0;
		uint32_t Height = 0;
		// `Width * Height * 3` floats.
		std::span<const float> Rgb;
	};

	// Section 4.4.3's GpuStage as a function: upload `image` as RGBA32_FLOAT, run
	// the processing steps of 06-Renderer.md section 6.7 at the two sizes, read
	// both cube mip chains and the SH9 buffer back, and pack the result into an
	// `EENV` blob.
	//
	// `radianceFaceSize` and `prefilteredFaceSize` are section 4.2.2's
	// RadianceSize and PrefilteredSize; the blob records them and the loader
	// checks them against the mip counts, so a size whose mip count is zero -- not
	// a power of two, or smaller than the chains need -- fails here rather than
	// producing a blob nothing can read.
	//
	// `device` and `shaders` are non-owning. Fails with `InvalidArgument` for an
	// image that is not 2:1 or has no texels, for sizes section 6.7.1 rejects, for
	// a null device or a device with no nvrhi device, with `ImportFailed` when the
	// shaders do not resolve or the generator fails, with `OutOfMemory` when a
	// resource or a staging buffer cannot be created, and with the codec's own
	// errors when the blob cannot be written.
	[[nodiscard]] Result<std::vector<uint8_t>> CookEnvironmentMapBlob(GraphicsDevice& device, ShaderLibrary& shaders,
		const RadianceImage& image, uint32_t radianceFaceSize, uint32_t prefilteredFaceSize);
} // namespace Basalt
