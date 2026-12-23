// EditorCommand and CommandSource, docs/design/10-Editor.md section 10.4.1.
//
// Every mutation of the edit scene, of a JSON asset or of the project settings
// goes through an EditorCommand executed by UndoStack, so that a human and an
// agent undo each other's work. The concrete commands of section 10.4.2 live
// next to this header.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <cstdint>
#include <string>

namespace Basalt::Editor
{
	// Section 10.1.2: who issued an EditorCommand. The Agent Activity panel and
	// editor.history show it.
	enum class CommandSource : uint8_t
	{
		UI = 0,
		Rpc,
		Internal
	};

	// The exact enumerator name of the source, e.g. "Rpc".
	inline const char* CommandSourceToString(CommandSource source)
	{
		switch (source)
		{
			case CommandSource::UI:
				return "UI";
			case CommandSource::Rpc:
				return "Rpc";
			case CommandSource::Internal:
				return "Internal";
		}
		// Only a value outside the enumeration falls out of the switch, and the
		// assert does not end the function in Dist (Result.h explains why).
		BS_CORE_ASSERT(
			static_cast<uint8_t>(source) <= static_cast<uint8_t>(CommandSource::Internal), "CommandSource is outside the enumeration");
		return "UI";
	}

	// The abstract base class of every undoable edit. A command owns the data its
	// section 10.4.2 row lists and nothing else; it is deterministic on redo, so
	// a UUID or a handle generated during the first Execute is stored and reused
	// (section 10.4.1 rule 7).
	//
	// Main thread only.
	class EditorContext;

	class EditorCommand
	{
	public:
		EditorCommand() = default;
		EditorCommand(const EditorCommand&) = delete;
		EditorCommand& operator=(const EditorCommand&) = delete;
		virtual ~EditorCommand() = default;

		// Runs on the first execution and on every redo. On failure the scene is
		// left as it was.
		[[nodiscard]] virtual Result<void> Execute(EditorContext& context) = 0;

		// Restores the state from before the last Execute.
		[[nodiscard]] virtual Result<void> Undo(EditorContext& context) = 0;

		// Human-readable, e.g. "Set Transform on 'Player'"; the Edit menu, the
		// Agent Activity panel and editor.history all show it.
		[[nodiscard]] virtual std::string GetDescription() const = 0;

		// Section 10.4.1 Execute step 2: true means `this` absorbed `next`, so
		// the two become one undo entry. Only continuous edits -- a gizmo or
		// slider drag while the mouse button is held -- merge, which is why the
		// default is false and RPC commands never merge.
		virtual bool MergeWith(const EditorCommand& next)
		{
			(void)next;
			return false;
		}

		// True when MergeWith would take `next`, asking without changing anything.
		// A command that absorbs several others decides with it first: a merge that
		// stops halfway would leave the entry holding some of this frame's values and
		// some of the last one's, which is worse than not merging at all.
		[[nodiscard]] virtual bool CanMergeWith(const EditorCommand& next) const
		{
			(void)next;
			return false;
		}
	};
} // namespace Basalt::Editor
