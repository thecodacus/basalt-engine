// The component commands of docs/design/10-Editor.md section 10.4.2:
// AddComponentCommand, RemoveComponentCommand, SetComponentFieldsCommand and
// SetTagCommand.
//
// They name their component by its JSON name and move their values through the
// reflection system, so the same validation and clamping the RPC and the Lua API
// use applies here (03-CoreSystems.md section 3.10.3).

#pragma once

#include "CommandUtils.h"

#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	// Adds a component by name and writes its initial fields.
	class AddComponentCommand : public EntityCommandBase
	{
	public:
		AddComponentCommand(UUID entityID, std::string component, Json::Document fields);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

	private:
		std::string m_Component;
		Json::Document m_Fields = Json::Document::object();
	};

	// Removes a component, restoring it with the values it had on undo.
	class RemoveComponentCommand : public EntityCommandBase
	{
	public:
		RemoveComponentCommand(UUID entityID, std::string component);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

	private:
		std::string m_Component;
		// Captured at the first Execute, so a redo writes the values back.
		Json::Document m_Serialized = Json::Document::object();
		bool m_Captured = false;
	};

	// Writes the fields of one component (03-CoreSystems.md section 3.10.3). The
	// values are stored after validation and clamping, so undo restores what was
	// there and redo writes exactly what Execute wrote.
	//
	// A continuous edit -- a gizmo or slider drag while the mouse button is held --
	// merges into the entry before it, so one drag is one undo step
	// (10-Editor.md section 10.4.2). RPC commands are never continuous.
	//
	// NOTE (M9.6): the prefab override paths section 10.4.2 asks for land with the
	// prefab workflow; PrefabComponent exists but nothing writes Overrides yet.
	class SetComponentFieldsCommand : public EntityCommandBase
	{
	public:
		SetComponentFieldsCommand(UUID entityID, std::string component, Json::Document newFields, bool continuous = false);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

		bool MergeWith(const EditorCommand& next) override;

		// True while the mouse button is held: the value of m_Continuous.
		void SetContinuous(bool continuous) { m_Continuous = continuous; }

	private:
		std::string m_Component;
		// The values of exactly the keys m_NewFields changes, captured at the first
		// Execute.
		Json::Document m_OldFields = Json::Document::object();
		Json::Document m_NewFields = Json::Document::object();
		bool m_Continuous = false;
		bool m_Captured = false;
	};

	// Sets the entity's tag, adding the TagComponent when it has none.
	class SetTagCommand : public EntityCommandBase
	{
	public:
		SetTagCommand(UUID entityID, std::string_view tag);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

	private:
		std::string m_OldTag;
		std::string m_NewTag;
		// False when the entity had no TagComponent, which Undo has to take away
		// again.
		bool m_HadTag = false;
		bool m_Captured = false;
	};
} // namespace Basalt::Editor
