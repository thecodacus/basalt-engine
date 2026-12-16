// Texture2D, docs/design/04-AssetSystem.md section 4.2.2.
//
// The mip chain is kept on the CPU as well as on the GPU: the asset pipeline
// re-serialises and re-packages from it (04 section 4.9), and hot reload
// re-uploads from it. TextureGpu::Upload
// (06-Renderer.md section 6.4.7) creates the GPU texture; a texture loaded
// with no device keeps its pixels and has no texture.

#pragma once

#include "Basalt/Asset/Asset.h"
#include "Basalt/Core/Assert.h"

#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace Basalt
{
	enum class TextureFormat : uint32_t
	{
		Rgba8Srgb = 1,   // colour data from 8-bit sources
		Rgba8Unorm = 2,  // non-colour data from 8-bit sources
		Rgba16Unorm = 3, // non-colour data from 16-bit PNG sources
		Rgba16Float = 4, // reserved for HDR 2D textures
		R8Unorm = 5      // font SDF atlases
	};

	enum class TextureFilter : uint8_t
	{
		Nearest = 0,
		Linear = 1,
		Anisotropic = 2
	};

	enum class TextureWrap : uint8_t
	{
		Repeat = 0,
		ClampToEdge = 1,
		MirroredRepeat = 2
	};

	struct SamplerSettings
	{
		TextureFilter Filter = TextureFilter::Anisotropic;
		uint8_t MaxAnisotropy = 8; // 1-16; only read when Filter is Anisotropic
		TextureWrap WrapU = TextureWrap::Repeat;
		TextureWrap WrapV = TextureWrap::Repeat;
	};

	class Texture2D : public Asset
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::Texture2D; }

		void ReplaceContents(Asset& source) override
		{
			BS_CORE_ASSERT(source.GetAssetType() == AssetType::Texture2D, "Texture2D::ReplaceContents needs a Texture2D");
			Asset& other = source;
			m_Width = static_cast<const Texture2D&>(other).m_Width;
			m_Height = static_cast<const Texture2D&>(other).m_Height;
			m_MipCount = static_cast<const Texture2D&>(other).m_MipCount;
			m_Format = static_cast<const Texture2D&>(other).m_Format;
			m_Sampler = static_cast<const Texture2D&>(other).m_Sampler;
			m_Texture = static_cast<const Texture2D&>(other).m_Texture;
			m_Mips = static_cast<const Texture2D&>(other).m_Mips;
			IncrementVersion();
		}

		[[nodiscard]] static AssetType GetStaticType() { return AssetType::Texture2D; }

		[[nodiscard]] uint32_t GetWidth() const { return m_Width; }
		[[nodiscard]] uint32_t GetHeight() const { return m_Height; }
		[[nodiscard]] uint32_t GetMipCount() const { return m_MipCount; }
		[[nodiscard]] TextureFormat GetFormat() const { return m_Format; }
		[[nodiscard]] const SamplerSettings& GetSamplerSettings() const { return m_Sampler; }

		// Null until the pixels are uploaded (section 4.2.2).
		[[nodiscard]] nvrhi::ITexture* GetTexture() const { return m_Texture; }

		// Filled by AssetSerializer and the importers, and by BuiltinAssets for
		// the built-in textures.
		void SetPixels(uint32_t width, uint32_t height, TextureFormat format, uint32_t mipCount, const SamplerSettings& sampler)
		{
			m_Width = width;
			m_Height = height;
			m_Format = format;
			m_MipCount = mipCount;
			m_Sampler = sampler;
		}

		// NOTE (M4.5): the GPU upload itself lands with the upload context of
		// 06-Renderer.md section 6.2.11 (M5.1), which is also where the mipmap
		// chain and the linear-space mip generation come from. Built-in textures
		// carry their CPU description until then.
		void SetTexture(nvrhi::ITexture* texture) { m_Texture = texture; }

		// The mip chain the import produced: mip 0 first, each level tightly
		// packed, top to bottom (04-AssetSystem.md section 4.4.2 step 3: no
		// vertical flip).
		void SetMips(std::vector<std::vector<uint8_t>> mips)
		{
			m_Mips = std::move(mips);
			if (!m_Mips.empty()) m_MipCount = static_cast<uint32_t>(m_Mips.size());
		}

		// Empty until the pixels arrive; a texture with no device keeps them for
		// its whole life.
		[[nodiscard]] std::span<const uint8_t> GetMip(uint32_t level) const
		{
			return level < m_Mips.size() ? std::span<const uint8_t>(m_Mips[level]) : std::span<const uint8_t>{};
		}

		[[nodiscard]] const std::vector<std::vector<uint8_t>>& GetMips() const { return m_Mips; }

		// Bytes per texel of the format; 0 for a format this build does not
		// know, which is what makes a size check refuse the blob instead of
		// reading past it.
		[[nodiscard]] static uint32_t BytesPerTexel(TextureFormat format)
		{
			switch (format)
			{
				case TextureFormat::Rgba8Srgb:
				case TextureFormat::Rgba8Unorm:
					return 4;
				case TextureFormat::R8Unorm:
					return 1;
				case TextureFormat::Rgba16Unorm:
				case TextureFormat::Rgba16Float:
					return 8;
				default:
					return 0;
			}
		}

		// The size of level `level`, halved with integer division and floored
		// at 1 (04-AssetSystem.md section 4.4.2 step 6).
		[[nodiscard]] std::pair<uint32_t, uint32_t> GetMipSize(uint32_t level) const
		{
			uint32_t width = m_Width;
			uint32_t height = m_Height;
			for (uint32_t index = 0; index < level; ++index)
			{
				width = width > 1 ? width / 2 : 1;
				height = height > 1 ? height / 2 : 1;
			}
			return { width, height };
		}

	private:
		// Section 4.4.2's mip chain, kept until the upload context of
		// 06-Renderer.md section 6.2.11 takes the pixels to the GPU (M5.1).
		std::vector<std::vector<uint8_t>> m_Mips;
		uint32_t m_Width = 0;
		uint32_t m_Height = 0;
		uint32_t m_MipCount = 1;
		TextureFormat m_Format = TextureFormat::Rgba8Srgb;
		SamplerSettings m_Sampler;
		nvrhi::TextureHandle m_Texture;
	};
}
