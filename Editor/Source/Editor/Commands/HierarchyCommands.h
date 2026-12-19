// The hierarchy commands of docs/design/10-Editor.md section 10.4.2:
// CreateEntityCommand, DestroyEntityCommand, DuplicateEntityCommand,
// SetParentCommand, RenameEntityCommand and SetActiveCommand.
//
// They all act on the edit scene, they all validate in Execute and change
// nothing when the input is invalid, and every value their Undo needs is stored
// at the first Execute, so a redo recreates exactly what the first one did
// (section 10.4.1 rule 7).

#pragma once

#include "CommandUtils.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	// Creates one entity from its scene-format JSON (05-ECS-Scene.md section
	// 5.5.1) with its ID already assigned.
	class CreateEntityCommand : public EditorCommand
	{
	public:
		CreateEntityCommand(Json::Document entityData, UUID parent, int32_t siblingIndex);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

		// The entity the command created; invalid until a successful Execute.
		UUID GetCreatedID() const { return m_CreatedID; }

	private:
		Json::Document m_EntityData;
		UUID m_Parent; // invalid = a root
		int32_t m_SiblingIndex = -1;
		// Read from the JSON on the first Execute; a redo recreates the same UUID.
		UUID m_CreatedID = UUID::Invalid();
	};

	// Destroys an entity and its subtree, and restores it on undo. The subtree is
	// serialized the first time the command runs, so a redo recreates the same
	// UUIDs, names, hierarchy and component values.
	class DestroyEntityCommand : public EntityCommandBase
	{
	public:
		explicit DestroyEntityCommand(UUID entityID);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

	private:
		// The pre-order `Entities` array of the subtree, captured at the first
		// Execute (05-ECS-Scene.md section 5.5.1).
		Json::Document m_Subtree;
		bool m_Captured = false;
		// Where the subtree was. The serialized subtree carries the parent too, so
		// Undo re-parents through the loader; this copy is what Undo checks before
		// it runs, so a parent that is gone reports itself instead of failing inside
		// the loader.
		UUID m_Parent = UUID::Invalid();
		int32_t m_SiblingIndex = -1;
	};

	// Copies an entity's subtree `Count` times, each copy the next sibling after
	// the source and i x Offset away from it (05-ECS-Scene.md section 5.4.2).
	class DuplicateEntityCommand : public EntityCommandBase
	{
	public:
		DuplicateEntityCommand(UUID sourceID, uint32_t count, glm::vec3 offset);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

		// Per copy, pre-order; generated at the first Execute so that a redo makes
		// the same UUIDs (section 10.4.1 rule 7). Readable after the command has run,
		// which is how section 11.4.5's `IDs` names the roots of the copies.
		[[nodiscard]] const std::vector<std::vector<UUID>>& GetCreatedIDs() const { return m_CreatedIDs; }

	private:
		uint32_t m_Count = 1;
		glm::vec3 m_Offset{ 0.0f, 0.0f, 0.0f };
		// Per copy, pre-order; generated at the first Execute so that a redo makes
		// the same UUIDs (section 10.4.1 rule 7).
		std::vector<std::vector<UUID>> m_CreatedIDs;
	};

	// Reparents an entity, keeping its world pose unless asked otherwise
	// (05-ECS-Scene.md section 5.3.2).
	class SetParentCommand : public EntityCommandBase
	{
	public:
		// `newSiblingIndex` is the position among the new parent's children, -1 for the
		// last one (10-Editor.md section 10.3.2: a drop between rows sets it).
		SetParentCommand(UUID entityID, UUID newParent, bool keepWorld, int32_t newSiblingIndex = -1);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

	private:
		UUID m_OldParent = UUID::Invalid();
		UUID m_NewParent = UUID::Invalid();
		int32_t m_OldSiblingIndex = -1;
		int32_t m_NewSiblingIndex = -1;
		bool m_KeepWorld = true;
		bool m_Captured = false;
		TransformData m_OldLocal{};
		TransformData m_NewLocal{};
	};

	// Renames an entity, normalised by the Name rules of 05-ECS-Scene.md
	// section 5.2.2.
	class RenameEntityCommand : public EntityCommandBase
	{
	public:
		RenameEntityCommand(UUID entityID, std::string_view newName);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

	private:
		std::string m_OldName;
		std::string m_NewName;
		bool m_Captured = false;
	};

	// Adds or removes the InactiveTag (05-ECS-Scene.md section 5.7.3).
	class SetActiveCommand : public EntityCommandBase
	{
	public:
		SetActiveCommand(UUID entityID, bool active);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

	private:
		bool m_Old = true;
		bool m_New = true;
		bool m_Captured = false;
	};
} // namespace Basalt::Editor
