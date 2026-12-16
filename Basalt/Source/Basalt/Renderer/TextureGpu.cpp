#include "Basalt/Renderer/TextureGpu.h"

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Asset/Font.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/GraphicsDevice.h"

#include <cstddef>
#include <utility>
#include <vector>

namespace Basalt
{
	namespace
	{
		// The size of a mip level: halved with integer division and floored at 1,
		// the same rule Texture2D::GetMipSize uses (04-AssetSystem.md section
		// 4.4.2 step 6).
		std::pair<uint32_t, uint32_t> MipSize(uint32_t width, uint32_t height, uint32_t level)
		{
			for (uint32_t index = 0; index < level; ++index)
			{
				width = width > 1 ? width / 2 : 1;
				height = height > 1 ? height / 2 : 1;
			}
			return { width, height };
		}
	} // namespace

	Result<nvrhi::Format> TextureGpu::ToNvrhiFormat(TextureFormat format)
	{
		switch (format)
		{
			case TextureFormat::Rgba8Srgb:
				return nvrhi::Format::SRGBA8_UNORM;
			case TextureFormat::Rgba8Unorm:
				return nvrhi::Format::RGBA8_UNORM;
			case TextureFormat::Rgba16Unorm:
				return nvrhi::Format::RGBA16_UNORM;
			case TextureFormat::Rgba16Float:
				return nvrhi::Format::RGBA16_FLOAT;
			case TextureFormat::R8Unorm:
				return nvrhi::Format::R8_UNORM;
			default:
				return MakeError(ErrorCode::UnsupportedFormat, "TextureFormat {} has no nvrhi format", static_cast<uint32_t>(format));
		}
	}

	Result<nvrhi::TextureHandle> TextureGpu::Create(GraphicsDevice& device, const TextureData& data, const std::string& debugName)
	{
		const Result<nvrhi::Format> format = ToNvrhiFormat(data.Format);
		if (format.IsError()) return MakeError(format.GetError().Code, "{}", format.GetError().Message);
		if (data.Width == 0 || data.Height == 0)
		{
			return MakeError(ErrorCode::ValidationFailed, "{} is {}x{}", debugName, data.Width, data.Height);
		}
		if (data.Mips.empty()) return MakeError(ErrorCode::ValidationFailed, "{} has no mip levels", debugName);
		if (data.Mips.size() != data.MipCount)
		{
			return MakeError(
				ErrorCode::ValidationFailed, "{} describes {} mips but carries {}", debugName, data.MipCount, data.Mips.size());
		}

		const uint32_t bytesPerTexel = Texture2D::BytesPerTexel(data.Format);
		if (bytesPerTexel == 0)
		{
			return MakeError(ErrorCode::UnsupportedFormat, "{} has an unknown texel format", debugName);
		}
		for (size_t level = 0; level < data.Mips.size(); ++level)
		{
			const auto [width, height] = MipSize(data.Width, data.Height, static_cast<uint32_t>(level));
			const size_t expected = static_cast<size_t>(width) * height * bytesPerTexel;
			if (data.Mips[level].size() != expected)
			{
				return MakeError(ErrorCode::ValidationFailed, "mip {} of {} is {} bytes, expected {} for {}x{}", level, debugName,
					data.Mips[level].size(), expected, width, height);
			}
		}

		nvrhi::TextureDesc description;
		description.width = data.Width;
		description.height = data.Height;
		description.mipLevels = static_cast<uint32_t>(data.Mips.size());
		description.format = format.GetValue();
		description.debugName = debugName;
		// The whole chain is written below and nothing samples the texture before
		// that, so the descriptor carries no initial state; the command list
		// declares the prior state explicitly before the first write.
		nvrhi::TextureHandle texture = device.GetDevice()->createTexture(description);
		if (!texture) return MakeError(ErrorCode::DeviceError, "the GPU refused the texture {}", debugName);

		nvrhi::ICommandList* commandList = device.GetUploadCommandList();
		if (!commandList) return MakeError(ErrorCode::DeviceError, "no upload command list for {}", debugName);
		// NVRHI tracks resource states per command list and a brand new image
		// has no recorded state, so the first write would report "unknown prior
		// state". Declaring Common (the UNDEFINED layout with no access) is what
		// the image really is, and writeTexture below then records a genuine
		// UNDEFINED-to-TRANSFER_DST barrier. Tracking it as CopyDest instead
		// would suppress that first barrier.
		commandList->beginTrackingTextureState(texture.Get(),
			nvrhi::TextureSubresourceSet(0, static_cast<nvrhi::MipLevel>(data.Mips.size()), 0, 1), nvrhi::ResourceStates::Common);
		for (size_t level = 0; level < data.Mips.size(); ++level)
		{
			const auto [width, height] = MipSize(data.Width, data.Height, static_cast<uint32_t>(level));
			const size_t rowPitch = static_cast<size_t>(width) * bytesPerTexel;
			commandList->writeTexture(texture.Get(), 0, static_cast<uint32_t>(level), data.Mips[level].data(), rowPitch);
		}
		device.SubmitUploadCommandList();
		return texture;
	}

	Result<void> TextureGpu::Upload(GraphicsDevice& device, Texture2D& texture)
	{
		TextureData data;
		data.Width = texture.GetWidth();
		data.Height = texture.GetHeight();
		data.MipCount = texture.GetMipCount();
		data.Format = texture.GetFormat();
		data.Mips = texture.GetMips();

		const Result<nvrhi::TextureHandle> created =
			Create(device, data, AssetHandleToString(texture.GetHandle()) + "/" + AssetTypeToString(AssetType::Texture2D));
		if (created.IsError()) return MakeError(created.GetError().Code, "{}", created.GetError().Message);

		texture.SetTexture(created.GetValue().Get());
		return {};
	}

	Result<void> TextureGpu::Upload(GraphicsDevice& device, Font& font)
	{
		// A signed-distance atlas is one R8_UNORM level (04-AssetSystem.md
		// section 4.4.7 step 3); the glyph metrics live on the Font, not here.
		TextureData data;
		data.Width = font.GetAtlasWidth();
		data.Height = font.GetAtlasHeight();
		data.MipCount = 1;
		data.Format = TextureFormat::R8Unorm;
		data.Mips.emplace_back(font.GetAtlasPixels().begin(), font.GetAtlasPixels().end());

		const Result<nvrhi::TextureHandle> created = Create(device, data, AssetHandleToString(font.GetHandle()) + "/Atlas");
		if (created.IsError()) return MakeError(created.GetError().Code, "{}", created.GetError().Message);

		font.SetAtlas(created.GetValue().Get());
		return {};
	}
} // namespace Basalt
