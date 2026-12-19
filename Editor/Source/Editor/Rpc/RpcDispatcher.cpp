#include "RpcDispatcher.h"

#include "../EditorContext.h"
#include "Basalt/Core/Log.h"

#include <exception>
#include <utility>

namespace Basalt::Editor
{
	namespace
	{
		// Section 11.3.5's `data.State`, which is exactly these three names.
		// PlayState is not reflected -- it is editor state, not a component field --
		// so the names are written here.
		const char* PlayStateName(PlayState state)
		{
			switch (state)
			{
				case PlayState::Edit:
					return "Edit";
				case PlayState::Playing:
					return "Playing";
				case PlayState::Paused:
					return "Paused";
			}
			return "Edit";
		}
	} // namespace

	RpcDispatcher::RpcDispatcher(EditorContext& context, CommandRegistry& registry, const IClock* clock)
		: m_Context(context),
		  m_Registry(registry),
		  m_Clock(clock)
	{
	}

	RpcDispatcher::~RpcDispatcher()
	{
		// A promise destroyed without a value makes the waiting thread throw
		// std::future_error, so everything still queued is answered before the
		// members go. CancelAll is the normal way here; this is the one that runs
		// when a test forgets it.
		std::deque<std::shared_ptr<PendingRequest>> leftover;
		{
			std::scoped_lock lock(m_Mutex);
			leftover.swap(m_Queue);
		}
		for (const std::shared_ptr<PendingRequest>& request : leftover)
		{
			CompleteWithError(request, RpcBusy("editor shutting down", "ShuttingDown"));
		}
		for (Continuation& continuation : m_Continuations)
		{
			CompleteWithError(continuation.Request, RpcBusy("editor shutting down", "ShuttingDown"));
		}
		m_Continuations.clear();
	}

	std::future<Json::Document> RpcDispatcher::Enqueue(PendingRequest request)
	{
		// Section 10.3.9's table gets its row before the request is queued, so a
		// request that is still waiting is on screen as pending rather than appearing
		// all at once when it finishes.
		request.Activity = m_Activity.Begin(
			request.Method, request.ClientName, request.Params, std::chrono::steady_clock::now(), std::chrono::system_clock::now());

		std::shared_ptr<PendingRequest> shared = std::make_shared<PendingRequest>(std::move(request));
		{
			std::scoped_lock lock(m_Mutex);
			m_Queue.push_back(shared);
		}
		m_Enqueued.notify_one();
		return shared->Response.get_future();
	}

	size_t RpcDispatcher::GetQueueSize() const
	{
		std::scoped_lock lock(m_Mutex);
		return m_Queue.size();
	}

	size_t RpcDispatcher::GetContinuationCount() const
	{
		return m_Continuations.size();
	}

	void RpcDispatcher::Complete(const std::shared_ptr<PendingRequest>& request, const Json::Document& result)
	{
		// Counted here rather than where the handler returns, because a command that
		// answered over a frame continuation is answered here: 13-Testing.md section
		// 13.6.3 counts commands that a test saw succeed, and a thumbnail or a play
		// step is only known to have succeeded once its answer went out.
		m_Registry.RecordCall(request->Method, true);
		m_Activity.Finish(request->Activity, MakeResultResponse(request->Id, result));
		// Marking the request done is what stops a continuation that runs after the
		// deadline from fulfilling a promise that is already fulfilled.
		if (request->Cancelled != nullptr) request->Cancelled->store(true, std::memory_order_release);
		try
		{
			request->Response.set_value(MakeResultResponse(request->Id, result));
		}
		catch (const std::exception& exception)
		{
			// Already answered: the deadline passed and the HTTP thread gave up.
			BS_CORE_TRACE_TAG("Rpc", "response for '{}' was already given up on: {}", request->Method, exception.what());
		}
	}

	void RpcDispatcher::CompleteWithError(const std::shared_ptr<PendingRequest>& request, const RpcErrorObject& error)
	{
		m_Registry.RecordCall(request->Method, false);
		m_Activity.Finish(request->Activity, MakeErrorResponse(request->Id, error));
		if (request->Cancelled != nullptr) request->Cancelled->store(true, std::memory_order_release);
		try
		{
			request->Response.set_value(MakeErrorResponse(request->Id, error));
		}
		catch (const std::exception& exception)
		{
			BS_CORE_TRACE_TAG("Rpc", "response for '{}' was already given up on: {}", request->Method, exception.what());
		}
	}

	std::optional<RpcErrorObject> RpcDispatcher::CheckPreconditions(const std::shared_ptr<PendingRequest>& request) const
	{
		const RpcCommandInfo* info = m_Registry.Find(request->Method);
		if (info == nullptr) return MakeRpcError(RpcErrorCode::MethodNotFound, "unknown method '" + request->Method + "'");

		// Shutdown first: nothing runs, whatever the command asks for.
		if (IsCancelling()) return RpcBusy(m_CancelMessage, "ShuttingDown");

		if (m_BusyCheck != nullptr)
		{
			if (RpcErrorObject busy = m_BusyCheck(info->Method, info->Flags); !busy.Message.empty()) return busy;
		}

		const RpcCommandFlags flags = info->Flags;
		if (HasFlag(flags, RpcCommandFlag::RequiresProject) && !m_Context.IsProjectOpen())
		{
			return RpcInvalidState("Edit", "no project open");
		}
		if (HasFlag(flags, RpcCommandFlag::EditOnly) && m_Context.IsPlaying())
		{
			return RpcInvalidState(PlayStateName(m_Context.GetPlayState()), "only available in Edit");
		}
		if (HasFlag(flags, RpcCommandFlag::RequiresPlay) && !m_Context.IsPlaying())
		{
			return RpcInvalidState(PlayStateName(m_Context.GetPlayState()), "not playing");
		}
		return std::nullopt;
	}

