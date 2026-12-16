// ScriptAsset, docs/design/04-AssetSystem.md section 4.2.2 (the property
// schema of section 4.4.8).
//
// The source text, the property schema the inspector and the RPC surface read,
// and the syntax errors a failed import recorded.

#pragma once

#include "Basalt/Asset/Asset.h"
#include "Basalt/Core/Assert.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Basalt
{
	enum class ScriptPropertyType : uint8_t
	{
		Bool = 0,
		Int,
		Float,
		String,
		Vec2,
		Vec3,
		Vec4,
		Color,
		Quat,
		Enum,
		Entity,
		Prefab,
		Scene,
		Material,
		Mesh,
		Texture,
		AudioClip,
		Font,
		EnvironmentMap
	};

	struct ScriptPropertyDesc
	{
		std::string Name; // a Lua identifier, unique within the script
		ScriptPropertyType Type = ScriptPropertyType::Float;
		Json::Document Default;              // null for Entity and the asset types
		std::optional<double> Min;           // Int and Float only
		std::optional<double> Max;           // Int and Float only
		std::vector<std::string> EnumValues; // Enum only, at least one
		std::string Tooltip;
	};

	struct ScriptError
	{
		uint32_t Line = 0; // 0 when unknown
		std::string Message;
	};

	class ScriptAsset : public Asset
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::Script; }

		void ReplaceContents(Asset& source) override
		{
			BS_CORE_ASSERT(source.GetAssetType() == AssetType::Script, "ScriptAsset::ReplaceContents needs a ScriptAsset");
			const ScriptAsset& other = static_cast<const ScriptAsset&>(source);
			m_Source = other.m_Source;
			m_ChunkName = other.m_ChunkName;
			m_Properties = other.m_Properties;
			m_Errors = other.m_Errors;
			IncrementVersion();
		}

		[[nodiscard]] static AssetType GetStaticType() { return AssetType::Script; }

		[[nodiscard]] const std::string& GetSource() const { return m_Source; }
		[[nodiscard]] const std::string& GetChunkName() const { return m_ChunkName; }
		[[nodiscard]] const std::vector<ScriptPropertyDesc>& GetProperties() const { return m_Properties; }
		[[nodiscard]] const std::vector<ScriptError>& GetErrors() const { return m_Errors; }

		// Empty errors means the script is valid (section 4.2.2).
		[[nodiscard]] bool IsValid() const { return m_Errors.empty(); }

		// NOTE (M4.8): the script importer fills the schema and the errors from
		// a syntax check in a scratch Lua state.
		void SetData(std::string source, std::string chunkName, std::vector<ScriptPropertyDesc> properties, std::vector<ScriptError> errors)
		{
			m_Source = std::move(source);
			m_ChunkName = std::move(chunkName);
			m_Properties = std::move(properties);
			m_Errors = std::move(errors);
		}

	private:
		std::string m_Source;
		std::string m_ChunkName;
		std::vector<ScriptPropertyDesc> m_Properties;
		std::vector<ScriptError> m_Errors;
	};
}
