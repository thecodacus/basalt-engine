// UndoStack and UndoEntry, docs/design/10-Editor.md section 10.4.1.
//
// One stack per editor, owned by EditorContext::Undo. It holds the applied
// entries and the redoable ones after the cursor, hands out the UndoIndex an
// agent refers to, and decides which commands merge into the entry before them.

#pragma once

#include "EditorCommand.h"

#include <chrono>
#include <cstdint>
#include <deque>

namespace Basalt::Editor
{
	class EditorContext;

	// One applied or redoable command (section 10.4.1).
	struct UndoEntry
	{
		// The UndoIndex, assigned on push and never reused.
		uint64_t Index = 0;
		Scope<EditorCommand> Command;
		CommandSource Source = CommandSource::UI;
		// The time of the push, or of the last merge into this entry. Steady: the
		// merge window is a duration, and a wall clock that jumps would either merge
		// two edits that were seconds apart or refuse two that were.
		std::chrono::steady_clock::time_point Time{};
		// The same moment on the wall clock, which is what editor.history reports
		// (11-AgentControl.md section 11.4.2). A steady clock cannot be printed as a
		// time of day, and an agent comparing an entry with a file timestamp needs the
		// wall clock's answer.
		std::chrono::system_clock::time_point WallTime{};
	};

	class UndoStack
	{
	public:
		// Section 10.4.1: the oldest entry is dropped past this many.
		static constexpr uint64_t MaxEntries = 500;

		// The window in which a mergeable command joins the entry before it.
		static constexpr std::chrono::milliseconds MergeWindow{ 1000 };

		// Section 10.4.1 Execute. Returns the UndoIndex of the new entry, or of
		// the entry the command merged into when it merged. On a command error
		// nothing is pushed and the error is the command's own.
		[[nodiscard]] Result<uint64_t> Execute(Scope<EditorCommand> command, CommandSource source, EditorContext& context);

		// Section 10.4.1 Undo and Redo: the current index afterwards. A command
		// that fails logs an error under the Editor tag and leaves the cursor
		// where it was.
		[[nodiscard]] Result<uint64_t> Undo(EditorContext& context);
		[[nodiscard]] Result<uint64_t> Redo(EditorContext& context);

		// Section 10.4.1 UndoTo: undoes back to `index`, stopping at the first
		// command that fails.
		[[nodiscard]] Result<void> UndoTo(uint64_t index, EditorContext& context);

		// Section 10.4.1 rule 6: called when a scene or a project is opened,
		// created or closed. Indexes keep increasing afterwards, so an agent's
		// old indexes can never name a new entry.
		void Clear();

		// The index of the last applied entry, or the base index when none is.
		uint64_t GetCurrentIndex() const;
		uint64_t GetBaseIndex() const { return m_BaseIndex; }
		// The number of applied entries; the entries at and above it are redoable.
		size_t GetCursor() const { return m_Cursor; }
		// Oldest first.
		const std::deque<UndoEntry>& GetEntries() const { return m_Entries; }

		bool CanUndo() const { return m_Cursor > 0; }
		bool CanRedo() const { return m_Cursor < m_Entries.size(); }

		// Section 10.4.1: the save point the dirty flag compares against.
		void MarkSaved();

		// Section 10.6.2 step 4: a recovered scene has no reachable save point, so it
		// is dirty and cannot be lost by a close that is not asked about.
		void MarkDirty();
		// Section 10.4.1 rule 5.
		bool IsDirty() const;

	private:
		std::deque<UndoEntry> m_Entries;
		size_t m_Cursor = 0;
		uint64_t m_NextIndex = 1;
		// The index before the oldest retained entry.
		uint64_t m_BaseIndex = 0;
		uint64_t m_SavedIndex = 0;
		// False once trimming dropped the entry the save point named.
		bool m_SavedIndexReachable = true;
	};
} // namespace Basalt::Editor
