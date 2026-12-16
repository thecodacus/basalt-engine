// SceneAsset, docs/design/04-AssetSystem.md section 4.2.2 and 05-ECS-Scene.md
// section 5.5.
//
// A scene asset is the whole .scene document; SceneSerializer turns it into a
// Scene on load.

#pragma once

#include "Basalt/Asset/Asset.h"
#include "Basalt/Core/Assert.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <utility>

namespace Basalt
{
	class SceneAsset : public Asset
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::Scene; }

		void ReplaceContents(Asset& source) override
		{
			BS_CORE_ASSERT(source.GetAssetType() == AssetType::Scene, "SceneAsset::ReplaceContents needs a SceneAsset");
			const SceneAsset& other = static_cast<const SceneAsset&>(source);
			m_Document = other.m_Document;
			IncrementVersion();
		}

		[[nodiscard]] static AssetType GetStaticType() { return AssetType::Scene; }

		[[nodiscard]] const Json::Document& GetDocument() const { return m_Document; }

		// NOTE (M4.7): the scene importer fills the document; SceneSerializer
		// turns it into a Scene on load.
		void SetData(Json::Document document) { m_Document = std::move(document); }

	private:
		Json::Document m_Document = Json::Document::object();
	};
}
