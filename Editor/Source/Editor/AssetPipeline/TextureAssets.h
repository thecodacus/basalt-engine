// The pixels half of the texture importers, docs/design/04-AssetSystem.md
// section 4.4.2: decode an image with stb, and turn it into the `ETEX` chain of
// section 4.6.2 with the box-filtered mip levels built in the space the format
// implies.
//
// The texture importer uses it for a file on disk; the glTF importer uses it for
// the images embedded in a model, with a sampler and a usage the glTF file
// decided instead of the file name and the settings.

#pragma once

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/Result.h"

#include <atomic>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	// How the texels are interpreted, section 4.4.2 step 2.
	enum class TextureUsage : uint8_t
	{
		Auto = 0,
		Color = 1,
		Data = 2,
		NormalMap = 3,
	};

	// Section 4.4.2 step 2: the file stem, lowercased, decides `Auto`.
	[[nodiscard]] TextureUsage ResolveUsageFromName(std::string_view fileStem);

	// The sRGB transfer function of section 4.4.2 step 6, both directions.
	[[nodiscard]] float SrgbToLinear(float value);
	[[nodiscard]] float LinearToSrgb(float linear);

	// What stb decoded: tightly packed RGBA, 8 bits per channel or 16.
	struct DecodedImage
	{
		uint32_t Width = 0;
		uint32_t Height = 0;
		// Rgba8Srgb, Rgba8Unorm or Rgba16Unorm; the caller never chooses by hand.
		TextureFormat Format = TextureFormat::Rgba8Srgb;
		std::vector<uint8_t> Pixels;
	};

	// Decodes `bytes` (PNG or JPEG; stb decides) to RGBA. A 16-bit source stays
	// 16-bit for data and a normal map; colour data is decoded to 8 bits, because
	// section 4.4.1 stores colour as Rgba8Srgb.
	// Fails with UnsupportedFormat when stb cannot read or decode the image.
	[[nodiscard]] Result<DecodedImage> DecodeImage(std::span<const uint8_t> bytes, TextureUsage usage);

	// What BuildTextureBlob needs beyond the pixels.
	struct TextureBuildOptions
	{
		// Section 4.4.1's Texture defaults.
		bool GenerateMips = true;
		uint32_t MaxSize = 4096;
		SamplerSettings Sampler;
		// Polled between mip levels; on true the build returns Cancelled.
		const std::atomic<bool>* CancelRequested = nullptr;
	};

	// The `ETEX` blob of section 4.6.2: `MaxSize` halving, then the chain down to
	// 1x1, every level averaged in the space `usage` implies.
	[[nodiscard]] Result<std::vector<uint8_t>> BuildTextureBlob(
		const DecodedImage& image, TextureUsage usage, const TextureBuildOptions& options);
} // namespace Basalt::Editor
