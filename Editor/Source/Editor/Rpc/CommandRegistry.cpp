#include "CommandRegistry.h"

#include "../EditorContext.h"
#include "Basalt/Core/Log.h"
#include "RpcCoverage.h"

#include <algorithm>

namespace Basalt::Editor
{
	RpcHandlerResult RpcHandlerResult::Ok(Json::Document value)
	{
		RpcHandlerResult result;
		result.Status = RpcStatus::Completed;
		result.Value = std::move(value);
		return result;
	}

	RpcHandlerResult RpcHandlerResult::Failed(const Error& error)
	{
		RpcHandlerResult result;
		result.Status = RpcStatus::Completed;
		result.Value = error;
		return result;
	}

	RpcHandlerResult RpcHandlerResult::FailedWith(RpcErrorObject error)
	{
		RpcHandlerResult result;
		result.Status = RpcStatus::Completed;
		result.WireError = std::move(error);
		// `Value` still holds its default error: a handler that answered failed has
		// no value, and -32603 is what a reader of `Value` alone would conclude --
		// which is only read once `WireError` is absent.
		return result;
	}

	RpcHandlerResult RpcHandlerResult::Deferred(FrameContinuation continuation)
	{
		RpcHandlerResult result;
		result.Status = RpcStatus::Pending;
		result.Frame = std::move(continuation);
		return result;
	}

	RpcHandlerResult RpcHandlerResult::Continue(ContinuationAnswer answer)
	{
		// The handler stays Pending either way: an answer of Pending leaves the request
		// open, and the other two are what the dispatcher sends for this frame.
		RpcHandlerResult result;
		result.Status = RpcStatus::Pending;
		result.Frame = [answer = std::move(answer)](EditorContext&) { return answer; };
		return result;
	}

	void CommandRegistry::Register(RpcCommandInfo info, RpcHandler handler)
	{
		// The key is copied out first: `emplace(info.Method, Entry{ std::move(info), … })`
		// would read the key and move the source in unsequenced order, which stores an
		// empty method name -- every command would be unfindable.
		const std::string method = info.Method;
		const auto [iterator, inserted] = m_Commands.emplace(method, Entry{ std::move(info), std::move(handler) });
		if (!inserted)
		{
			BS_CORE_VERIFY(false, "command '{}' is registered twice", method);
			return;
		}

		// 13-Testing.md section 13.6.3: the coverage gate runs after the whole suite,
		// by which time every registry the tests built is gone, so the method is
		// recorded process-wide here.
		if (m_CoverageTracked) RecordRpcMethod(method);
	}

	const RpcCommandInfo* CommandRegistry::Find(std::string_view method) const
	{
		const auto found = m_Commands.find(std::string(method));
		return found == m_Commands.end() ? nullptr : &found->second.Info;
	}

	const RpcHandler* CommandRegistry::FindHandler(std::string_view method) const
	{
		const auto found = m_Commands.find(std::string(method));
		return found == m_Commands.end() ? nullptr : &found->second.Handler;
	}

	std::vector<const RpcCommandInfo*> CommandRegistry::List(std::string_view nameSpace) const
	{
		std::vector<const RpcCommandInfo*> commands;
		commands.reserve(m_Commands.size());
		for (const auto& [method, entry] : m_Commands)
		{
			if (!nameSpace.empty())
			{
				// "entity.create" is in the namespace "entity"; a method with no dot is
				// in none.
				// substr on a std::string key yields a temporary string, so the view is
				// taken from a named string and not from the expression.
				const std::string name = method.substr(0, method.find('.'));
				if (name != nameSpace) continue;
			}
			commands.push_back(&entry.Info);
		}
		// The map is already ordered by method, so this is sorted (section 11.2.1).
		return commands;
	}

	void CommandRegistry::RecordCall(std::string_view method, bool success)
	{
		CallCount& count = m_Calls[std::string(method)];
		++count.Calls;
		if (!success) ++count.Failures;
		if (m_CoverageTracked) RecordRpcCall(std::string(method), success);
	}

	CommandRegistry::CallCount CommandRegistry::GetCallCount(std::string_view method) const
	{
		const auto found = m_Calls.find(std::string(method));
		return found == m_Calls.end() ? CallCount{} : found->second;
	}

	std::vector<std::string> CommandRegistry::GetUncalledMethods() const
	{
		std::vector<std::string> uncalled;
		for (const auto& [method, entry] : m_Commands)
		{
			if (m_Calls.find(method) == m_Calls.end()) uncalled.push_back(method);
		}
		return uncalled;
	}

	// Levenshtein distance with an early exit past `limit`, which is what "within
	// edit distance 3" of section 11.2.3 means.
	static int EditDistance(std::string_view left, std::string_view right, int limit)
	{
		if (std::abs(static_cast<int>(left.size()) - static_cast<int>(right.size())) > limit) return limit + 1;

		std::vector<int> previous(right.size() + 1);
		std::vector<int> current(right.size() + 1);
		for (size_t j = 0; j <= right.size(); ++j)
			previous[j] = static_cast<int>(j);

		for (size_t i = 1; i <= left.size(); ++i)
		{
			current[0] = static_cast<int>(i);
			int best = current[0];
			for (size_t j = 1; j <= right.size(); ++j)
			{
				const int substitution = previous[j - 1] + (left[i - 1] == right[j - 1] ? 0 : 1);
				const int deletion = previous[j] + 1;
				const int insertion = current[j - 1] + 1;
				current[j] = std::min({ substitution, deletion, insertion });
				best = std::min(best, current[j]);
			}
			// The whole row is past the limit, so no cell in it can come back under it.
			if (best > limit) return limit + 1;
			previous = current;
		}
		return static_cast<int>(previous[right.size()]);
	}

	std::vector<std::string> CommandRegistry::Suggest(std::string_view method) const
	{
		struct Candidate
		{
			int Distance = 0;
			std::string Method;
		};

		std::vector<Candidate> candidates;
		for (const auto& [name, entry] : m_Commands)
		{
			const int distance = EditDistance(method, name, 3);
			if (distance <= 3) candidates.push_back({ distance, name });
		}

		// Closest first, then by name so the answer is stable between runs.
		std::stable_sort(candidates.begin(), candidates.end(),
			[](const Candidate& left, const Candidate& right)
			{
				if (left.Distance != right.Distance) return left.Distance < right.Distance;
				return left.Method < right.Method;
			});

		std::vector<std::string> suggestions;
		for (size_t index = 0; index < candidates.size() && index < 3; ++index)
			suggestions.push_back(std::move(candidates[index].Method));
		return suggestions;
	}
} // namespace Basalt::Editor
