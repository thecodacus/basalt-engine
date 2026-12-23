#include "ConsolePanel.h"

#include "../EditorContext.h"
#include "../ImGui/EmptyState.h"
#include "Basalt/Core/Log.h"

#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cstdio>
#include <ctime>

namespace Basalt::Editor
{
	namespace
	{
		// Section 10.3.6: rows show the time as HH:MM:SS.mmm in the local zone.
		std::tm LocalParts(std::chrono::system_clock::time_point time)
		{
			const std::time_t seconds = std::chrono::system_clock::to_time_t(time);
			std::tm parts{};
#if defined(_WIN32)
			localtime_s(&parts, &seconds);
#else
			localtime_r(&seconds, &parts);
#endif
			return parts;
		}

		ImVec4 LevelColor(LogLevel level)
		{
			switch (level)
			{
				case LogLevel::Trace:
					return ImVec4{ 0.55f, 0.55f, 0.55f, 1.0f };
				case LogLevel::Info:
					return ImVec4{ 0.85f, 0.85f, 0.85f, 1.0f };
				case LogLevel::Warn:
					return ImVec4{ 1.0f, 0.8f, 0.25f, 1.0f };
				case LogLevel::Error:
					return ImVec4{ 1.0f, 0.4f, 0.35f, 1.0f };
				case LogLevel::Critical:
					return ImVec4{ 1.0f, 0.15f, 0.15f, 1.0f };
			}
			return ImVec4{ 0.85f, 0.85f, 0.85f, 1.0f };
		}

		const char* LevelName(LogLevel level)
		{
			switch (level)
			{
				case LogLevel::Trace:
					return "TRACE";
				case LogLevel::Info:
					return "INFO ";
				case LogLevel::Warn:
					return "WARN ";
				case LogLevel::Error:
					return "ERROR";
				case LogLevel::Critical:
					return "CRIT ";
			}
			return "     ";
		}

