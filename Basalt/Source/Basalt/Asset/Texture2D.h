// Texture2D, docs/design/04-AssetSystem.md section 4.2.2.
//
// CPU pixel data is not kept after the upload: the GPU texture is the data,
// which is why a texture with no device has its pixels but no texture.

#pragma once

#include "Basalt/Asset/Asset.h"
#include "Basalt/Core/Assert.h"

#include <nvrhi/nvrhi.h>

#include <cstdint>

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

		// NOTE (M4.5): the GPU upload itself lands with the texture importer,
		// which is also where the mipmap chain and the linear-space mip
		// generation come from. Built-in textures carry their CPU description
		// until then.
		void SetTexture(nvrhi::ITexture* texture) { m_Texture = texture; }

	private:
		uint32_t m_Width = 0;
		uint32_t m_Height = 0;
		uint32_t m_MipCount = 1;
		TextureFormat m_Format = TextureFormat::Rgba8Srgb;
		SamplerSettings m_Sampler;
		nvrhi::TextureHandle m_Texture;
	};
}
