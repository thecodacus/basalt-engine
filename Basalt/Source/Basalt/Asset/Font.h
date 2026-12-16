// Font, docs/design/04-AssetSystem.md section 4.2.2.
//
// A font is a signed-distance atlas plus the metrics and tables needed to lay
// text out; the atlas is R8_UNORM and the glyphs are keyed by code point.

#pragma once

#include "Basalt/Asset/Asset.h"
#include "Basalt/Core/Assert.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <map>
#include <span>
#include <utility>
#include <vector>

namespace Basalt
{
	struct Glyph
	{
		uint32_t Codepoint = 0;
		glm::vec4 AtlasUV{ 0.0f }; // u0, v0, u1, v1 in [0, 1]
		glm::vec2 Size{ 0.0f };    // quad size in pixels at GlyphPixelSize
		glm::vec2 Bearing{ 0.0f }; // pen to quad top-left, pixels, +Y down
		float Advance = 0.0f;      // pen advance, pixels
	};

	class Font : public Asset
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::Font; }

		void ReplaceContents(Asset& source) override
		{
			BS_CORE_ASSERT(source.GetAssetType() == AssetType::Font, "Font::ReplaceContents needs a Font");
			const Font& other = static_cast<const Font&>(source);
			m_GlyphPixelSize = other.m_GlyphPixelSize;
			m_SdfSpread = other.m_SdfSpread;
			m_LineHeight = other.m_LineHeight;
			m_Ascent = other.m_Ascent;
			m_Descent = other.m_Descent;
			m_Glyphs = other.m_Glyphs;
			m_Kerning = other.m_Kerning;
			m_AtlasWidth = other.m_AtlasWidth;
			m_AtlasHeight = other.m_AtlasHeight;
			m_AtlasPixels = other.m_AtlasPixels;
			m_Atlas = other.m_Atlas;
			IncrementVersion();
		}

		[[nodiscard]] static AssetType GetStaticType() { return AssetType::Font; }

		[[nodiscard]] float GetGlyphPixelSize() const { return m_GlyphPixelSize; }
		[[nodiscard]] float GetSdfSpread() const { return m_SdfSpread; }
		[[nodiscard]] float GetLineHeight() const { return m_LineHeight; }
		[[nodiscard]] float GetAscent() const { return m_Ascent; }
		[[nodiscard]] float GetDescent() const { return m_Descent; }

		// Null when the code point is absent; callers fall back to "?".
		[[nodiscard]] const Glyph* GetGlyph(uint32_t codepoint) const
		{
			const auto it = m_Glyphs.find(codepoint);
			return it != m_Glyphs.end() ? &it->second : nullptr;
		}

		// Pixels; 0 when the pair carries no kerning.
		[[nodiscard]] float GetKerning(uint32_t left, uint32_t right) const
		{
			const auto it = m_Kerning.find(KerningKey(left, right));
			return it != m_Kerning.end() ? it->second : 0.0f;
		}

		[[nodiscard]] nvrhi::ITexture* GetAtlas() const { return m_Atlas; }

		// The atlas the import produced: R8_UNORM, one byte per texel,
		// `GetAtlasWidth()` bytes per row, top row first (04-AssetSystem.md
		// section 4.4.7 step 3 stores no vertical flip).
		//
		// NOTE (M5.1): the upload goes through the upload context of
		// 06-Renderer.md section 6.2.11, so the bytes stay on the CPU side until
		// then and `GetAtlas()` is null even with a device.
		void SetAtlasPixels(uint32_t width, uint32_t height, std::vector<uint8_t> pixels)
		{
			m_AtlasWidth = width;
			m_AtlasHeight = height;
			m_AtlasPixels = std::move(pixels);
		}

		[[nodiscard]] uint32_t GetAtlasWidth() const { return m_AtlasWidth; }
		[[nodiscard]] uint32_t GetAtlasHeight() const { return m_AtlasHeight; }
		[[nodiscard]] std::span<const uint8_t> GetAtlasPixels() const { return m_AtlasPixels; }

		// The whole tables. The blob codec of section 4.6.2 and the inspector
		// need all of them; a lookup is `GetGlyph`.
		[[nodiscard]] const std::map<uint32_t, Glyph>& GetGlyphs() const { return m_Glyphs; }
		// Keyed by (left << 32) | right, as section 4.2.2 spells it.
		[[nodiscard]] const std::map<uint64_t, float>& GetKerning() const { return m_Kerning; }

		void SetMetrics(float glyphPixelSize, float sdfSpread, float lineHeight, float ascent, float descent)
		{
			m_GlyphPixelSize = glyphPixelSize;
			m_SdfSpread = sdfSpread;
			m_LineHeight = lineHeight;
			m_Ascent = ascent;
			m_Descent = descent;
		}
		void SetGlyphs(std::map<uint32_t, Glyph> glyphs, std::map<uint64_t, float> kerning)
		{
			m_Glyphs = std::move(glyphs);
			m_Kerning = std::move(kerning);
		}
		void SetAtlas(nvrhi::ITexture* atlas) { m_Atlas = atlas; }

	private:
		// Section 4.2.2: kerning is keyed by (left << 32) | right.
		static uint64_t KerningKey(uint32_t left, uint32_t right) { return (static_cast<uint64_t>(left) << 32) | right; }

		float m_GlyphPixelSize = 48.0f;
		float m_SdfSpread = 8.0f;
		float m_LineHeight = 0.0f;
		float m_Ascent = 0.0f;
		float m_Descent = 0.0f;
		std::map<uint32_t, Glyph> m_Glyphs;
		std::map<uint64_t, float> m_Kerning;
		uint32_t m_AtlasWidth = 0;
		uint32_t m_AtlasHeight = 0;
		std::vector<uint8_t> m_AtlasPixels;
		nvrhi::TextureHandle m_Atlas;
	};
}
