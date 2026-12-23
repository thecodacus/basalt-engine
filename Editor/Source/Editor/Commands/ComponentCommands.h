// The component commands of docs/design/10-Editor.md section 10.4.2:
// AddComponentCommand, RemoveComponentCommand, SetComponentFieldsCommand and
// SetTagCommand.
//
// They name their component by its JSON name and move their values through the
// reflection system, so the same validation and clamping the RPC and the Lua API
// use applies here (03-CoreSystems.md section 3.10.3).

#pragma once

#include "Basalt/Reflection/ComponentRegistry.h"
#include "CommandUtils.h"

#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	// True when a component can be taken off an entity. Section 5.1.1 of
	// 05-ECS-Scene.md: the components every entity has, and the ones only the engine
	// writes, cannot. One predicate, because the RPC of section 11.4.6 has to refuse
	// the same components the inspector refuses, and for the same reason.
	[[nodiscard]] bool IsComponentRemovable(const ComponentDescriptor& descriptor);

	// Adds a component by name and writes its initial fields.
	class AddComponentCommand : public EntityCommandBase
	{
	public:
		AddComponentCommand(UUID entityID, std::string component, Json::Document fields);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

		// The fields the first Execute clamped, as "<Component>.<Field>" (03-CoreSystems.md
		// section 3.10.3). Readable after the command has run: an RPC handler reports
		// them in the `Clamped` list of section 11.4.6, and the caller cannot see what
		// the registry decided on its behalf any other way.
		[[nodiscard]] const std::vector<std::string>& GetClampedFields() const { return m_Clamped; }
		// Which component they belong to: a caller that created an entity with four
		// components reads the lists of four commands and has to say which is which.
		[[nodiscard]] const std::string& GetComponentName() const { return m_Component; }

	private:
		std::string m_Component;
		Json::Document m_Fields = Json::Document::object();
		std::vector<std::string> m_Clamped;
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
	// Editing a field of a prefab instance claims it, adding or removing a component
	// claims the component itself, and writing a field back to the prefab's own value
	// gives the claim up (05-ECS-Scene.md section 5.6.4). All four commands record
	// through PrefabSystem::RecordChanges on the way in and again on the way out, so an
	// undo leaves the instance claiming exactly what it claimed before.
	class SetComponentFieldsCommand : public EntityCommandBase
	{
	public:
		SetComponentFieldsCommand(UUID entityID, std::string component, Json::Document newFields, bool continuous = false);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

		bool MergeWith(const EditorCommand& next) override;
		[[nodiscard]] bool CanMergeWith(const EditorCommand& next) const override;

		// True while the mouse button is held: the value of m_Continuous.
		void SetContinuous(bool continuous) { m_Continuous = continuous; }

		// The values of exactly the keys being changed, after validation and clamping.
		// Empty until the command has run. Section 11.4.6's `Applied` is this, and it is
		// what the command stored, so reporting it costs nothing and cannot disagree
		// with the component.
		[[nodiscard]] const Json::Document& GetAppliedFields() const { return m_NewFields; }

		// The fields the first Execute clamped, as "<Component>.<Field>". See above.
		[[nodiscard]] const std::vector<std::string>& GetClampedFields() const { return m_Clamped; }

	private:
		std::string m_Component;
		// The values of exactly the keys m_NewFields changes, captured at the first
		// Execute.
		Json::Document m_OldFields = Json::Document::object();
		Json::Document m_NewFields = Json::Document::object();
		std::vector<std::string> m_Clamped;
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
