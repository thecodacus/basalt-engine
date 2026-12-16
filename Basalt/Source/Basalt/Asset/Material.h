// Material, docs/design/04-AssetSystem.md section 4.2.2.
//
// A material is parameters plus the renderer's GPU state for those parameters.
// The parameters are the ones a .mat file spells out, and SetParameters clamps
// them to their documented ranges, so a hand-edited file or an agent's write
// can never leave a nonsense value in a shader.

#pragma once

#include "Basalt/Asset/Asset.h"
#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Reflection/EnumTraits.h"
#include "Basalt/Renderer/MaterialRenderData.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>

namespace Basalt
{
	enum class ShadingModel : uint8_t
	{
		Lit = 0,
		Unlit = 1
	};
	BS_REFLECT_ENUM(ShadingModel, "Lit", "Unlit")

	enum class AlphaMode : uint8_t
	{
		Opaque = 0,
		Mask = 1,
		Blend = 2
	};
	BS_REFLECT_ENUM(AlphaMode, "Opaque", "Mask", "Blend")

	// The fields of a .mat file; the JSON key of Alpha is "AlphaMode".
	struct MaterialParameters
	{
		ShadingModel Shading = ShadingModel::Lit;
		glm::vec4 BaseColor{ 1.0f, 1.0f, 1.0f, 1.0f };
		AssetHandle BaseColorMap = AssetHandle(0);
		float Metallic = 0.0f;
		float Roughness = 0.5f;
		AssetHandle MetallicRoughnessMap = AssetHandle(0);
		AssetHandle NormalMap = AssetHandle(0);
		float NormalScale = 1.0f;
		AssetHandle OcclusionMap = AssetHandle(0);
		float OcclusionStrength = 1.0f;
		glm::vec3 Emissive{ 0.0f };
		float EmissiveStrength = 1.0f;
		AssetHandle EmissiveMap = AssetHandle(0);
		AlphaMode Alpha = AlphaMode::Opaque;
		float AlphaCutoff = 0.5f;
		bool DoubleSided = false;
		glm::vec2 UVOffset{ 0.0f };
		glm::vec2 UVScale{ 1.0f, 1.0f };
		float UVRotation = 0.0f;
	};

	// MaterialRenderData (06-Renderer.md section 6.5.1) is defined in
	// Renderer/MaterialRenderData.h: the material owns its GPU state and the
	// renderer only reads it, so the type lives on the renderer's side of the
	// boundary and this header merely includes it.

	class Material : public Asset
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::Material; }

		void ReplaceContents(Asset& source) override
		{
			BS_CORE_ASSERT(source.GetAssetType() == AssetType::Material, "Material::ReplaceContents needs a Material");
			const Material& other = static_cast<const Material&>(source);
			m_Parameters = other.m_Parameters;
			// Section 4.2.2: the render data is dropped, so the renderer builds
			// it again from the new parameters.
			m_RenderData.reset();
			IncrementVersion();
		}

		[[nodiscard]] static AssetType GetStaticType() { return AssetType::Material; }

		[[nodiscard]] const MaterialParameters& GetParameters() const { return m_Parameters; }

		// Clamps every field, logging one Warn per clamped field, and bumps the
		// version so the renderer rebuilds.
		void SetParameters(const MaterialParameters& parameters)
		{
			m_Parameters = parameters;
			ClampField(m_Parameters.Metallic, 0.0f, 1.0f, "Metallic");
			ClampField(m_Parameters.Roughness, 0.0f, 1.0f, "Roughness");
			ClampField(m_Parameters.NormalScale, 0.0f, 10.0f, "NormalScale");
			ClampField(m_Parameters.OcclusionStrength, 0.0f, 1.0f, "OcclusionStrength");
			ClampField(m_Parameters.EmissiveStrength, 0.0f, 1000.0f, "EmissiveStrength");
			ClampField(m_Parameters.AlphaCutoff, 0.0f, 1.0f, "AlphaCutoff");
			ClampField(m_Parameters.UVRotation, -360.0f, 360.0f, "UVRotation");
			ClampField(m_Parameters.BaseColor.r, 0.0f, 1.0f, "BaseColor");
			ClampField(m_Parameters.BaseColor.g, 0.0f, 1.0f, "BaseColor");
			ClampField(m_Parameters.BaseColor.b, 0.0f, 1.0f, "BaseColor");
			ClampField(m_Parameters.BaseColor.a, 0.0f, 1.0f, "BaseColor");
			ClampField(m_Parameters.Emissive.r, 0.0f, 1.0f, "Emissive");
			ClampField(m_Parameters.Emissive.g, 0.0f, 1.0f, "Emissive");
			ClampField(m_Parameters.Emissive.b, 0.0f, 1.0f, "Emissive");
			ClampField(m_Parameters.UVOffset.x, -10000.0f, 10000.0f, "UVOffset");
			ClampField(m_Parameters.UVOffset.y, -10000.0f, 10000.0f, "UVOffset");
			ClampField(m_Parameters.UVScale.x, -10000.0f, 10000.0f, "UVScale");
			ClampField(m_Parameters.UVScale.y, -10000.0f, 10000.0f, "UVScale");
			IncrementVersion();
		}

		// The GPU state of a material belongs to the renderer, which builds and
		// rebuilds it in place (06-Renderer.md section 6.5.1). It is mutable for
		// that reason: a scene holds const Material* (section 6.4.3), and
		// preparing a material for the frame must not have to const_cast one.
		[[nodiscard]] MaterialRenderData* GetRenderData() const { return m_RenderData.get(); }
		void SetRenderData(Scope<MaterialRenderData> renderData) const { m_RenderData = std::move(renderData); }

		// Filled by AssetSerializer and the importers.
		void SetParametersForLoad(const MaterialParameters& parameters) { m_Parameters = parameters; }

	private:
		// One Warn per field that had to be clamped (section 4.2.2).
		static void ClampField(float& value, float minimum, float maximum, const char* name)
		{
			if (value < minimum)
			{
				BS_CORE_WARN_TAG("Asset", "{} clamped from {} to {}", name, value, minimum);
				value = minimum;
			}
			else if (value > maximum)
			{
				BS_CORE_WARN_TAG("Asset", "{} clamped from {} to {}", name, value, maximum);
				value = maximum;
			}
		}

		MaterialParameters m_Parameters;
		mutable Scope<MaterialRenderData> m_RenderData;
	};
}
