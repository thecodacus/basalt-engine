// The RPC dispatcher, docs/design/11-AgentControl.md section 11.2.4.
//
// The HTTP worker threads never touch editor state. They parse a request, hand
// it over here and wait on a future; the main thread runs the queue once per
// frame inside a budget, which is what keeps a burst of requests from stalling
// the frame and lets a frame-spanning command make progress across frames.

#pragma once

#include "AgentActivityLog.h"
#include "Basalt/Core/Clock.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "CommandRegistry.h"
#include "RpcError.h"
#include "RpcProtocol.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	class EditorContext;

	// Section 11.2.4's PendingRequest. The `Response` promise is fulfilled by
	// the main thread; `Cancelled` is set by the HTTP thread when the deadline
	// passes, which is how a request that is still queued is dropped without the
	// main thread ever having to interrupt a handler.
	struct PendingRequest
	{
		Json::Document Id;
		std::string Method;
		Json::Document Params;
		std::chrono::steady_clock::time_point Deadline{};
		std::string ClientName;
		std::promise<Json::Document> Response;
		// The Agent Activity row for this request (10-Editor.md section 10.3.9). The
		// dispatcher opens it in `Enqueue` and closes it when the answer exists; a
		// request built inside a test has none until it is enqueued.
		std::shared_ptr<AgentActivityEntry> Activity;
		std::shared_ptr<std::atomic<bool>> Cancelled = std::make_shared<std::atomic<bool>>(false);

		[[nodiscard]] bool IsCancelled() const { return Cancelled != nullptr && Cancelled->load(std::memory_order_acquire); }
	};

	// The dispatcher of section 11.2.1. Owned by EditorLayer.
	//
	// `Enqueue` is called from HTTP worker threads and takes a lock; everything
	// else runs on the main thread. The registry and the context outlive it.
	class RpcDispatcher
	{
	public:
		// The frame budget of section 11.2.4: 8 ms of handler time per
		// ProcessQueue call, and at least one request always runs.
		static constexpr std::chrono::milliseconds FrameBudget{ 8 };

		// The default `_timeoutMs` of section 11.2.4 and its bounds.
		static constexpr int32_t DefaultTimeoutMs = 120000;
		static constexpr int32_t MinTimeoutMs = 1000;
		static constexpr int32_t MaxTimeoutMs = 3600000;

		explicit RpcDispatcher(EditorContext& context, CommandRegistry& registry, const IClock* clock = nullptr);
		~RpcDispatcher();

		RpcDispatcher(const RpcDispatcher&) = delete;
		RpcDispatcher& operator=(const RpcDispatcher&) = delete;

		// Section 11.2.1: appends to the FIFO queue and hands back a future for
		// the full JSON-RPC response object. Thread-safe. `deadline` is when the
		// HTTP thread stops waiting.
		[[nodiscard]] std::future<Json::Document> Enqueue(PendingRequest request);

		// Section 10.1.1 step 1: run queued requests within the frame budget.
		void ProcessQueue();

		// Section 10.1.1 step 6: advance the frame-spanning requests.
		void UpdateContinuations();

		// The Agent Activity "Pause agent" toggle (section 11.2.4). While paused
		// no request starts; continuations still progress.
		void SetPaused(bool paused) { m_Paused = paused; }
		[[nodiscard]] bool IsPaused() const { return m_Paused; }

		// Section 10.1.1 shutdown step 2: every queued and pending request is
		// answered with that error. `ProcessQueue` afterwards answers newly
		// arriving ones the same way.
		void CancelAll(RpcErrorCode code, std::string message);
		[[nodiscard]] bool IsCancelling() const { return m_Cancelling; }
		// The error every refused request gets once shutdown started.
		[[nodiscard]] RpcErrorCode GetCancelCode() const { return m_CancelCode; }

		// True when the editor is refusing work: shutdown started, or a job owns
		// the machinery the command needs (section 11.2.4's Busy rules). Jobs
		// install this when they arrive in M10.5 and M10.6; nothing installs it
		// before then.
		void SetBusyCheck(std::function<RpcErrorObject(const std::string& method, RpcCommandFlags flags)> check)
		{
			m_BusyCheck = std::move(check);
		}

		// The Agent Activity table of section 10.3.9. Owned here because the
		// dispatcher is the only thing that sees every request arrive and every
		// answer leave.
		[[nodiscard]] AgentActivityLog& GetActivity() { return m_Activity; }

		[[nodiscard]] size_t GetQueueSize() const;
		[[nodiscard]] size_t GetContinuationCount() const;
		// Requests the queue dropped because their deadline passed. A test reads
		// it; nothing else should need it.
		[[nodiscard]] uint64_t GetDroppedCount() const { return m_Dropped.load(std::memory_order_relaxed); }

	private:
		// A frame-spanning request's open call (section 11.2.4 flag F). The name is
		// the dispatcher's own: the registry's answer type is `FrameContinuation`.
		struct Continuation
		{
			std::shared_ptr<PendingRequest> Request;
			FrameContinuation Function;
		};

		// Answers a request through its promise with the full JSON-RPC response
		// object (section 11.2.1: the promise holds the response, not the payload),
		// and marks the request done so a late continuation cannot answer twice.
		void Complete(const std::shared_ptr<PendingRequest>& request, const Json::Document& result);
		void CompleteWithError(const std::shared_ptr<PendingRequest>& request, const RpcErrorObject& error);

		// Section 11.2.4 steps 5 and 6: the Busy rules and the P/E/R
		// preconditions. Empty when the request may run.
		[[nodiscard]] std::optional<RpcErrorObject> CheckPreconditions(const std::shared_ptr<PendingRequest>& request) const;

		EditorContext& m_Context;
		CommandRegistry& m_Registry;
		// The clock the frame budget is measured on. Section 11.2.4 measures it, so
		// a test with the FakeClock of 13-Testing.md section 13.2.5 decides how many
		// requests fit in a frame; null is the process steady clock.
		const IClock* m_Clock = nullptr;

		// Guards the queue, the cancellation flag and the pause flag. Nothing else is
		// taken under it, and no handler runs while it is held: the HTTP threads only
		// ever want the queue.
		mutable std::mutex m_Mutex;
		std::deque<std::shared_ptr<PendingRequest>> m_Queue;
		// Signalled by Enqueue so a headless editor's idle loop can sleep instead of
		// spinning (section 11.2.4's frame pacing).
		std::condition_variable m_Enqueued;

		std::vector<Continuation> m_Continuations;
		AgentActivityLog m_Activity;
		bool m_Paused = false;
		std::function<RpcErrorObject(const std::string& method, RpcCommandFlags flags)> m_BusyCheck;

		// Shutdown: set by CancelAll, read by ProcessQueue. Main thread only.
		bool m_Cancelling = false;
		RpcErrorCode m_CancelCode = RpcErrorCode::Busy;
		std::string m_CancelMessage;
		std::atomic<uint64_t> m_Dropped{ 0 };
	};
} // namespace Basalt::Editor
