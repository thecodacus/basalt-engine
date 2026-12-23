// The prefab EditorCommands, docs/design/10-Editor.md section 10.4.2 and
// 05-ECS-Scene.md sections 5.6.2 to 5.6.5.
//
// Every one of them is undoable, which is what makes the prefab operations safe
// for an agent to drive: creating a prefab, instantiating one, applying and
// reverting overrides, and unpacking an instance are all one undo entry each.

#pragma once

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "CommandUtils.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	// Section 5.6.2: the subtree becomes a prefab file and an instance of it. Undo
	// removes the instance link and keeps the file, which is what 11-AgentControl.md
	// section 11.4.8 says the entry does.
	class CreatePrefabCommand : public EntityCommandBase
	{
	public:
		CreatePrefabCommand(UUID entityID, std::string path, bool overwrite);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

		// The asset the subtree became, valid once Execute has run. Section
		// 11.4.8's `Handle`.
		[[nodiscard]] AssetHandle GetPrefab() const { return m_Prefab; }

	private:
		std::string m_Path;
		bool m_Overwrite = false;
		// `UUID()` is a fresh random value, so a default member
		// would look like a real handle; null is what "no prefab yet" means.
		AssetHandle m_Prefab = AssetHandle::Invalid();
		std::vector<UUID> m_Subtree;
	};

	// Section 5.6.3: one instance of a prefab. The created UUIDs are recorded on the
	// first execution and passed back on a redo, so a redo creates the same entities
	// rather than new ones (section 10.4.1 rule 7). Undo destroys them.
	class InstantiatePrefabCommand : public EditorCommand
	{
	public:
		InstantiatePrefabCommand(AssetHandle prefab, UUID parent, Scene::PrefabSpawnParams params);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

		// The instance's root and the whole instance in pre-order, valid once Execute
		// has run. Section 11.4.8's `ID` and `IDs`.
		[[nodiscard]] UUID GetRoot() const { return m_Root; }
		[[nodiscard]] const std::vector<UUID>& GetCreated() const { return m_Created; }

	private:
		AssetHandle m_Prefab = AssetHandle::Invalid();
		UUID m_Parent;
		Scene::PrefabSpawnParams m_Params;
		std::vector<UUID> m_Created;
		UUID m_Root{};
		std::string m_RootName;
	};

	// Section 5.6.5's apply: the instance's claims are written into the prefab and
	// the prefab is propagated. `fields` empty means every claim. Undo restores the
	// prefab document and the claims, which is what the section asks for.
	class ApplyPrefabOverridesCommand : public EntityCommandBase
	{
	public:
		ApplyPrefabOverridesCommand(UUID entityID, std::vector<std::string> fields);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

		[[nodiscard]] int GetPropagated() const { return m_Propagated; }

	private:
		std::vector<std::string> m_Fields;
		// `UUID()` is a fresh random value, so a default member
		// would look like a real handle; null is what "no prefab yet" means.
		AssetHandle m_Prefab = AssetHandle::Invalid();
		Json::Document m_PreviousDocument;
		std::vector<std::pair<UUID, std::vector<std::string>>> m_PreviousOverrides;
		int m_Propagated = 0;
	};

	// Section 5.6.5's revert: the claims go, the entities the instance added go with
	// them, and the prefab is propagated back in. Undo puts the claims and the
	// destroyed entities back.
	class RevertPrefabOverridesCommand : public EntityCommandBase
	{
	public:
		// `paths` are override paths of 05-ECS-Scene.md section 5.6.4; empty is the
		// whole instance, one path is the one field section 10.3.4's right-click offers.
		RevertPrefabOverridesCommand(UUID entityID, std::vector<std::string> paths = {});

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

	private:
		// Set on the first Execute, so an undo propagates to the same prefab the
		// revert took its values from.
		AssetHandle m_Prefab = AssetHandle::Invalid();
		std::vector<std::string> m_Paths;
		std::vector<std::pair<UUID, std::vector<std::string>>> m_PreviousOverrides;
		std::vector<Json::Document> m_Destroyed;
	};

	// Section 5.6.5's unpack: the Prefab component comes off the whole instance. Undo
	// puts it back, so an unpack is not a commitment.
	class UnpackPrefabCommand : public EntityCommandBase
	{
	public:
		explicit UnpackPrefabCommand(UUID entityID);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

		[[nodiscard]] int GetUnpacked() const { return m_Unpacked; }

	private:
		// `UUID()` is a fresh random value, so a default member
		// would look like a real handle; null is what "no prefab yet" means.
		AssetHandle m_Prefab = AssetHandle::Invalid();
		UUID m_Root{};
		std::vector<std::pair<UUID, std::pair<UUID, std::vector<std::string>>>> m_Previous;
		int m_Unpacked = 0;
	};
} // namespace Basalt::Editor
