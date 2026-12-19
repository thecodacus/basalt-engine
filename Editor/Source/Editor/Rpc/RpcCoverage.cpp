#include "RpcCoverage.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <set>

namespace Basalt::Editor
{
	namespace
	{
		struct Counters
		{
			// Every method some registry registered, whether or not it was ever
			// called: a command with no test is the one this gate exists to find, so
			// its name cannot depend on someone having called it.
			std::set<std::string> Methods;
			std::map<std::string, RpcCoverageEntry> Entries;
			std::map<std::string, RpcCoverageDeferral> Deferred;
		};

		Counters& CountersOf()
		{
			// Function-local and therefore initialised on first use, which is what a
			// registry registers into from a static initialiser would otherwise need.
			static Counters counters;
			return counters;
		}

		std::mutex& MutexOf()
		{
			static std::mutex mutex;
			return mutex;
		}
	} // namespace

	void RecordRpcMethod(const std::string& method)
	{
		const std::scoped_lock lock(MutexOf());
		Counters& counters = CountersOf();
		counters.Methods.insert(method);
		counters.Entries.try_emplace(method);
		counters.Entries[method].Method = method;
	}

	void DeferRpcCoverage(std::string method, std::string until, std::string reason)
	{
		const std::scoped_lock lock(MutexOf());
		// The key is copied before `method` moves into the entry: emplace would read the
		// key and move the source in unsequenced order.
		const std::string key = method;
		CountersOf().Deferred.emplace(key, RpcCoverageDeferral{ method, std::move(until), std::move(reason) });
	}

	void RecordRpcCall(const std::string& method, bool success)
	{
		const std::scoped_lock lock(MutexOf());
		Counters& counters = CountersOf();
		RpcCoverageEntry& entry = counters.Entries[method];
		entry.Method = method;
		if (success)
			++entry.Success;
		else
			++entry.Error;
	}

	RpcCoverageSummary SummarizeRpcCoverage()
	{
		const std::scoped_lock lock(MutexOf());
		const Counters& counters = CountersOf();

		RpcCoverageSummary summary;
		// The map is ordered by method, which is the order the report lists them in.
		for (const auto& deferred : counters.Deferred)
			summary.Deferred.push_back(deferred.second);

		for (const std::string& method : counters.Methods)
		{
			const auto found = counters.Entries.find(method);
			RpcCoverageEntry entry = found == counters.Entries.end() ? RpcCoverageEntry{} : found->second;
			entry.Method = method;
			summary.Entries.push_back(entry);

			// A deferred command is out of the gate's reach: it cannot have the call it
			// is missing until the milestone the entry names.
			if (counters.Deferred.count(method) != 0) continue;

			if (entry.Success == 0 || entry.Error == 0)
			{
				std::string missing;
				if (entry.Success == 0) missing += "no successful call";
				if (entry.Error == 0)
				{
					if (!missing.empty()) missing += ", ";
					missing += "no error-path call";
				}
				summary.Incomplete.push_back(fmt::format("{} ({})", method, missing));
			}
		}
		return summary;
	}

	Json::Document BuildRpcCoverageReport(const RpcCoverageSummary& summary)
	{
		Json::Document document = Json::Document::object();
		document["Format"] = "RpcCoverage";
		document["Version"] = 1;
		document["Total"] = summary.Entries.size();

		// The deferred commands are reported under `Deferred`, not as missing: the
		// report says what the gate asked for and what it let through, and the two
		// together account for every command.
		std::set<std::string> deferredMethods;
		for (const RpcCoverageDeferral& entry : summary.Deferred)
			deferredMethods.insert(entry.Method);

		uint64_t covered = 0;
		Json::Document missing = Json::Document::array();
		for (const RpcCoverageEntry& entry : summary.Entries)
		{
			if (deferredMethods.count(entry.Method) != 0) continue;
			// "Covered" counts the commands that have both kinds of call, which is
			// what the gate asks for; a command with one of them is still incomplete.
			const bool complete = entry.Success > 0 && entry.Error > 0;
			if (complete)
			{
				++covered;
				continue;
			}
			if (entry.Success == 0) missing.push_back(fmt::format("{} (Success)", entry.Method));
			if (entry.Error == 0) missing.push_back(fmt::format("{} (Error)", entry.Method));
		}
		std::sort(missing.begin(), missing.end());

		document["Covered"] = covered;
		document["Missing"] = std::move(missing);

		Json::Document deferred = Json::Document::array();
		for (const RpcCoverageDeferral& entry : summary.Deferred)
		{
			Json::Document item = Json::Document::object();
			item["Method"] = entry.Method;
			item["Until"] = entry.Until;
			item["Reason"] = entry.Reason;
			deferred.push_back(std::move(item));
		}
		document["Deferred"] = std::move(deferred);
		return document;
	}
} // namespace Basalt::Editor
