#include "AgentActivityLog.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <utility>

namespace Basalt::Editor
{
	namespace
	{
		// The name of the error a response carries, which is what the status column
		// shows: `data.Name` when there is one, the numeric code otherwise.
		std::string ErrorNameOf(const Json::Document& answer)
		{
			if (!answer.contains("error") || !answer["error"].is_object()) return "OK";
			const Json::Document& error = answer["error"];
			if (error.contains("data") && error["data"].is_object() && error["data"].contains("Name") && error["data"]["Name"].is_string())
			{
				return error["data"]["Name"].get<std::string>();
			}
			if (error.contains("code") && error["code"].is_number_integer())
			{
				return fmt::format("code {}", error["code"].get<int64_t>());
			}
			return "Error";
		}
	} // namespace

	std::string AgentActivityLog::Truncate(const Json::Document& document)
	{
		std::string text;
		try
		{
			text = Json::Dump(document);
		}
		catch (const std::exception& exception)
		{
			return fmt::format("<not dumpable: {}>", exception.what());
		}
		if (text.size() <= DetailLimit) return text;
		return text.substr(0, DetailLimit) + fmt::format("\n... truncated at {} KB", DetailLimit / 1024);
	}

	std::shared_ptr<AgentActivityEntry> AgentActivityLog::Begin(const std::string& method, const std::string& client,
		const Json::Document& params, std::chrono::steady_clock::time_point start, std::chrono::system_clock::time_point wall)
	{
		auto entry = std::make_shared<AgentActivityEntry>();
		entry->Method = method;
		entry->Client = client;
		entry->Start = start;
		entry->Time = wall;

		const std::string compact = Json::DumpCompact(params);
		entry->Summary = compact.size() <= SummaryLimit ? compact : compact.substr(0, SummaryLimit) + "...";
		entry->ParamsJson = Truncate(params);

		{
			std::scoped_lock lock(m_Mutex);
			entry->Sequence = m_NextSequence++;
			m_Entries.push_back(entry);
			while (m_Entries.size() > Capacity)
				m_Entries.pop_front();
		}
		return entry;
	}

	void AgentActivityLog::Finish(const std::shared_ptr<AgentActivityEntry>& entry, const Json::Document& answer)
	{
		if (entry == nullptr) return;
		const std::string status = ErrorNameOf(answer);
		FinishLocked(entry, Truncate(answer), status, status == "OK");
	}

	void AgentActivityLog::Fail(const std::shared_ptr<AgentActivityEntry>& entry, const RpcErrorObject& error)
	{
		if (entry == nullptr) return;
		Json::Document answer = MakeErrorResponse(Json::Document(nullptr), error);
		Finish(entry, answer);
	}

	void AgentActivityLog::Abandon(const std::shared_ptr<AgentActivityEntry>& entry, const std::string& status)
	{
		if (entry == nullptr) return;
		FinishLocked(entry, "<the request was dropped: no answer was ever given>", status, false);
	}

	void AgentActivityLog::FinishLocked(
		const std::shared_ptr<AgentActivityEntry>& entry, const std::string& detail, const std::string& status, bool ok)
	{
		std::scoped_lock lock(m_Mutex);
		// The row may already be gone: the log holds 200 rows and a slow request can
		// outlive 200 newer ones. Its detail is not worth pushing a newer row out.
		const auto found = std::find(m_Entries.begin(), m_Entries.end(), entry);
		if (found == m_Entries.end()) return;

		(*found)->DetailJson = detail;
		(*found)->Status = status;
		(*found)->Ok = ok;
		(*found)->Pending = false;
		(*found)->DurationMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - (*found)->Start).count();
	}

	void AgentActivityLog::Clear()
	{
		std::scoped_lock lock(m_Mutex);
		m_Entries.clear();
		// The sequence keeps counting: it answers "has anything arrived since last
		// time?", and a cleared table must not look like a fresh session.
	}

	uint64_t AgentActivityLog::TotalRecorded() const
	{
		std::scoped_lock lock(m_Mutex);
		return m_NextSequence - 1;
	}

	std::vector<AgentActivityEntry> AgentActivityLog::Snapshot() const
	{
		std::scoped_lock lock(m_Mutex);
		std::vector<AgentActivityEntry> rows;
		rows.reserve(m_Entries.size());
		for (auto it = m_Entries.rbegin(); it != m_Entries.rend(); ++it)
		{
			if (*it != nullptr) rows.push_back(**it);
		}
		return rows;
	}

	std::vector<std::string> AgentActivityLog::ActiveClients(std::chrono::seconds window) const
	{
		const auto now = std::chrono::system_clock::now();
		std::vector<std::string> clients;
		std::scoped_lock lock(m_Mutex);
		for (const std::shared_ptr<AgentActivityEntry>& entry : m_Entries)
		{
			if (entry == nullptr || entry->Client.empty()) continue;
			if (now - entry->Time > window) continue;
			if (std::find(clients.begin(), clients.end(), entry->Client) == clients.end()) clients.push_back(entry->Client);
		}
		return clients;
	}
} // namespace Basalt::Editor
