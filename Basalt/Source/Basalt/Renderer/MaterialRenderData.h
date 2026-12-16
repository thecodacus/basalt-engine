// MaterialRenderData and the material-to-shader constant builders,
// docs/design/06-Renderer.md section 6.5.1 and section 6.3.7.
//
// MaterialRenderData is the renderer's GPU state for one material: the constant
// buffer holding MaterialConstants, the set-1 binding set and the versions each
// piece was built at. The material owns it and rebuilds it when its own version
// or a bound texture's version changes; the renderer only reads it.
//
// The builders here are pure functions of MaterialParameters, so they are unit
// tested without a GPU.
// NOTE (M5.5): PrepareMaterial, which creates the constant buffer and the set-1
// binding set, lands with the first pass that binds set 1.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Renderer/ShaderInterop.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <array>
#include <cstdint>

namespace Basalt
{
	// Both live in Basalt; only pointers are stored here, so the full types stay
	// out of this header.
	class Texture2D;
	struct MaterialParameters;
	// The material state a graphics pipeline is built for (06 section 6.5.1).
	// AlphaMode holds 0 Opaque, 1 Mask, 2 Blend, matching MaterialConstants'
	// Flags bits 2-3, so the two never disagree.
	struct MaterialPipelineFlags
	{
		uint32_t AlphaMode : 2 = 0;
		uint32_t Unlit : 1 = 0;
		uint32_t DoubleSided : 1 = 0;
	};

	struct MaterialRenderData
	{
		// MaterialConstants, 96 B, static (not volatile),
		// initialState = ConstantBuffer (06 section 6.5.1).
		nvrhi::BufferHandle ConstantBuffer;
		// Set 1 (06 section 6.3.6): the per-material textures.
		nvrhi::BindingSetHandle BindingSet;
		// Non-owning: the resolved textures bound in t0..t4, built-ins when a map
		// is absent (04 section 4.8). Kept so the renderer can rebind without
		// resolving again.
		std::array<const Texture2D*, 5> Textures{ nullptr, nullptr, nullptr, nullptr, nullptr };
		// Asset::GetVersion() of each bound texture when the binding set was
		// built; a mismatch means the texture hot-reloaded.
		std::array<uint32_t, 5> TextureVersions{ 0, 0, 0, 0, 0 };
		// Material::GetVersion() when the data was built.
		uint32_t MaterialVersion = 0;
		MaterialPipelineFlags PipelineFlags{};
	};

	// The 3x3 UV transform T x R x S exactly as KHR_texture_transform defines
	// it (06 section 6.3.7, section 6.19): scale first, then rotate, then
	// translate. glm matrices are column-major, so the columns below are the
	// matrix's columns.
	[[nodiscard]] glm::mat3 BuildUVTransform(const glm::vec2& offset, float rotationRadians, const glm::vec2& scale);

	// Fills the 96-byte MaterialConstants of 06 section 6.3.7 from a material's
	// parameters: the scalar factors, Flags (bit 0 Unlit, bit 1 DoubleSided,
	// bits 2-3 AlphaMode) and the two UV transform rows.
	[[nodiscard]] MaterialConstants BuildMaterialConstants(const MaterialParameters& parameters);
} // namespace Basalt
