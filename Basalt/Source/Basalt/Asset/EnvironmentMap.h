// EnvironmentMap, docs/design/04-AssetSystem.md section 4.2.2.
//
// The radiance and prefiltered cube maps and the SH9 irradiance are produced
// by the renderer's IBL pass at import time (06-Renderer.md section 6.7); the
// asset only holds them.

#pragma once

#include "Basalt/Asset/Asset.h"
#include "Basalt/Core/Assert.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <array>
#include <cstdint>

namespace Basalt
{
	class EnvironmentMap : public Asset
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::EnvironmentMap; }

		void ReplaceContents(Asset& source) override
		{
			BS_CORE_ASSERT(source.GetAssetType() == AssetType::EnvironmentMap, "EnvironmentMap::ReplaceContents needs an EnvironmentMap");
			const EnvironmentMap& other = static_cast<const EnvironmentMap&>(source);
			m_RadianceSize = other.m_RadianceSize;
			m_PrefilteredSize = other.m_PrefilteredSize;
			m_SH9 = other.m_SH9;
			m_RadianceCube = other.m_RadianceCube;
			m_PrefilteredCube = other.m_PrefilteredCube;
			IncrementVersion();
		}

		[[nodiscard]] static AssetType GetStaticType() { return AssetType::EnvironmentMap; }

		// Exactly log2(R) + 1 and log2(P) - 2 (section 4.2.2), so the renderer
		// can index the mip chain without asking.
		[[nodiscard]] uint32_t GetRadianceSize() const { return m_RadianceSize; }
		[[nodiscard]] uint32_t GetPrefilteredSize() const { return m_PrefilteredSize; }
		[[nodiscard]] uint32_t GetRadianceMipCount() const { return m_RadianceSize > 0 ? Log2(m_RadianceSize) + 1 : 0; }
		[[nodiscard]] uint32_t GetPrefilteredMipCount() const { return m_PrefilteredSize > 0 ? Log2(m_PrefilteredSize) - 2 : 0; }
		[[nodiscard]] const std::array<glm::vec3, 9>& GetSH9() const { return m_SH9; }
		[[nodiscard]] nvrhi::ITexture* GetRadianceCube() const { return m_RadianceCube; }
		[[nodiscard]] nvrhi::ITexture* GetPrefilteredCube() const { return m_PrefilteredCube; }

		// True once the IBL pass (06-Renderer.md section 6.7) has filled the two cube
		// maps. An environment map that only carries its sizes -- the built-in default
		// sky until something can cook it -- has nothing to sample: frame setup then
		// treats the sky light as having no environment at all, instead of drawing a
		// skybox of whatever an unbound sampler happens to return. NOTE: section
		// 4.2.2 lists no such predicate; the EENV codec's two size accessors above
		// are the same kind of addition.
		[[nodiscard]] bool HasCubeData() const { return m_RadianceCube != nullptr && m_PrefilteredCube != nullptr; }

		// NOTE (M4.6): the sizes are set by the environment-map importer, which
		// also fills SH9 and the two cube maps through the renderer's IBL pass.
		// The EENV codec of 04-AssetSystem.md section 4.6.2 reads them back
		// through GetRadianceSize and GetPrefilteredSize, which is why the two
		// accessors exist even though section 4.2.2 lists no getter for them.
		void SetSizes(uint32_t radianceSize, uint32_t prefilteredSize)
		{
			m_RadianceSize = radianceSize;
			m_PrefilteredSize = prefilteredSize;
		}
		void SetSH9(const std::array<glm::vec3, 9>& coefficients) { m_SH9 = coefficients; }
		void SetCubes(nvrhi::ITexture* radiance, nvrhi::ITexture* prefiltered)
		{
			m_RadianceCube = radiance;
			m_PrefilteredCube = prefiltered;
		}

	private:
		static uint32_t Log2(uint32_t value)
		{
			uint32_t exponent = 0;
			while (value > 1u)
			{
				value >>= 1;
				++exponent;
			}
			return exponent;
		}

		uint32_t m_RadianceSize = 0;
		uint32_t m_PrefilteredSize = 0;
		std::array<glm::vec3, 9> m_SH9{};
		nvrhi::TextureHandle m_RadianceCube;
		nvrhi::TextureHandle m_PrefilteredCube;
	};
}