		std::string ToLower(std::string_view text)
		{
			std::string lowered{ text };
			std::transform(lowered.begin(), lowered.end(), lowered.begin(),
				[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			return lowered;
		}
	} // namespace

	std::string ConsolePanel::FormatRow(const LogRecord& record, int repeats)
	{
		const std::tm parts = LocalParts(record.Time);
		const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(record.Time.time_since_epoch()).count() % 1000;

		char time[16] = {};
		std::snprintf(time, sizeof(time), "%02d:%02d:%02d.%03d", static_cast<int>(parts.tm_hour), static_cast<int>(parts.tm_min),
			static_cast<int>(parts.tm_sec), static_cast<int>(milliseconds));

		std::string text;
		text += time;
		text += "  ";
		text += LevelName(record.Level);
		text += "  [";
		text += record.Tag;
		text += "] ";
		text += record.Message;
		if (repeats > 1)
		{
			text += "  (x";
			text += std::to_string(repeats);
			text += ")";
		}
		return text;
	}

	void ConsolePanel::PollNewRecords()
	{
		// Section 10.3.6: the ring buffer, up to its 10,000 records. A page per frame
		// keeps a burst that fills the buffer between two frames from being evicted
		// before it is ever drawn.
		LogQueryResult result = Log::Query(m_AfterSequence, LogLevel::Trace, 2000);
		m_AfterSequence = result.NextSequence;
		if (result.Truncated && !result.Records.empty())
		{
			// Records between the cursor and the oldest one still held were evicted;
			// continue from there rather than spinning on the gap.
			m_AfterSequence = result.Records.front().Sequence;
		}

		for (LogRecord& record : result.Records)
		{
			if (std::find(m_KnownTags.begin(), m_KnownTags.end(), record.Tag) == m_KnownTags.end())
			{
				m_KnownTags.push_back(record.Tag);
				m_ShowTag.push_back(true);
			}
			m_Records.push_back(std::move(record));
		}
	}

	bool ConsoleFilter::Matches(const LogRecord& record) const
	{
		if (record.Sequence <= HiddenThrough) return false;

		// Critical is always shown (section 10.3.6), so only the four filterable
		// levels consult the toolbar.
		const auto filter = std::find(FilteredLevels.begin(), FilteredLevels.end(), record.Level);
		if (filter != FilteredLevels.end())
		{
			const size_t index = static_cast<size_t>(filter - FilteredLevels.begin());
			if (!ShowLevel[index]) return false;
		}

		if (std::find(HiddenTags.begin(), HiddenTags.end(), record.Tag) != HiddenTags.end()) return false;

		if (!Search.empty())
		{
			const std::string haystack = ToLower(record.Message) + " " + ToLower(record.Tag);
			if (haystack.find(ToLower(Search)) == std::string::npos) return false;
		}
		return true;
	}

	std::vector<ConsoleRow> SelectConsoleRows(const std::vector<LogRecord>& records, const ConsoleFilter& filter)
	{
		std::vector<ConsoleRow> rows;
		rows.reserve(records.size());
		for (const LogRecord& record : records)
		{
			if (!filter.Matches(record)) continue;
			if (filter.Collapse && !rows.empty() && rows.back().Record->Level == record.Level && rows.back().Record->Tag == record.Tag &&
				rows.back().Record->Message == record.Message)
			{
				++rows.back().Repeats;
				continue;
			}
			rows.push_back({ &record, 1 });
		}
		return rows;
	}

	bool DrawConsoleRecord(const LogRecord& record, const std::string& text, bool selected)
	{
		const float rowHeight = ImGui::GetTextLineHeightWithSpacing();
		const ImVec2 rowTop = ImGui::GetCursorScreenPos();

		const bool clicked = ImGui::Selectable("##row", selected, ImGuiSelectableFlags_SpanAllColumns, ImVec2(-FLT_MIN, rowHeight));

		ImGui::SetCursorScreenPos(rowTop + ImVec2{ 4.0f, 0.0f });
		ImGui::TextColored(LevelColor(record.Level), "%s", text.c_str());

		// The text call moved the cursor; a clipped list needs every item exactly one
		// row apart, so it is put back. The zero-size item that follows is not
		// optional: the last row's put-back is the last call the window sees, and an
		// ImGui assert reads a cursor moved past the contents without an item after
		// it as code that grows the window by hand.
		ImGui::SetCursorScreenPos(rowTop + ImVec2{ 0.0f, rowHeight });
		ImGui::Dummy(ImVec2{ 0.0f, 0.0f });
		return clicked;
	}

	void ConsolePanel::OnImGuiRender(EditorContext& context)
	{
		ImGui::Begin("Console");

		PollNewRecords();

		// Section 11.4.14's `log.clear` hides records from here and leaves the log's
		// ring buffer alone, so the cut-off the agent asked for is the panel's too.
		m_Filter.HiddenThrough = std::max(m_Filter.HiddenThrough, context.GetConsoleClearedThrough());

		// Section 10.3.6's Clear on Play: the transition is watched here rather than
		// announced, so the panel needs no part of the play transport.
		const PlayState playState = context.GetPlayState();
		if (m_ClearOnPlay && playState == PlayState::Playing && m_LastPlayState != PlayState::Playing)
		{
			m_Filter.HiddenThrough = Log::GetLatestSequence();
			m_SelectionAnchor = 0;
			m_SelectionHead = 0;
		}
		m_LastPlayState = playState;

		// The toolbar of section 10.3.6: the level filters, the tag pop-up, the search
		// box, the three toggles and Clear.
		for (size_t index = 0; index < FilteredLevels.size(); ++index)
		{
			ImGui::PushID(static_cast<int>(index));
			ImGui::Checkbox(LevelName(FilteredLevels[index]), &m_Filter.ShowLevel[index]);
			if (index + 1 < FilteredLevels.size()) ImGui::SameLine();
			ImGui::PopID();
		}

		ImGui::SameLine();
		ImGui::PushID("tags");
		if (ImGui::Button("Tags")) ImGui::OpenPopup("##tags");
		if (ImGui::BeginPopup("##tags"))
		{
			for (size_t index = 0; index < m_KnownTags.size(); ++index)
			{
				ImGui::PushID(static_cast<int>(index));
				// A copy, because a vector<bool> hands out a proxy reference and the
				// checkbox wants a bool it can write.
				bool shown = m_ShowTag[index];
				if (!ImGui::Checkbox(m_KnownTags[index].c_str(), &shown)) continue;
				m_ShowTag[index] = shown;
				if (shown)
				{
					const auto hidden = std::find(m_Filter.HiddenTags.begin(), m_Filter.HiddenTags.end(), m_KnownTags[index]);
					if (hidden != m_Filter.HiddenTags.end()) m_Filter.HiddenTags.erase(hidden);
				}
				else if (std::find(m_Filter.HiddenTags.begin(), m_Filter.HiddenTags.end(), m_KnownTags[index]) == m_Filter.HiddenTags.end())
				{
					m_Filter.HiddenTags.push_back(m_KnownTags[index]);
				}
				ImGui::PopID();
			}
			ImGui::EndPopup();
		}
		ImGui::PopID();

		ImGui::SameLine();
		ImGui::PushItemWidth(160.0f);
		char searchBuffer[256] = {};
		std::snprintf(searchBuffer, sizeof(searchBuffer), "%s", m_Filter.Search.c_str());
		if (ImGui::InputText("##search", searchBuffer, sizeof(searchBuffer), ImGuiInputTextFlags_EnterReturnsTrue))
		{
			m_Filter.Search = searchBuffer;
		}
		ImGui::PopItemWidth();

		// The toggles are on their own line: the toolbar is wider than a docked panel
		// at the section's proportions, and a cut-off Clear button is worse than a
		// second row.
		ImGui::Checkbox("Collapse", &m_Filter.Collapse);
		ImGui::SameLine();
		ImGui::Checkbox("Clear on Play", &m_ClearOnPlay);
		ImGui::SameLine();
		ImGui::Checkbox("Auto-scroll", &m_AutoScroll);
		ImGui::SameLine();
		if (ImGui::Button("Clear"))
		{
			m_Filter.HiddenThrough = Log::GetLatestSequence();
			m_SelectionAnchor = 0;
			m_SelectionHead = 0;
		}

		// The rows that pass the filters, with collapsed runs counted. The list is
		// rebuilt every frame: it is what the clipper, the selection and the copy all
		// read, and the records it points at are the panel's own copies.
		const std::vector<ConsoleRow> visible = SelectConsoleRows(m_Records, m_Filter);

		ImGui::BeginChild("##records", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders, ConsoleRecordWindowFlags);

		// Read inside the child: it is the window that scrolls.
		const bool atBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 2.0f;

		// 20-EditorUX.md section 20.6.5 tells the two empties apart: nothing has been
		// logged at all, and everything has been logged but the filters. The second one
		// says how many records are hidden, because a console that looks silent while the
		// game is spamming warnings reads as a broken console.
		if (visible.empty())
		{
			const bool filteredOut = !m_Records.empty();
			std::string line;
			if (filteredOut)
			{
				line = std::to_string(m_Records.size()) + " messages are hidden by the current filters.";
			}
			else
			{
				line = "Log output from the editor and your scripts appears here.";
			}

			const EmptyState state{ .Icon = UiIcon::Console,
				.Title = filteredOut ? "No messages match the filters" : "No messages",
				.Line = line,
				.Button = filteredOut ? "Reset filters" : "" };
			if (DrawEmptyState(state, context.GetIcons(), ImGui::GetCursorScreenPos(), ImGui::GetContentRegionAvail()) && filteredOut)
			{
				m_Filter = ConsoleFilter{};
			}
		}

		// The clipper draws only the rows that fit, which is what keeps a console full
		// of records from costing a frame per row.
		ImGuiListClipper clipper;
		clipper.Begin(static_cast<int>(visible.size()));
		while (clipper.Step())
		{
			for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index)
			{
				const ConsoleRow& row = visible[static_cast<size_t>(index)];
				ImGui::PushID(index);
				const bool isSelected = m_SelectionAnchor != 0 && row.Record->Sequence >= std::min(m_SelectionAnchor, m_SelectionHead) &&
					row.Record->Sequence <= std::max(m_SelectionAnchor, m_SelectionHead);
				m_RowText = FormatRow(*row.Record, row.Repeats);
				if (DrawConsoleRecord(*row.Record, m_RowText, isSelected))
				{
					// Shift extends the run, a plain click starts a new one
					// (section 10.3.6's copy takes the selected rows).
					const bool extend = ImGui::GetIO().KeyShift && m_SelectionAnchor != 0;
					if (!extend) m_SelectionAnchor = row.Record->Sequence;
					m_SelectionHead = m_SelectionAnchor;
				}
				ImGui::PopID();
			}
		}

		if (m_AutoScroll && atBottom) ImGui::SetScrollHereY(1.0f);
		ImGui::EndChild();

		// Section 10.3.6: Ctrl+C copies the selected rows. A text field keeps its own
		// Ctrl+C while it has focus, so the panel only takes the keys when none does.
		const bool windowFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
		if (windowFocused && !ImGui::GetIO().WantTextInput && ImGui::IsKeyDown(ImGuiMod_Ctrl) && ImGui::IsKeyPressed(ImGuiKey_C))
		{
			std::string copied;
			const uint64_t from = std::min(m_SelectionAnchor, m_SelectionHead);
			const uint64_t to = std::max(m_SelectionAnchor, m_SelectionHead);
			for (const ConsoleRow& row : visible)
			{
				if (row.Record->Sequence < from || row.Record->Sequence > to) continue;
				copied += FormatRow(*row.Record, row.Repeats);
				copied += "\n";
			}
			if (!copied.empty()) ImGui::SetClipboardText(copied.c_str());
		}

		ImGui::End();
	}
} // namespace Basalt::Editor
