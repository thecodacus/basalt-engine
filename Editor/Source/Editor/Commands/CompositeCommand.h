// CompositeCommand, docs/design/10-Editor.md section 10.4.2.
//
// One undo entry over several commands: an RPC that changes an entity, its
// components and the selection in one request (11-AgentControl.md section
// 11.4 `scene.create` and friends) is one undo step for the human who undoes
// it afterwards.

#pragma once

#include "EditorCommand.h"

#include <string>
#include <vector>

namespace Basalt::Editor
{
	class CompositeCommand : public EditorCommand
	{
	public:
		// `description` is what the Edit menu and editor.history show for the
		// whole entry, e.g. "Create 'Player' with 2 components".
		explicit CompositeCommand(std::string description);

		// Appends a command to run after the ones already added. The composite
		// takes ownership.
		void Add(Scope<EditorCommand> command);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override { return m_Description; }

		// Section 10.4.2: two composites merge when they hold the same commands in the
		// same order and every pair merges. That is what keeps a drag over several
		// selected entities one undo step: the viewport submits the whole selection
		// every frame, and each frame folds into the entry the first frame made, which
		// still holds the poses from before the drag started.
		bool MergeWith(const EditorCommand& next) override;
		[[nodiscard]] bool CanMergeWith(const EditorCommand& next) const override;

		// In execution order; the undo runs it back to front.
		const std::vector<Scope<EditorCommand>>& GetCommands() const { return m_Commands; }

	private:
		std::vector<Scope<EditorCommand>> m_Commands;
		std::string m_Description;
	};
} // namespace Basalt::Editor
