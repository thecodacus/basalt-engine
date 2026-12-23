// Editor/Source/Editor/Commands/AssetCommands.h: the JSON asset edits the editor can undo.

#include "AssetCommands.h"

#include "../AssetPipeline/EditorAssetManager.h"
#include "../EditorContext.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Scene/PrefabSystem.h"

#include <string>
#include <utility>

namespace Basalt::Editor
{
	SetAssetDataCommand::SetAssetDataCommand(
		const AssetHandle asset, std::string assetsRelativePath, Json::Document oldData, Json::Document newData)
		: m_Asset(asset),
		  m_Path(std::move(assetsRelativePath)),
		  m_OldData(std::move(oldData)),
		  m_NewData(std::move(newData))
	{
	}

	Result<void> SetAssetDataCommand::Write(const Json::Document& document, EditorContext& context) const
	{
		EditorAssetManager* assets = context.GetAssetManager();
		if (assets == nullptr) return MakeError(ErrorCode::InvalidState, "no project is open");

		// `SetAssetData` writes the file atomically and reloads the asset in place, so the
		// undo of a reload is a reload and not a restart.
		const Result<void> written = assets->SetAssetData(m_Asset, document);
		if (written.IsError()) return written;

		// Section 10.4.2's "prefabs propagate": a prefab's document is where every instance
		// of it in the edit scene reads the fields it has not overridden, so writing one
		// changes those instances even though the scene is not what was edited. Undo runs
		// the same path with the old document, which is what makes the pair symmetric --
		// neither half records the propagation, because both derive it from the document
		// they write.
		const AssetMetadata* metadata = assets->GetMetadata(m_Asset);
		if (metadata == nullptr || metadata->Type != AssetType::Prefab) return {};

		Scene* scene = context.GetEditScene();
		if (scene == nullptr) return {};
		const int instances = PrefabSystem::Propagate(*scene, *assets, m_Asset);
		if (instances > 0)
		{
			BS_CORE_INFO_TAG("Editor", "Propagated '{}' into {} instance(s)", metadata->Path, instances);
		}
		return {};
	}

	Result<void> SetAssetDataCommand::Execute(EditorContext& context)
	{
		return Write(m_NewData, context);
	}

	Result<void> SetAssetDataCommand::Undo(EditorContext& context)
	{
		return Write(m_OldData, context);
	}

	std::string SetAssetDataCommand::GetDescription() const
	{
		return "Set Asset Data '" + m_Path + "'";
	}
} // namespace Basalt::Editor
