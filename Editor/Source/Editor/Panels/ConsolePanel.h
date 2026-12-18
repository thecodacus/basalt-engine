// The Console panel, docs/design/10-Editor.md section 10.3.6: the log's ring
// buffer (03-CoreSystems.md section 3.2) with the filters, the collapse and the
// copy the section names.
//
// The panel owns no log state of its own. It pulls new records out of the ring
// buffer once a frame with Log::Query and keeps what it has seen, because the
// buffer is a ring: a record it has not drawn yet can be evicted by a burst of
// logging, and re-querying from the start every frame would redraw up to 10,000
// rows.

#pragma once

#include "../PlaySession.h"
#include "Basalt/Core/Log.h"
#include "EditorPanel.h"

#include <array>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	// Section 10.3.6's filters, kept apart from the drawing so a test can exercise
	// them without a window: what the toolbar toggles and what a record has to pass.
	struct ConsoleFilter
	{
		// The four levels the toolbar can hide, in FilteredLevels order. Critical is
		// always shown, so it is not here.
		bool ShowLevel[4] = { true, true, true, true };
		std::vector<std::string> HiddenTags;
		std::string Search;
		// What Clear hides: every record at or below this sequence.
		uint64_t HiddenThrough = 0;
		bool Collapse = false;

		[[nodiscard]] bool Matches(const LogRecord& record) const;
	};

	// The four levels the toolbar can hide (section 10.3.6).
	static constexpr std::array<LogLevel, 4> FilteredLevels = { LogLevel::Trace, LogLevel::Info, LogLevel::Warn, LogLevel::Error };

	// One drawn row: a record and how many identical ones it stands for. Every row
	// SelectConsoleRows returns carries a record; the fields have no default so a row
	// cannot be built without one.
	struct ConsoleRow
	{
		const LogRecord* Record;
		int Repeats;
	};

	// The records that pass the filter, in order, with section 10.3.6's Collapse
	// merging adjacent records of one level, tag and message into a single row.
	[[nodiscard]] std::vector<ConsoleRow> SelectConsoleRows(const std::vector<LogRecord>& records, const ConsoleFilter& filter);

	class ConsolePanel final : public EditorPanel
	{
	public:
		[[nodiscard]] const char* GetName() const override { return "Console"; }

		void OnImGuiRender(EditorContext& context) override;

		// One line of section 10.3.6's row: the time, the level, the tag, the message
		// and the collapse count. Public because the row list and the copy both build
		// it, and because a test can check its shape without a window.
		[[nodiscard]] static std::string FormatRow(const LogRecord& record, int repeats);

	private:
		// Pulls whatever the ring buffer has gained since the last frame.
		void PollNewRecords();

		// One row: the time, the level in its colour, the tag and the message. The text
		// is prepared by the caller, because the copy path wants the same string.
		// Returns whether the row was clicked.
		bool DrawRecord(const LogRecord& record, const std::string& text, bool selected);

		std::vector<LogRecord> m_Records;
		uint64_t m_AfterSequence = 0;

		// Clear hides records up to a sequence rather than emptying the list: the
		// ring buffer belongs to log.poll as well (section 10.3.6), and the records a
		// filter hides come back when the filter changes.
		uint64_t m_HiddenThrough = 0;

		ConsoleFilter m_Filter;
		std::vector<std::string> m_KnownTags;
		std::vector<bool> m_ShowTag;

		bool m_ClearOnPlay = true;
		bool m_AutoScroll = true;

		// The selection is a run of sequences rather than indices, because the visible
		// list grows underneath it every time a record arrives: an index would select a
		// different row a frame later.
		uint64_t m_SelectionAnchor = 0;
		uint64_t m_SelectionHead = 0;

		// The row's text, prepared by the frame loop and drawn by DrawRecord.
		std::string m_RowText;

		// The play state the panel saw last frame, so "Clear on Play" can see the
		// transition without the layer telling it.
		PlayState m_LastPlayState = PlayState::Edit;
	};
} // namespace Basalt::Editor
