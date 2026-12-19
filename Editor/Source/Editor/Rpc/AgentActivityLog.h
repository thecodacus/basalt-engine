// The Agent Activity log, docs/design/10-Editor.md section 10.3.9: the record of
// the last RPC requests the dispatcher ran, which the panel draws.
//
// The rows are written by whoever enqueues a request -- the HTTP threads, through
// `RpcDispatcher::Enqueue` -- and finished on the main thread when the answer
// exists, so the store is guarded by its own mutex and nothing here calls back
// into the editor. A row that is still open shows `...` until it is answered,
// dropped or cancelled.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "RpcError.h"
#include "RpcProtocol.h"

#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	// One row of the table. Copies are handed to the panel; the log owns the only
	// authoritative version.
	struct AgentActivityEntry
	{
		uint64_t Sequence = 0;
		// Wall clock, for the time column, and a steady clock start for the duration:
		// the wall clock jumps when the system does and a duration must not.
		std::chrono::system_clock::time_point Time{};
		std::chrono::steady_clock::time_point Start{};
		std::string Client;
		std::string Method;
		// The first 80 characters of the compact params JSON, for the table.
		std::string Summary;
		// The whole params document and the whole answer, each cut at DetailLimit.
		std::string ParamsJson;
		std::string DetailJson;
		double DurationMs = 0.0;
		// `OK`, the error's `data.Name`, or `...` while the request is open.
		std::string Status = "...";
		bool Pending = true;
		bool Ok = true;
	};

	// Section 10.3.9's table, newest last in storage and newest first when copied.
	class AgentActivityLog
	{
	public:
		// The table holds the last 200 requests and the detail pane shows at most
		// 64 KB of each document.
		static constexpr size_t Capacity = 200;
		static constexpr size_t DetailLimit = size_t{ 64 } * 1024;
		static constexpr size_t SummaryLimit = 80;

		// Opens a row for a request that has not been answered yet. Thread-safe.
		[[nodiscard]] std::shared_ptr<AgentActivityEntry> Begin(const std::string& method, const std::string& client,
			const Json::Document& params, std::chrono::steady_clock::time_point start, std::chrono::system_clock::time_point wall);

		// Closes a row with the full JSON-RPC answer: `OK` for a result, the error
		// name otherwise.
		void Finish(const std::shared_ptr<AgentActivityEntry>& entry, const Json::Document& answer);

		// Closes a row with a refused request.
		void Fail(const std::shared_ptr<AgentActivityEntry>& entry, const RpcErrorObject& error);

		// Closes a row that will never be answered, because the client gave up or
		// the editor is shutting down.
		void Abandon(const std::shared_ptr<AgentActivityEntry>& entry, const std::string& status);

		void Clear();

		// Copies of the rows, newest first.
		[[nodiscard]] std::vector<AgentActivityEntry> Snapshot() const;

		// How many rows the log has opened, including the ones the 200-row cap has
		// dropped. A counter, so a caller can ask "did anything arrive?" every frame
		// without copying the table.
		[[nodiscard]] uint64_t TotalRecorded() const;

		// The distinct clients seen in the last `window` -- section 10.3.9's
		// "connected clients", which is the only thing an HTTP server can see of a
		// client that holds no connection open.
		[[nodiscard]] std::vector<std::string> ActiveClients(std::chrono::seconds window) const;

		// Dumps `document` and cuts it at DetailLimit, marking the cut. A document
		// that does not dump shows the exception's text rather than nothing.
		[[nodiscard]] static std::string Truncate(const Json::Document& document);

	private:
		void FinishLocked(const std::shared_ptr<AgentActivityEntry>& entry, const std::string& detail, const std::string& status, bool ok);

		mutable std::mutex m_Mutex;
		// Oldest first; the front is dropped once the log is full.
		std::deque<std::shared_ptr<AgentActivityEntry>> m_Entries;
		uint64_t m_NextSequence = 1;
	};
} // namespace Basalt::Editor