	void RpcDispatcher::ProcessQueue()
	{
		// Section 11.2.4: the budget is measured from the first request this call
		// runs, and at least one request always runs so an empty or slow clock
		// cannot starve the queue.
		const auto started = m_Clock != nullptr ? m_Clock->Now() : IClock::GetSteadyClock().Now();
		size_t ran = 0;

		for (;;)
		{
			std::shared_ptr<PendingRequest> request;
			{
				std::scoped_lock lock(m_Mutex);
				if (m_Paused) return;
				if (m_Queue.empty()) return;
				// Step 3: 8 ms have passed and at least one request ran.
				const double now = m_Clock != nullptr ? m_Clock->Now() : IClock::GetSteadyClock().Now();
				if (ran > 0 && (now - started) * 1000.0 >= static_cast<double>(FrameBudget.count())) return;
				request = m_Queue.front();
				m_Queue.pop_front();
			}

			// Step 4: the HTTP thread already gave up on it.
			if (request->IsCancelled())
			{
				m_Dropped.fetch_add(1, std::memory_order_relaxed);
				m_Activity.Abandon(request->Activity, "timeout");
				continue;
			}

			// Steps 5 and 6.
			if (const std::optional<RpcErrorObject> blocked = CheckPreconditions(request))
			{
				CompleteWithError(request, *blocked);
				continue;
			}

			const RpcCommandInfo* info = m_Registry.Find(request->Method);
			const RpcHandler* handler = m_Registry.FindHandler(request->Method);
			if (info == nullptr || handler == nullptr || !*handler)
			{
				CompleteWithError(request, MethodNotFound(request->Method, m_Registry.Suggest(request->Method)));
				continue;
			}

			++ran;

			RpcHandlerResult result;
			try
			{
				result = (*handler)(m_Context, request->Params);
			}
			catch (const std::exception& exception)
			{
				// Section 11.2.3: the editor keeps running.
				BS_CORE_CRITICAL_TAG("Rpc", "handler '{}' threw: {}", request->Method, exception.what());
				RpcErrorObject error = MakeRpcError(RpcErrorCode::InternalError, exception.what());
				error.Data["ErrorCode"] = "Exception";
				CompleteWithError(request, error);
				continue;
			}
			catch (...)
			{
				BS_CORE_CRITICAL_TAG("Rpc", "handler '{}' threw something that is not an exception", request->Method);
				CompleteWithError(request, MakeRpcError(RpcErrorCode::InternalError, "handler threw a non-standard exception"));
				continue;
			}

			if (result.Status == RpcStatus::Pending)
			{
				m_Continuations.push_back(Continuation{ request, std::move(result.Frame) });
				continue;
			}

			const bool success = result.Value.IsOk();
			if (success)
			{
				Complete(request, result.Value.GetValue());
			}
			else if (result.WireError.has_value())
			{
				CompleteWithError(request, *result.WireError);
			}
			else
			{
				CompleteWithError(request, FromEngineError(result.Value.GetError()));
			}
		}
	}

	void RpcDispatcher::UpdateContinuations()
	{
		if (m_Continuations.empty()) return;

		// Section 11.2.4: in insertion order. A vector is swapped out first, so a
		// continuation that enqueues work -- or another request that completes in
		// this same frame -- cannot invalidate the loop.
		std::vector<Continuation> batch;
		batch.swap(m_Continuations);

		for (Continuation& entry : batch)
		{
			if (entry.Request->IsCancelled())
			{
				m_Dropped.fetch_add(1, std::memory_order_relaxed);
				m_Activity.Abandon(entry.Request->Activity, "timeout");
				continue;
			}
			if (!entry.Function)
			{
				CompleteWithError(entry.Request, MakeRpcError(RpcErrorCode::InternalError, "pending request has no continuation"));
				continue;
			}

			ContinuationAnswer answer;
			try
			{
				answer = entry.Function(m_Context);
			}
			catch (const std::exception& exception)
			{
				BS_CORE_CRITICAL_TAG("Rpc", "continuation of '{}' threw: {}", entry.Request->Method, exception.what());
				CompleteWithError(entry.Request, MakeRpcError(RpcErrorCode::InternalError, exception.what()));
				continue;
			}

			switch (answer.Which)
			{
				case ContinuationAnswer::Kind::Pending:
					// "Still pending": the request goes back for the next frame rather than
					// being dropped. Dropping it here would destroy its promise, and the
					// waiting HTTP thread would see a broken promise instead of an answer.
					m_Continuations.push_back(std::move(entry));
					continue;
				case ContinuationAnswer::Kind::Value:
					Complete(entry.Request, answer.Value);
					continue;
				case ContinuationAnswer::Kind::Error:
					CompleteWithError(entry.Request, answer.Error);
					continue;
			}
		}
	}

	void RpcDispatcher::CancelAll(RpcErrorCode code, std::string message)
	{
		std::deque<std::shared_ptr<PendingRequest>> queued;
		{
			std::scoped_lock lock(m_Mutex);
			m_Cancelling = true;
			m_CancelCode = code;
			m_CancelMessage = std::move(message);
			queued.swap(m_Queue);
		}

		for (const std::shared_ptr<PendingRequest>& request : queued)
		{
			CompleteWithError(request, RpcBusy(m_CancelMessage, "ShuttingDown"));
		}

		// Continuations answer the same way: their HTTP threads are still waiting.
		std::vector<Continuation> pending;
		pending.swap(m_Continuations);
		for (Continuation& entry : pending)
		{
			CompleteWithError(entry.Request, RpcBusy(m_CancelMessage, "ShuttingDown"));
		}
	}
} // namespace Basalt::Editor
