// Prefab, docs/design/04-AssetSystem.md section 4.2.2 and 05-ECS-Scene.md
// section 5.6.
//
// A prefab is the whole .prefab document plus the prefab-local ID of its root
// entity; Scene::InstantiatePrefab turns it into entities.

#pragma once

#include "Basalt/Asset/Asset.h"
#include "Basalt/Core/Assert.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <utility>

namespace Basalt
{
	// The full .prefab document and the prefab-local ID of its root.
	class Prefab : public Asset
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::Prefab; }

		void ReplaceContents(Asset& source) override
		{
			BS_CORE_ASSERT(source.GetAssetType() == AssetType::Prefab, "Prefab::ReplaceContents needs a Prefab");
			const Prefab& other = static_cast<const Prefab&>(source);
			m_Document = other.m_Document;
			m_RootEntity = other.m_RootEntity;
			IncrementVersion();
		}

		[[nodiscard]] static AssetType GetStaticType() { return AssetType::Prefab; }

		[[nodiscard]] const Json::Document& GetDocument() const { return m_Document; }
		[[nodiscard]] UUID GetRootEntity() const { return m_RootEntity; }

		// NOTE (M4.7): the prefab importer fills the document and the root's
		// prefab-local ID.
		void SetData(Json::Document document, UUID rootEntity)
		{
			m_Document = std::move(document);
			m_RootEntity = rootEntity;
		}

	private:
		Json::Document m_Document = Json::Document::object();
		UUID m_RootEntity = UUID(0);
	};
}
