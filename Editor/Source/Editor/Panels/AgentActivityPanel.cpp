#include "AgentActivityPanel.h"

#include "../EditorContext.h"
#include "../EditorLayer.h"
#include "../ImGui/EditorTokens.h"
#include "../Rpc/AgentActivityLog.h"
#include "../Rpc/RpcServer.h"

#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// Section 10.3.9's window for "seen in the last 10 s".
		constexpr std::chrono::seconds ClientWindow{ 10 };

		// `HH:MM:SS.mmm` in local time, which is how a person reading the table reads a
		// time. Local time is used rather than the log's UTC because the column is read
		// against the wall clock of the machine the editor is on.
		std::string FormatTime(std::chrono::system_clock::time_point time)
		{
			const std::time_t seconds = std::chrono::system_clock::to_time_t(time);
			const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()).count() % 1000;
			std::tm parts{};
#if defined(_WIN32)
			localtime_s(&parts, &seconds);
#else
			localtime_r(&seconds, &parts);
#endif
			char buffer[32] = {};
			std::strftime(buffer, sizeof(buffer), "%H:%M:%S", &parts);
			std::snprintf(buffer + std::strlen(buffer), sizeof(buffer) - std::strlen(buffer), ".%03ld", static_cast<long>(millis));
			return buffer;
		}

		// The User-Agent is a client's own string and a long one does not belong in a
		// column: the cell shows the first token and the tooltip all of it.
		std::string ClientLabel(const std::string& client)
		{
			if (client.empty()) return "-";
			const size_t space = client.find(' ');
			const std::string_view first = std::string_view(client).substr(0, space == std::string_view::npos ? client.size() : space);
			return std::string(first);
		}
	} // namespace

	void AgentActivityPanel::DrawHeader(EditorLayer* layer)
	{
		RpcServer* server = layer != nullptr ? layer->GetRpcServer() : nullptr;
		RpcDispatcher* dispatcher = layer != nullptr ? layer->GetRpcDispatcher() : nullptr;

		if (server != nullptr && server->IsRunning())
		{
			ImGui::Text("http://127.0.0.1:%u", static_cast<unsigned>(server->GetPort()));
		}
		else
		{
			ImGui::TextDisabled("the RPC server is not listening");
		}

		if (dispatcher != nullptr)
		{
			const std::vector<std::string> clients = dispatcher->GetActivity().ActiveClients(ClientWindow);
			std::string joined;
			for (size_t index = 0; index < clients.size(); ++index)
			{
				if (index != 0) joined += ", ";
				joined += clients[index];
			}
			if (joined.empty())
			{
				ImGui::TextDisabled("no clients in the last %d s", static_cast<int>(ClientWindow.count()));
			}
			else if (joined.size() <= 60)
			{
				ImGui::Text("clients: %s", joined.c_str());
			}
			else
			{
				ImGui::Text("clients: %zu", clients.size());
			}
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", joined.empty() ? "none" : joined.c_str());

			const size_t queued = dispatcher->GetQueueSize();
			if (dispatcher->IsPaused())
			{
				ImGui::SameLine();
				ImGui::TextColored(Ui::Colour(Ui::StatusWarning), "paused");
			}
			else if (queued > 0)
			{
				ImGui::SameLine();
				ImGui::Text("%zu queued", queued);
			}
		}

		if (ImGui::Button("Clear"))
		{
			if (dispatcher != nullptr) dispatcher->GetActivity().Clear();
			m_SelectedSequence = 0;
			m_DetailText.clear();
		}
		ImGui::SameLine();

		if (dispatcher != nullptr)
		{
			bool paused = dispatcher->IsPaused();
			if (ImGui::Checkbox("Pause agent", &paused)) dispatcher->SetPaused(paused);
		}
		ImGui::Separator();
	}

	void AgentActivityPanel::DrawDetail(const AgentActivityEntry& row) const
	{
		ImGui::Separator();
		ImGui::Text("%s", row.Method.c_str());
		ImGui::BeginChild("##detail", ImVec2(0.0f, 0.0f), true);
		// One call for the whole document: `TextUnformatted` on a string with newlines
		// would otherwise be re-measured line by line every frame.
		ImGui::TextUnformatted(m_DetailText.c_str());
		ImGui::EndChild();
	}

	void AgentActivityPanel::OnImGuiRender(EditorContext& context)
	{
		(void)context;
		// The layer only calls this while the panel is open. The window size is set
		// here rather than once at startup because ImGui's "next window" state belongs
		// to whatever window is begun next, and a closed panel must not claim it.
		if (!IsOpen) return;
		// The table of 200 rows is unreadable in a floating window the size ImGui
		// picks for a new window, so the first one it opens is a usable one and the
		// person can resize it from there.
		ImGui::SetNextWindowSize(ImVec2(620.0f, 460.0f), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSizeConstraints(ImVec2(360.0f, 200.0f), ImVec2(FLT_MAX, FLT_MAX));

		if (!ImGui::Begin("Agent Activity"))
		{
			ImGui::End();
			// A collapsed window is not a closed one; only the close button is.
			if (!ImGui::IsWindowCollapsed() && Layer != nullptr)
			{
				IsOpen = false;
				Layer->SetAgentActivityClosedByUser(true);
			}
			return;
		}

		DrawHeader(Layer);

		RpcDispatcher* dispatcher = Layer != nullptr ? Layer->GetRpcDispatcher() : nullptr;
		if (dispatcher == nullptr)
		{
			ImGui::TextDisabled("the dispatcher does not exist yet");
			ImGui::End();
			return;
		}

		const std::vector<AgentActivityEntry> rows = dispatcher->GetActivity().Snapshot();
		if (rows.empty())
		{
			m_DetailText.clear();
			m_SelectedSequence = 0;
			ImGui::TextDisabled("no requests yet");
			ImGui::End();
			return;
		}

		// Section 10.3.9's columns. `Snapshot` is newest first, so the newest request
		// is the first row rather than something chasing a scrolling list.
		float tableHeight = std::max(ImGui::GetContentRegionAvail().y, 120.0f);
		if (m_SelectedSequence != 0 && tableHeight > 240.0f) tableHeight *= 0.5f;

		if (ImGui::BeginTable("##activity", 5,
				ImGuiTableFlags_BordersV | ImGuiTableFlags_Resizable | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
					ImGuiTableFlags_SizingStretchProp,
				ImVec2(0.0f, tableHeight)))
		{
			ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed, 90.0f);
			ImGui::TableSetupColumn("Client", ImGuiTableColumnFlags_WidthFixed, 90.0f);
			ImGui::TableSetupColumn("Method", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("ms", ImGuiTableColumnFlags_WidthFixed, 60.0f);
			ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 124.0f);
			ImGui::TableHeadersRow();

			for (const AgentActivityEntry& row : rows)
			{
				ImGui::TableNextRow();
				// Any cell selects the row, so every cell reports its click.
				bool clicked = false;

				ImGui::TableSetColumnIndex(0);
				ImGui::TextUnformatted(FormatTime(row.Time).c_str());

				ImGui::TableSetColumnIndex(1);
				ImGui::TextUnformatted(ClientLabel(row.Client).c_str());
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", row.Client.c_str());
				if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) clicked = true;

				ImGui::TableSetColumnIndex(2);
				ImGui::Text("%s%s%s", row.Method.c_str(), row.Summary.empty() ? "" : "  ", row.Summary.c_str());
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", row.ParamsJson.c_str());
				if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) clicked = true;

				ImGui::TableSetColumnIndex(3);
				if (row.Pending)
				{
					ImGui::TextDisabled("-");
				}
				else
				{
					ImGui::Text("%.1f", row.DurationMs);
				}

				ImGui::TableSetColumnIndex(4);
				if (row.Pending)
				{
					// Section 20.2.2: a truncated or waiting reading ends with an ellipsis,
					// and the font has the glyph. The three dots this replaces were a
					// workaround for ImGui's own default font (10-Editor.md section 10.3.9).
					ImGui::TextDisabled("\xE2\x80\xA6");
				}
				else if (row.Ok)
				{
					ImGui::TextColored(Ui::Colour(Ui::StatusSuccess), "OK");
				}
				else
				{
					ImGui::TextColored(Ui::Colour(Ui::StatusError), "%s", row.Status.c_str());
				}
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", row.Pending ? "waiting" : row.Status.c_str());
				if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) clicked = true;

				// The row is remembered by its sequence: a new request pushes the table
				// along without moving the selection, and a row that leaves the log
				// simply stops being found.
				if (clicked) m_SelectedSequence = m_SelectedSequence == row.Sequence ? 0 : row.Sequence;
			}
			ImGui::EndTable();
		}

		if (m_SelectedSequence == 0)
		{
			m_DetailText.clear();
			ImGui::End();
			return;
		}

		const auto found =
			std::find_if(rows.begin(), rows.end(), [this](const AgentActivityEntry& row) { return row.Sequence == m_SelectedSequence; });
		if (found == rows.end())
		{
			m_SelectedSequence = 0;
			m_DetailText.clear();
			ImGui::End();
			return;
		}

		// Section 10.3.9: the full parameters and the full answer, each already cut
		// at 64 KB by the log.
		m_DetailText = "params:\n" + found->ParamsJson + "\n\n" + (found->Ok ? "result:\n" : "error:\n") + found->DetailJson;
		DrawDetail(*found);
		ImGui::End();
	}
} // namespace Basalt::Editor
