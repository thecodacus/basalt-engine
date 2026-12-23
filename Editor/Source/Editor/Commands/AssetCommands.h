#pragma once

// Section 10.4.2's `SetAssetDataCommand`: the one JSON asset edit the editor makes that
// is not a component of an entity. The material inspector and the `asset.setData` RPC
// both go through it, so a human and an agent undo each other's edits to a `.mat` file.

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "EditorCommand.h"

#include <string>
#include <utility>

namespace Basalt::Editor
{
	// Writes `m_NewData` over an asset's file and reloads the asset in place, so a `Ref`
	// somebody holds keeps pointing at the same object with the new contents
	// (section 4.7 step 6). Undo writes `m_OldData` and reloads again.
	//
	// The handle and the path are stored rather than resolved on every execution: a
	// command has to be deterministic on redo (section 10.4.1 rule 7), and the asset a
	// redo writes is the asset that existed when the command was made.
	//
	// Section 10.4.2's "prefabs propagate": when the asset is a prefab, every instance of
	// it in the edit scene is refreshed from the document that was just written, the way
	// ApplyPrefabOverridesCommand refreshes them. Undo propagates too.
	class SetAssetDataCommand final : public EditorCommand
	{
	public:
		SetAssetDataCommand(AssetHandle asset, std::string assetsRelativePath, Json::Document oldData, Json::Document newData);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

		[[nodiscard]] AssetHandle GetAsset() const { return m_Asset; }
		[[nodiscard]] const std::string& GetPath() const { return m_Path; }
		[[nodiscard]] const Json::Document& GetOldData() const { return m_OldData; }
		[[nodiscard]] const Json::Document& GetNewData() const { return m_NewData; }

	private:
		// Writes `document` and reloads, or fails without touching the file.
		[[nodiscard]] Result<void> Write(const Json::Document& document, EditorContext& context) const;

		AssetHandle m_Asset;
		std::string m_Path;
		Json::Document m_OldData = Json::Document(nullptr);
		Json::Document m_NewData = Json::Document(nullptr);
	};
} // namespace Basalt::Editor
