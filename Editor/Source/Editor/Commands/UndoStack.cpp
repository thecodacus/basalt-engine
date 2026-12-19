#include "UndoStack.h"

#include "Basalt/Core/Log.h"

namespace Basalt::Editor
{
	Result<uint64_t> UndoStack::Execute(Scope<EditorCommand> command, CommandSource source, EditorContext& context)
	{
		BS_CORE_ASSERT(command != nullptr, "UndoStack::Execute with no command");

		// Section 10.4.1 step 1: a new edit after an undo drops the redoable
		// entries; the indexes they held are gone for good.
		if (m_Cursor < m_Entries.size())
		{
			m_Entries.erase(m_Entries.begin() + static_cast<ptrdiff_t>(m_Cursor), m_Entries.end());
			m_Cursor = m_Entries.size();
		}

		const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();

		// Step 2: a continuous edit joins the entry before it, so a drag is one
		// undo step however many field sets it sends.
		if (m_Cursor == m_Entries.size() && !m_Entries.empty())
		{
			UndoEntry& top = m_Entries.back();
			const bool fresh = now - top.Time < MergeWindow;
			if (fresh && top.Command->MergeWith(*command))
			{
				const Result<void> merged = command->Execute(context);
				if (merged.IsError())
				{
					// The entry keeps the values it already had.
					return merged.GetError();
				}
				top.Time = now;
				top.WallTime = std::chrono::system_clock::now();
				return top.Index;
			}
		}

		// Step 3: run it, and push nothing when it fails.
		const Result<void> executed = command->Execute(context);
		if (executed.IsError())
		{
			return executed.GetError();
		}

		// Step 4.
		const uint64_t index = m_NextIndex++;
		m_Entries.push_back(UndoEntry{ index, std::move(command), source, now, std::chrono::system_clock::now() });
		++m_Cursor;

		// Step 5: trim, and remember when the trim took the save point away.
		while (m_Entries.size() > MaxEntries)
		{
			const uint64_t dropped = m_Entries.front().Index;
			m_Entries.pop_front();
			m_BaseIndex = dropped;
			--m_Cursor;
			if (dropped <= m_SavedIndex)
			{
				m_SavedIndexReachable = false;
			}
		}

		return index;
	}

	Result<uint64_t> UndoStack::Undo(EditorContext& context)
	{
		if (!CanUndo())
		{
			return MakeError(ErrorCode::InvalidState, "nothing to undo");
		}

		const size_t position = m_Cursor - 1;
		const Result<void> undone = m_Entries[position].Command->Undo(context);
		if (undone.IsError())
		{
			// Section 10.4.1 step 2: the failure is logged here, at the one place
			// that decides what to do with it, and the cursor stays put. The error
			// is rebuilt from its code and message rather than copied out of the
			// source Result, the way BS_RETURN_IF_ERROR does it (03 section 3.1.3).
			BS_CORE_ERROR_TAG(
				"Editor", "Undo of '{}' failed: {}", m_Entries[position].Command->GetDescription(), undone.GetError().Message);
			return MakeError(undone.GetError().Code, "{}", undone.GetError().Message);
		}

		--m_Cursor;
		return m_Entries[position].Index;
	}

	Result<uint64_t> UndoStack::Redo(EditorContext& context)
	{
		if (!CanRedo())
		{
			return MakeError(ErrorCode::InvalidState, "nothing to redo");
		}

		const Result<void> redone = m_Entries[m_Cursor].Command->Execute(context);
		if (redone.IsError())
		{
			BS_CORE_ERROR_TAG(
				"Editor", "Redo of '{}' failed: {}", m_Entries[m_Cursor].Command->GetDescription(), redone.GetError().Message);
			return MakeError(redone.GetError().Code, "{}", redone.GetError().Message);
		}

		++m_Cursor;
		return m_Entries[m_Cursor - 1].Index;
	}

	Result<void> UndoStack::UndoTo(uint64_t index, EditorContext& context)
	{
		if (index < m_BaseIndex)
		{
			return MakeError(ErrorCode::NotFound, "undo index {} is no longer in history", index);
		}
		if (index > GetCurrentIndex())
		{
			return MakeError(ErrorCode::NotFound, "undo index {} is not applied", index);
		}

		while (GetCurrentIndex() > index)
		{
			const Result<uint64_t> undone = Undo(context);
			if (undone.IsError())
			{
				// The first command that fails stops the walk (section 10.4.1 step 4).
				return MakeError(undone.GetError().Code, "{}", undone.GetError().Message);
			}
		}
		return {};
	}

	void UndoStack::Clear()
	{
		m_Entries.clear();
		m_Cursor = 0;
		// Rule 6: the base index moves to just before the next index to hand out.
		m_BaseIndex = m_NextIndex - 1;
		// Nothing has been edited since the scene was opened, so nothing is dirty.
		m_SavedIndex = m_BaseIndex;
		m_SavedIndexReachable = true;
	}

	uint64_t UndoStack::GetCurrentIndex() const
	{
		if (m_Cursor == 0)
		{
			return m_BaseIndex;
		}
		return m_Entries[m_Cursor - 1].Index;
	}

	void UndoStack::MarkSaved()
	{
		m_SavedIndex = GetCurrentIndex();
		m_SavedIndexReachable = true;
	}

	void UndoStack::MarkDirty()
	{
		m_SavedIndexReachable = false;
	}

	bool UndoStack::IsDirty() const
	{
		return !m_SavedIndexReachable || GetCurrentIndex() != m_SavedIndex;
	}
} // namespace Basalt::Editor
