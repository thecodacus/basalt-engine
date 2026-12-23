// The Console panel's log handling, docs/design/10-Editor.md section 10.3.6.
//
// The part of the panel that decides what the console shows -- the level, tag and
// search filters, Clear's sequence cut-off and the Collapse runs -- lives in
// ConsoleFilter and SelectConsoleRows and is exercised here without a window. The
// one part of the drawing that is a behaviour rather than a style is whether a log
// line longer than the docked panel can be read at all, so the row drawing is driven
// through a real ImGui context: the list a row lands in has to be wide enough for the
// text and has to carry a scrollbar, and only the list's own state says so.

#include "Editor/Panels/ConsolePanel.h"

#include <doctest.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <spdlog/fmt/fmt.h>

#include <vector>

using Basalt::LogLevel;
using Basalt::LogRecord;
using Basalt::Editor::ConsoleFilter;
using Basalt::Editor::ConsoleRow;
using Basalt::Editor::SelectConsoleRows;

namespace
{
	LogRecord MakeRecord(uint64_t sequence, LogLevel level, std::string tag, std::string message)
	{
		LogRecord record;
		record.Sequence = sequence;
		record.Level = level;
		record.Tag = std::move(tag);
		record.Message = std::move(message);
		return record;
	}

	std::vector<std::string> RowTexts(const std::vector<ConsoleRow>& rows)
	{
		std::vector<std::string> texts;
		texts.reserve(rows.size());
		for (const ConsoleRow& row : rows)
			texts.push_back(row.Record != nullptr ? row.Record->Message : std::string());
		return texts;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: the console filters, collapses and clears the log it shows")
	{
		const std::vector<LogRecord> records = {
			MakeRecord(1, LogLevel::Trace, "Renderer", "frame started"),
			MakeRecord(2, LogLevel::Info, "Editor", "Opened the project"),
			MakeRecord(3, LogLevel::Warn, "Renderer", "128 lights exceeded"),
			MakeRecord(4, LogLevel::Error, "Script", "attempt to index a nil value"),
			MakeRecord(5, LogLevel::Critical, "Core", "out of memory"),
			MakeRecord(6, LogLevel::Info, "Editor", "Opened the project"),
		};

		SUBCASE("every level shows until its filter is turned off")
		{
			ConsoleFilter filter;
			CHECK(SelectConsoleRows(records, filter).size() == records.size());

			// Index 2 of FilteredLevels is Warn.
			filter.ShowLevel[2] = false;
			const std::vector<ConsoleRow> rows = SelectConsoleRows(records, filter);
			CHECK(rows.size() == records.size() - 1);
			for (const ConsoleRow& row : rows)
				CHECK(row.Record->Level != LogLevel::Warn);
		}

		SUBCASE("critical is always shown")
		{
			ConsoleFilter filter;
			filter.ShowLevel[0] = false;
			filter.ShowLevel[1] = false;
			filter.ShowLevel[2] = false;
			filter.ShowLevel[3] = false;
			const std::vector<ConsoleRow> rows = SelectConsoleRows(records, filter);
			REQUIRE(rows.size() == 1);
			CHECK(rows.front().Record->Level == LogLevel::Critical);
		}

		SUBCASE("a hidden tag hides every record carrying it")
		{
			ConsoleFilter filter;
			filter.HiddenTags = { "Renderer" };
			const std::vector<std::string> texts = RowTexts(SelectConsoleRows(records, filter));
			CHECK(texts.size() == 4);
			for (const std::string& text : texts)
				CHECK(text != "frame started");
		}

		SUBCASE("the search is a case-insensitive substring of the message or the tag")
		{
			ConsoleFilter filter;
			filter.Search = "PROJECT";
			CHECK(SelectConsoleRows(records, filter).size() == 2);

			filter.Search = "script";
			CHECK(SelectConsoleRows(records, filter).size() == 1);

			filter.Search = "nothing matches this";
			CHECK(SelectConsoleRows(records, filter).empty());
		}

		SUBCASE("clear hides what was already logged and nothing after it")
		{
			ConsoleFilter filter;
			filter.HiddenThrough = 3;
			const std::vector<std::string> texts = RowTexts(SelectConsoleRows(records, filter));
			CHECK(texts.size() == 3);
			CHECK(texts[0] == "attempt to index a nil value");
		}

		SUBCASE("collapse merges adjacent identical records into one row with a count")
		{
			ConsoleFilter filter;
			CHECK(SelectConsoleRows(records, filter).size() == records.size());

			filter.Collapse = true;
			const std::vector<ConsoleRow> collapsed = SelectConsoleRows(records, filter);
			// Records 2 and 6 are identical but not adjacent, so they stay apart.
			CHECK(collapsed.size() == records.size());
			for (const ConsoleRow& row : collapsed)
				CHECK(row.Repeats == 1);

			std::vector<LogRecord> repeated = records;
			repeated.push_back(MakeRecord(7, LogLevel::Info, "Editor", "Opened the project"));
			repeated.push_back(MakeRecord(8, LogLevel::Info, "Editor", "Opened the project"));
			const std::vector<ConsoleRow> runs = SelectConsoleRows(repeated, filter);
			// 7 and 8 follow record 6, so the run of three replaces the row it extends:
			// six records in, one row out for the whole run.
			REQUIRE(runs.size() == records.size());
			CHECK(runs.back().Record->Message == "Opened the project");
			CHECK(runs.back().Repeats == 3);

			// A different level breaks the run even when the text matches.
			repeated.push_back(MakeRecord(9, LogLevel::Warn, "Editor", "Opened the project"));
			CHECK(SelectConsoleRows(repeated, filter).size() == runs.size() + 1);
		}

		SUBCASE("a row's text carries the time, the level, the tag and the collapse count")
		{
			const LogRecord record = MakeRecord(1, LogLevel::Warn, "Renderer", "128 lights exceeded");
			const std::string text = Basalt::Editor::ConsolePanel::FormatRow(record, 1);
			CHECK(text.find("[Renderer]") != std::string::npos);
			CHECK(text.find("WARN") != std::string::npos);
			CHECK(text.find("128 lights exceeded") != std::string::npos);
			CHECK(text.find("(x") == std::string::npos);

			const std::string counted = Basalt::Editor::ConsolePanel::FormatRow(record, 3);
			CHECK(counted.find("(x3)") != std::string::npos);
		}
	}
}

TEST_CASE("Editor: the console's long lines make the record list scroll")
{
	// A docked console is narrow and a log line is often not. A Text drawn in a child
	// does not widen it, so without the row recording its own width the child's content
	// stays the panel's width, the line is cut off, and there is no scrollbar to reach
	// the rest of it. ImGui runs headless here: a context with no window and no GPU
	// still lays items out, which is all this needs.
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.DisplaySize = ImVec2{ 400.0f, 300.0f };
	// The engine's backend uploads the atlas itself, so Dear ImGui is told not to
	// expect the legacy GetTexData path (InspectorPanelTests.cpp does the same).
	io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
	io.Fonts->AddFontDefault();

	const float panelWidth = 400.0f;
	const std::string longMessage =
		"the asset 'Assets/Textures/HeroBasecolor.png' could not be imported because its importer refused the file";

	struct ListFrame
	{
		float Width;
		bool HasHorizontalScrollbar;
	};

	const auto DrawList = [&](const std::string& message) -> ListFrame
	{
		ImGui::NewFrame();
		ImGui::Begin("ConsoleTest");
		ImGui::BeginChild("##records", ImVec2(panelWidth, 200.0f), false, Basalt::Editor::ConsoleRecordWindowFlags);
		ImGui::SetCursorPosX(0.0f);
		Basalt::Editor::DrawConsoleRecord(MakeRecord(1, LogLevel::Warn, "Renderer", message), message, false);
		// Read inside the child, from the window itself: the content size and the
		// scrollbar's visibility are both one frame behind, because ImGui computes them
		// from the frame that has just been drawn.
		ImGuiWindow* const list = ImGui::GetCurrentWindow();
		ListFrame frame;
		frame.Width = list->DC.CursorMaxPos.x - list->Pos.x;
		frame.HasHorizontalScrollbar = list->ScrollbarX;
		ImGui::EndChild();
		ImGui::End();
		ImGui::EndFrame();
		return frame;
	};

	SUBCASE("a line that fits leaves the list the width of the panel")
	{
		const ListFrame frame = DrawList("Opened the project");
		CHECK(frame.Width <= panelWidth);
		CHECK_FALSE(frame.HasHorizontalScrollbar);
	}

	SUBCASE("a line longer than the panel gives the list a scrollbar to reach the rest of it")
	{
		// Two frames: the first draws the row, the second is the one that reports the
		// list ImGui sized for it.
		DrawList(longMessage);
		const ListFrame frame = DrawList(longMessage);
		CHECK_MESSAGE(frame.Width > panelWidth, fmt::format("the row is wider than the panel: {:.0f} vs {:.0f}", frame.Width, panelWidth));
		CHECK_MESSAGE(frame.HasHorizontalScrollbar, "and the record list asks for the horizontal scrollbar ImGui leaves off by default");
	}

	ImGui::DestroyContext();
}
