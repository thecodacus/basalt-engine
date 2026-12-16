// TextureGpu, docs/design/06-Renderer.md sections 6.2.11 and 6.4.2.
//
// The GPU side of a Texture2D and of a font atlas: the format map from the
// engine's TextureFormat to nvrhi, and the creation and fill of the texture and
// its mip chain. As for MeshGpu, both entry points are main-thread only.
//
// Samplers are not created here. A sampler is a separate resource shared by
// every texture with the same settings and is bound through SamplerCache
// (06 section 6.3.6), so TextureData carries no sampler state.

#pragma once

#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Renderer/UploadContext.h"

#include <nvrhi/nvrhi.h>

#include <string>

namespace Basalt
{
	class GraphicsDevice;
	class Font;

	// Statics only: the assets own their textures.
	class TextureGpu
	{
	public:
		TextureGpu() = delete;

		// The nvrhi format of an engine TextureFormat, or ErrorCode::
		// UnsupportedFormat for one this build does not map.
		static Result<nvrhi::Format> ToNvrhiFormat(TextureFormat format);

		// Creates the texture and writes `data`'s whole mip chain into it.
		// `debugName` names the texture in a capture. Fails with
		// ErrorCode::ValidationFailed for a size or mip-count mismatch,
		// UnsupportedFormat for an unmapped format and DeviceError when the GPU
		// refuses the texture.
		static Result<nvrhi::TextureHandle> Create(GraphicsDevice& device, const TextureData& data, const std::string& debugName);

		// Uploads the mip chain the asset already carries and stores the handle
		// in it (06 section 6.2.11). The CPU chain stays: the blob codec of
		// 04-AssetSystem.md section 4.6.2 re-exports a loaded texture.
		static Result<void> Upload(GraphicsDevice& device, Texture2D& texture);

		// The same for a font's R8_UNORM signed-distance atlas.
		static Result<void> Upload(GraphicsDevice& device, Font& font);
	};
} // namespace Basalt
