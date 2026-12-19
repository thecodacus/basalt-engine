// Editor/Source/Editor/Commands/AssetCommands.h: the JSON asset edits the editor can undo.

#include "AssetCommands.h"

#include "../AssetPipeline/EditorAssetManager.h"
#include "../EditorContext.h"
#include "Basalt/Asset/AssetTypes.h"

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
		return assets->SetAssetData(m_Asset, document);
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
