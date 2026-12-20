// The Agent Activity log and panel, docs/design/10-Editor.md section 10.3.9.
//
// The log is what the panel draws, so it is tested on its own: the table's shape,
// its 200-row cap, the 80-character summary and the 64 KB detail cut. The panel
// itself adds no logic -- it copies the log and draws it -- so what is tested
// against a running editor is the part that fills the log: a request that arrives
// over HTTP has a row, and the row says what the answer was.

#include "Common/TestEnvironment.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorLayer.h"
#include "Editor/Panels/EditorPanel.h"
#include "Editor/Rpc/AgentActivityLog.h"
#include "Editor/Rpc/RpcDispatcher.h"
#include "Editor/Rpc/RpcError.h"
#include "Editor/Rpc/RpcProtocol.h"

#include <doctest.h>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

using namespace Basalt;
using namespace Basalt::Editor;

namespace
{
	Json::Document Params(std::string_view text)
	{
		const Result<Json::Document> parsed = Json::Parse(text, "test");
		REQUIRE_MESSAGE(parsed.IsOk(), "the test parameters are JSON");
		return std::move(parsed).GetValue();
	}

} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: agent activity log records requests")
	{
		AgentActivityLog log;
		const auto now = std::chrono::steady_clock::now();
		const auto wall = std::chrono::system_clock::now();

		SUBCASE("a row is opened pending and closed with the answer")
		{
			const auto entry = log.Begin("entity.create", "basaltctl/1.0", Params(R"({"Name":"Floor"})"), now, wall);
			REQUIRE_MESSAGE(entry != nullptr, "the log hands back the row");
			CHECK(entry->Pending);
			CHECK(entry->Status == "...");
			CHECK(entry->Method == "entity.create");

			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			log.Finish(entry, MakeResultResponse(Json::Document(1), Json::Document::object()));

			const std::vector<AgentActivityEntry> rows = log.Snapshot();
			REQUIRE_MESSAGE(rows.size() == 1, "one request, one row");
			CHECK_FALSE(rows[0].Pending);
			CHECK(rows[0].Ok);
			CHECK(rows[0].Status == "OK");
			CHECK(rows[0].DurationMs >= 1.0);
			CHECK(rows[0].DetailJson.find("\"result\"") != std::string::npos);
		}

		SUBCASE("the newest row comes first")
		{
			AgentActivityLog fresh;
			const auto first = fresh.Begin("engine.listCommands", "a", Json::Document::object(), now, wall);
			const auto second = fresh.Begin("scene.save", "b", Json::Document::object(), now, wall);
			const std::vector<AgentActivityEntry> rows = fresh.Snapshot();
			REQUIRE_MESSAGE(rows.size() == 2, "both requests are kept");
			CHECK(rows[0].Sequence > rows[1].Sequence);
			CHECK(rows[0].Method == "scene.save");
			CHECK(second->Sequence > first->Sequence);
		}

		SUBCASE("the summary is the first 80 characters of the compact parameters")
		{
			Json::Document params = Json::Document::object();
			params["Blob"] = std::string(400, 'x');
			const auto entry = log.Begin("component.set", "a", params, now, wall);
			CHECK(entry->Summary.size() == AgentActivityLog::SummaryLimit + 3);
			CHECK(entry->Summary.ends_with("..."));
			CHECK(entry->Summary.starts_with("{\"Blob\":\"xx"));
			// The whole document is kept for the detail pane, and is not truncated here
			// because it is far below the limit.
			CHECK(entry->ParamsJson.size() > 400);

			Json::Document huge = Json::Document::object();
			huge["Blob"] = std::string(AgentActivityLog::DetailLimit + 500, 'y');
			const auto big = log.Begin("component.set", "a", huge, now, wall);
			CHECK(big->ParamsJson.size() < AgentActivityLog::DetailLimit + 100);
			CHECK(big->ParamsJson.find("KB") != std::string::npos);
		}

		SUBCASE("a refused request shows the error's name")
		{
			const auto entry = log.Begin("component.set", "a", Json::Document::object(), now, wall);
			log.Fail(entry,
				RpcValidationFailed({
					{ "Fields.Scale", "expected array of 3 numbers" }
            }));

			const std::vector<AgentActivityEntry> rows = log.Snapshot();
			// Newest first: the last row opened is the one just closed.
			REQUIRE_MESSAGE(!rows.empty(), "the row is there");
			CHECK_FALSE(rows[0].Ok);
			CHECK(rows[0].Status == "ValidationFailed");
			CHECK_FALSE(rows[0].Pending);
		}

		SUBCASE("a request whose client gave up is closed as timed out")
		{
			const auto entry = log.Begin("asset.import", "a", Json::Document::object(), now, wall);
			log.Abandon(entry, "timeout");
			const std::vector<AgentActivityEntry> rows = log.Snapshot();
			REQUIRE_MESSAGE(!rows.empty(), "the row is there");
			CHECK_FALSE(rows[0].Ok);
			CHECK(rows[0].Status == "timeout");
			CHECK(rows[0].DetailJson.find("dropped") != std::string::npos);
		}

		SUBCASE("the table keeps the last 200 requests")
		{
			AgentActivityLog capped;
			for (int index = 0; index < 260; ++index)
			{
				(void)capped.Begin("engine.ping", "a", Json::Document::object(), now, wall);
			}
			const std::vector<AgentActivityEntry> rows = capped.Snapshot();
			CHECK(rows.size() == AgentActivityLog::Capacity);
			// The oldest kept one is the 61st, and the newest is the last opened.
			CHECK(rows.front().Sequence == 260);
			CHECK(rows.back().Sequence == 61);
		}

		SUBCASE("a row that left the table cannot be closed")
		{
			AgentActivityLog evicted;
			const auto old = evicted.Begin("engine.ping", "a", Json::Document::object(), now, wall);
			for (int index = 0; index < 260; ++index)
				(void)evicted.Begin("engine.ping", "a", Json::Document::object(), now, wall);
			// Must not crash and must not push a new row in: the request is gone from
			// the table, and a stale row is worth less than a recent one.
			evicted.Finish(old, MakeResultResponse(Json::Document(1), Json::Document::object()));
			CHECK(evicted.Snapshot().size() == AgentActivityLog::Capacity);
		}

		SUBCASE("the clients seen in the last ten seconds are the distinct ones")
		{
			AgentActivityLog clients;
			(void)clients.Begin("engine.ping", "basaltctl/1.0", Json::Document::object(), now, wall);
			(void)clients.Begin("engine.ping", "MCP Inspector/0.9", Json::Document::object(), now, wall);
			(void)clients.Begin("engine.ping", "basaltctl/1.0", Json::Document::object(), now, wall);

			const std::vector<std::string> active = clients.ActiveClients(std::chrono::seconds(10));
			CHECK(active.size() == 2);

			// Nothing is older than a millisecond here, so a window that has already
			// closed sees nobody.
			CHECK(clients.ActiveClients(std::chrono::seconds(0)).empty());
		}

		SUBCASE("Clear empties the table")
		{
			(void)log.Begin("engine.ping", "a", Json::Document::object(), now, wall);
			CHECK_FALSE(log.Snapshot().empty());
			log.Clear();
			CHECK(log.Snapshot().empty());
			CHECK(log.ActiveClients(std::chrono::seconds(10)).empty());
		}
	}

	TEST_CASE("Editor: agent activity records what the editor is asked")
	{
		Basalt::Testing::HeadlessEditorFixture fixture;
		fixture.Start();
		REQUIRE_MESSAGE(fixture.IsRunning(), "the headless editor is running");

		SUBCASE("a request over HTTP has a row that says how it ended")
		{
			const Json::Document params = Params(R"({"Name":"Recorded"})");
			const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("entity.create", &params);
			CHECK(reply.Status == 200);

			const std::vector<AgentActivityEntry> rows = fixture.GetEditorLayer().GetRpcDispatcher()->GetActivity().Snapshot();
			REQUIRE_MESSAGE(!rows.empty(), "the request was recorded");
			CHECK(rows[0].Method == "entity.create");
			CHECK(rows[0].Ok);
			CHECK(rows[0].Status == "OK");
			CHECK_FALSE(rows[0].Pending);
			CHECK(rows[0].Summary.find("Recorded") != std::string::npos);
			// The fixture connects over HTTP with its own User-Agent, which is the client
			// column's source.
			CHECK_FALSE(rows[0].Client.empty());
		}

		SUBCASE("a refused request is recorded with the error it got")
		{
			const Json::Document params = Params(R"({"Entity":"not-a-uuid"})");
			(void)fixture.Call("entity.get", &params);

			const std::vector<AgentActivityEntry> rows = fixture.GetEditorLayer().GetRpcDispatcher()->GetActivity().Snapshot();
			REQUIRE_MESSAGE(!rows.empty(), "the refusal was recorded");
			CHECK(rows[0].Method == "entity.get");
			CHECK_FALSE(rows[0].Ok);
			CHECK(rows[0].Status == "ValidationFailed");
		}

		SUBCASE("the first request of a session opens the panel")
		{
			// Section 10.3: an agent that starts talking to the editor gets its activity on
			// screen without anyone finding it in the View menu.
			EditorPanel* panel = nullptr;
			for (EditorPanel* candidate : fixture.GetEditorLayer().GetPanels())
			{
				if (candidate != nullptr && std::string(candidate->GetName()) == "Agent Activity") panel = candidate;
			}
			REQUIRE_MESSAGE(panel != nullptr, "the panel exists");
			CHECK_FALSE(panel->IsOpen);

			const Json::Document none = Params("{}");
			(void)fixture.Call("engine.ping", &none);
			CHECK_MESSAGE(panel->IsOpen, "the request opened the panel");
		}

		SUBCASE("Clear empties the table a running editor fills")
		{
			fixture.GetEditorLayer().GetRpcDispatcher()->GetActivity().Clear();
			CHECK(fixture.GetEditorLayer().GetRpcDispatcher()->GetActivity().Snapshot().empty());
		}

		SUBCASE("the panel is in the View menu's list under its own name")
		{
			bool found = false;
			for (EditorPanel* panel : fixture.GetEditorLayer().GetPanels())
			{
				if (panel != nullptr && std::string(panel->GetName()) == "Agent Activity")
				{
					found = true;
					CHECK_FALSE(panel->IsOpenByDefault());
				}
			}
			CHECK_MESSAGE(found, "section 10.3.9's panel exists");
		}

		fixture.Stop();
	}
}
