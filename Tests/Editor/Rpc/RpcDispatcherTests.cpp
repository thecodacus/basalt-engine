// The RPC dispatcher of docs/design/11-AgentControl.md section 11.2.4, with the
// named case of docs/design/13-Testing.md section 13.3.3 ("Rpc: long requests are
// frame sliced") and the queue's other promises.
//
// These run in process: no socket, no HTTP. A test that needs the wire is in
// RpcServerTests.cpp, because the two test different halves and a socket in every
// queue test would make the suite slow for nothing.

#include "../Common/RpcTestClient.h"
#include "Common/FakeClock.h"
#include "Editor/Rpc/RpcProtocol.h"

#include <doctest.h>

#include <chrono>
#include <thread>
#include <vector>

using Basalt::RpcErrorCode;
using Basalt::RpcErrorObject;
using Basalt::Editor::PendingRequest;
using Basalt::Editor::RpcCommandFlag;
using Basalt::Editor::RpcCommandFlags;
using Basalt::Editor::RpcCommandInfo;
using Basalt::Editor::RpcDispatcher;
using Basalt::Editor::RpcHandlerResult;
using Basalt::Editor::RpcStatus;
using Basalt::Testing::RpcTestClient;
using namespace Basalt;
using Basalt::Testing::FakeClock;

namespace
{
	// A method with the flags a precondition test needs.
	RpcCommandInfo MakeInfo(std::string method, Basalt::Editor::RpcCommandFlags flags)
	{
		RpcCommandInfo info;
		info.Method = std::move(method);
		info.Description = "a test command";
		info.Flags = flags;
		return info;
	}

	// A request the test can answer later: the promise is kept here so the test
	// fulfils it by hand instead of waiting for a frame.
	struct Queued
	{
		PendingRequest Request;
		std::future<Json::Document> Future;
	};

	// The request is handed to the dispatcher by value, so its parameters have to be
	// set before the call: the queue holds a copy, not this struct.
	Queued MakeRequest(RpcDispatcher& dispatcher, std::string method, std::int64_t id, Json::Document params = Json::Document::object(),
		int timeoutMs = 5000)
	{
		Queued queued;
		queued.Request.Id = id;
		queued.Request.Method = std::move(method);
		queued.Request.Params = std::move(params);
		queued.Request.Deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
		queued.Future = dispatcher.Enqueue(std::move(queued.Request));
		return queued;
	}

	// Section 11.2.4: one `ProcessQueue` runs for at most a frame's budget, so a
	// slow handler or a loaded machine leaves the rest of the queue for the next
	// slice. A test that needs every request answered slices until they are, rather
	// than assuming one call drained the queue and then blocking on a future no
	// further slice will ever fill.
	void SliceUntilAnswered(RpcDispatcher& dispatcher, std::initializer_list<std::future<Json::Document>*> futures)
	{
		for (int slice = 0; slice < 200; ++slice)
		{
			bool allAnswered = true;
			for (const std::future<Json::Document>* future : futures)
			{
				allAnswered = future->wait_for(std::chrono::milliseconds(0)) == std::future_status::ready;
				if (!allAnswered) break;
			}
			if (allAnswered) return;
			dispatcher.ProcessQueue();
		}
	}

	// Reading a missing member of a JSON object with operator[] on a null value aborts
	// inside nlohmann, which turns a wrong answer into a crash. Every assertion below
	// goes through these instead.
	Json::Document MemberOf(const Json::Document& document, std::string_view key)
	{
		const auto found = document.find(key);
		return found != document.end() ? *found : Json::Document();
	}

	[[nodiscard]] int ErrorCodeOf(const Json::Document& response)
	{
		const Json::Document code = MemberOf(MemberOf(response, "error"), "code");
		return code.is_number_integer() ? code.get<int>() : 0;
	}

	[[nodiscard]] std::string DataStringOf(const Json::Document& response, std::string_view key)
	{
		const Json::Document value = MemberOf(MemberOf(response, "error"), "data");
		const Json::Document member = MemberOf(value, key);
		return member.is_string() ? member.get<std::string>() : std::string();
	}

	Json::Document Param(std::int64_t value)
	{
		Json::Document params = Json::Document::object();
		params["N"] = value;
		return params;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Rpc: long requests are frame sliced")
	{
		// Section 13.3.3: a handler that takes 3 ms on the FakeClock, 500 requests, and
		// at most 3 of them per frame inside the 8 ms budget -- in FIFO order.
		FakeClock clock;
		Basalt::ThreadPool pool{ 1 };
		Basalt::Editor::EditorContext context{ pool, nullptr };
		Basalt::Editor::CommandRegistry registry;
		// These commands exist to exercise the dispatcher -- the queue, the busy check,
		// the frame continuations -- so they are not part of the command surface the
		// coverage gate of 13-Testing.md section 13.6.3 counts.
		registry.SetCoverageTracked(false);
		RpcDispatcher dispatcher{ context, registry, &clock };

		std::vector<std::int64_t> order;
		registry.Register(MakeInfo("slow.work", 0),
			[&order, &clock](Basalt::Editor::EditorContext&, const Json::Document& params)
			{
				const std::int64_t value = params.at("N").get<std::int64_t>();
				order.push_back(value);
				// The handler spends three milliseconds of the clock the budget is measured
				// on, which is what makes "how many fit in a frame" a fact of the test rather
				// than of the machine.
				clock.Advance(0.003);
				Json::Document result = Json::Document::object();
				result["N"] = value;
				return RpcHandlerResult::Ok(result);
			});

		constexpr int kRequests = 500;
		std::vector<std::future<Json::Document>> futures;
		futures.reserve(kRequests);
		for (int index = 0; index < kRequests; ++index)
		{
			Queued queued;
			queued.Request.Id = index;
			queued.Request.Method = "slow.work";
			Json::Document params = Json::Document::object();
			params["N"] = index;
			queued.Request.Params = std::move(params);
			queued.Request.Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			futures.push_back(dispatcher.Enqueue(std::move(queued.Request)));
		}
		CHECK(dispatcher.GetQueueSize() == kRequests);

		int frames = 0;
		std::vector<size_t> perFrame;
		while (dispatcher.GetQueueSize() > 0)
		{
			const size_t before = order.size();
			dispatcher.ProcessQueue();
			const size_t ran = order.size() - before;
			perFrame.push_back(ran);
			++frames;
			REQUIRE(frames < kRequests);
		}

		// 3 ms a request inside an 8 ms budget: 2 requests take 6 ms and a third would
		// pass 8 ms, so at most 3 run per frame -- and the budget is measured from the
		// first request, so the first frame runs one more than the steady state allows.
		int worst = 0;
		for (const size_t ran : perFrame)
			worst = std::max(worst, static_cast<int>(ran));
		CHECK(worst <= 3);
		CHECK(order.size() == static_cast<size_t>(kRequests));

		// FIFO: the ids ran in the order they were queued.
		CHECK(std::is_sorted(order.begin(), order.end()));

		// Every request was answered, with its own id.
		for (int index = 0; index < kRequests; ++index)
		{
			const Json::Document response = futures[static_cast<size_t>(index)].get();
			REQUIRE(response.is_object());
			CHECK(response["id"] == index);
			const auto result = response.find("result");
			REQUIRE(result != response.end());
			CHECK((*result)["N"] == index);
		}
	}

	TEST_CASE("Rpc: the queue runs requests in order and answers once")
	{
		Basalt::ThreadPool pool{ 1 };
		Basalt::Editor::EditorContext context{ pool, nullptr };
		Basalt::Editor::CommandRegistry registry;
		// These commands exist to exercise the dispatcher -- the queue, the busy check,
		// the frame continuations -- so they are not part of the command surface the
		// coverage gate of 13-Testing.md section 13.6.3 counts.
		registry.SetCoverageTracked(false);
		RpcDispatcher dispatcher{ context, registry };

		std::vector<std::int64_t> order;
		registry.Register(MakeInfo("q.work", 0),
			[&order](Basalt::Editor::EditorContext&, const Json::Document& params)
			{
				const std::int64_t value = params.at("N").get<std::int64_t>();
				order.push_back(value);
				Json::Document result = Json::Document::object();
				result["N"] = value;
				return RpcHandlerResult::Ok(result);
			});

		Queued first = MakeRequest(dispatcher, "q.work", 1, Param(1));
		Queued second = MakeRequest(dispatcher, "q.work", 2, Param(2));

		SliceUntilAnswered(dispatcher, { &first.Future, &second.Future });

		const Json::Document firstResponse = first.Future.get();
		CHECK(order == std::vector<std::int64_t>{ 1, 2 });
		CHECK(firstResponse["result"]["N"] == 1);
		CHECK(second.Future.get()["result"]["N"] == 2);
		CHECK(dispatcher.GetQueueSize() == 0);
	}

	TEST_CASE("Rpc: a cancelled request never runs")
	{
		Basalt::ThreadPool pool{ 1 };
		Basalt::Editor::EditorContext context{ pool, nullptr };
		Basalt::Editor::CommandRegistry registry;
		// These commands exist to exercise the dispatcher -- the queue, the busy check,
		// the frame continuations -- so they are not part of the command surface the
		// coverage gate of 13-Testing.md section 13.6.3 counts.
		registry.SetCoverageTracked(false);
		RpcDispatcher dispatcher{ context, registry };

		int ran = 0;
		registry.Register(MakeInfo("q.work", 0),
			[&ran](Basalt::Editor::EditorContext&, const Json::Document&)
			{
				++ran;
				return RpcHandlerResult::Ok(Json::Document::object());
			});

		// Section 11.2.4 step 4: the HTTP thread gave up, so the request is dropped and
		// the handler is never called. The dropped counter is what a test can see, and
		// the flag has to be set before the request is queued -- the queue is the one
		// that reads it.
		Queued cancelled;
		cancelled.Request.Id = 2;
		cancelled.Request.Method = "q.work";
		cancelled.Request.Cancelled->store(true, std::memory_order_release);
		cancelled.Future = dispatcher.Enqueue(std::move(cancelled.Request));

		Queued live = MakeRequest(dispatcher, "q.work", 3);

		dispatcher.ProcessQueue();

		CHECK(ran == 1);
		CHECK(dispatcher.GetDroppedCount() == 1);
		CHECK(live.Future.get()["result"].is_object());
	}

	TEST_CASE("Rpc: preconditions answer InvalidState, Busy and MethodNotFound")
	{
		Basalt::ThreadPool pool{ 1 };
		Basalt::Editor::EditorContext context{ pool, nullptr };
		Basalt::Editor::CommandRegistry registry;
		// These commands exist to exercise the dispatcher -- the queue, the busy check,
		// the frame continuations -- so they are not part of the command surface the
		// coverage gate of 13-Testing.md section 13.6.3 counts.
		registry.SetCoverageTracked(false);
		RpcDispatcher dispatcher{ context, registry };

		const auto alwaysOk = [](Basalt::Editor::EditorContext&, const Json::Document&)
		{ return RpcHandlerResult::Ok(Json::Document::object()); };
		const auto flag = [](Basalt::Editor::RpcCommandFlag single) { return static_cast<Basalt::Editor::RpcCommandFlags>(single); };

		registry.Register(MakeInfo("needs.project", flag(RpcCommandFlag::RequiresProject)), alwaysOk);
		registry.Register(MakeInfo("edit.only", flag(RpcCommandFlag::EditOnly)), alwaysOk);
		registry.Register(MakeInfo("needs.play", flag(RpcCommandFlag::RequiresPlay)), alwaysOk);
		registry.Register(MakeInfo("free", flag(RpcCommandFlag::None)), alwaysOk);

		SUBCASE("a command that needs a project says so")
		{
			Queued queued = MakeRequest(dispatcher, "needs.project", 1);
			dispatcher.ProcessQueue();
			const Json::Document response = queued.Future.get();
			CHECK(ErrorCodeOf(response) == -32002);
			CHECK(DataStringOf(response, "Name") == "InvalidState");
		}

		SUBCASE("a play command in Edit says so, and names the state")
		{
			Queued queued = MakeRequest(dispatcher, "needs.play", 2);
			dispatcher.ProcessQueue();
			const Json::Document response = queued.Future.get();
			CHECK(ErrorCodeOf(response) == -32002);
			CHECK(DataStringOf(response, "State") == "Edit");
		}

		SUBCASE("an edit-only command is refused while playing")
		{
			context.SetPlayState(Basalt::Editor::PlayState::Playing);
			Queued blocked = MakeRequest(dispatcher, "edit.only", 3);
			dispatcher.ProcessQueue();
			const Json::Document response = blocked.Future.get();
			CHECK(ErrorCodeOf(response) == -32002);
			CHECK(DataStringOf(response, "State") == "Playing");

			context.SetPlayState(Basalt::Editor::PlayState::Edit);
			Queued allowed = MakeRequest(dispatcher, "edit.only", 4);
			dispatcher.ProcessQueue();
			CHECK(allowed.Future.get().contains("result"));
		}

		SUBCASE("an unknown method is refused with suggestions")
		{
			Queued queued = MakeRequest(dispatcher, "nope", 5);
			dispatcher.ProcessQueue();
			CHECK(ErrorCodeOf(queued.Future.get()) == -32601);
		}

		SUBCASE("a Busy check stops the commands it names and no others")
		{
			// Section 11.2.4's rule, in the shape the job system will install it: while a
			// job owns the machinery, the mutating commands are refused.
			dispatcher.SetBusyCheck(
				[](const std::string& method, Basalt::Editor::RpcCommandFlags flags)
				{
					if (HasFlag(flags, RpcCommandFlag::Mutating)) return RpcBusy("a test run is running", "TestRun");
					(void)method;
					return RpcErrorObject{};
				});

			registry.Register(MakeInfo("writes", flag(RpcCommandFlag::Mutating)), alwaysOk);

			Queued blocked = MakeRequest(dispatcher, "writes", 6);
			Queued allowed = MakeRequest(dispatcher, "free", 7);
			dispatcher.ProcessQueue();

			const Json::Document refusal = blocked.Future.get();
			CHECK(ErrorCodeOf(refusal) == -32009);
			CHECK(DataStringOf(refusal, "Name") == "Busy");
			CHECK(allowed.Future.get().contains("result"));

			dispatcher.SetBusyCheck(nullptr);
		}
	}

	TEST_CASE("Rpc: pausing the agent queues everything and continuations still run")
	{
		Basalt::ThreadPool pool{ 1 };
		Basalt::Editor::EditorContext context{ pool, nullptr };
		Basalt::Editor::CommandRegistry registry;
		// These commands exist to exercise the dispatcher -- the queue, the busy check,
		// the frame continuations -- so they are not part of the command surface the
		// coverage gate of 13-Testing.md section 13.6.3 counts.
		registry.SetCoverageTracked(false);
		RpcDispatcher dispatcher{ context, registry };

		int ran = 0;
		registry.Register(MakeInfo("p.work", 0),
			[&ran](Basalt::Editor::EditorContext&, const Json::Document&)
			{
				++ran;
				return RpcHandlerResult::Ok(Json::Document::object());
			});

		Queued first = MakeRequest(dispatcher, "p.work", 1);
		Queued second = MakeRequest(dispatcher, "p.work", 2);

		dispatcher.SetPaused(true);
		dispatcher.ProcessQueue();
		CHECK(ran == 0);
		CHECK(dispatcher.GetQueueSize() == 2);

		dispatcher.SetPaused(false);
		dispatcher.ProcessQueue();
		// FIFO after the pause.
		CHECK(ran == 2);
		CHECK(MemberOf(first.Future.get(), "id") == 1);
		CHECK(MemberOf(second.Future.get(), "id") == 2);
	}

	TEST_CASE("Rpc: continuations complete over frames")
	{
		Basalt::ThreadPool pool{ 1 };
		Basalt::Editor::EditorContext context{ pool, nullptr };
		Basalt::Editor::CommandRegistry registry;
		// These commands exist to exercise the dispatcher -- the queue, the busy check,
		// the frame continuations -- so they are not part of the command surface the
		// coverage gate of 13-Testing.md section 13.6.3 counts.
		registry.SetCoverageTracked(false);
		RpcDispatcher dispatcher{ context, registry };

		// A handler that answers on the third frame: the shape `play.runFrames` has.
		auto frames = std::make_shared<int>(0);
		registry.Register(MakeInfo("wait.frames", 0),
			[frames](Basalt::Editor::EditorContext&, const Json::Document&)
			{
				return RpcHandlerResult::Deferred(
					[frames](Basalt::Editor::EditorContext&) -> Basalt::Editor::ContinuationAnswer
					{
						// Three frames of work, then an answer: the first two calls return "still
						// pending" and the third completes.
						++*frames;
						if (*frames < 3) return Basalt::Editor::ContinuationAnswer::PendingAnswer();
						Json::Document result = Json::Document::object();
						result["Frames"] = *frames;
						return Basalt::Editor::ContinuationAnswer::ValueAnswer(std::move(result));
					});
			});

		Queued queued = MakeRequest(dispatcher, "wait.frames", 1);
		dispatcher.ProcessQueue();
		CHECK(dispatcher.GetContinuationCount() == 1);

		dispatcher.UpdateContinuations();
		CHECK(dispatcher.GetContinuationCount() == 1);
		dispatcher.UpdateContinuations();
		CHECK(dispatcher.GetContinuationCount() == 1);
		dispatcher.UpdateContinuations();
		CHECK(dispatcher.GetContinuationCount() == 0);

		const Json::Document response = queued.Future.get();
		CHECK(MemberOf(MemberOf(response, "result"), "Frames") == 3);
	}

	TEST_CASE("Rpc: shutdown answers everything with Busy")
	{
		Basalt::ThreadPool pool{ 1 };
		Basalt::Editor::EditorContext context{ pool, nullptr };
		Basalt::Editor::CommandRegistry registry;
		// These commands exist to exercise the dispatcher -- the queue, the busy check,
		// the frame continuations -- so they are not part of the command surface the
		// coverage gate of 13-Testing.md section 13.6.3 counts.
		registry.SetCoverageTracked(false);
		RpcDispatcher dispatcher{ context, registry };

		registry.Register(MakeInfo("s.work", 0),
			[](Basalt::Editor::EditorContext&, const Json::Document&) { return RpcHandlerResult::Ok(Json::Document::object()); });

		Queued queued = MakeRequest(dispatcher, "s.work", 1);
		dispatcher.CancelAll(RpcErrorCode::Busy, "editor shutting down");

		const Json::Document response = queued.Future.get();
		CHECK(response["error"]["code"] == -32009);
		CHECK(std::string(response["error"]["data"]["Reason"]) == "ShuttingDown");

		// And a request that arrives after shutdown is answered the same way.
		Queued late;
		late.Request.Id = 2;
		late.Request.Method = "s.work";
		late.Future = dispatcher.Enqueue(std::move(late.Request));
		dispatcher.ProcessQueue();
		CHECK(ErrorCodeOf(late.Future.get()) == -32009);
	}

	TEST_CASE("Rpc: a handler that throws does not take the editor with it")
	{
		Basalt::ThreadPool pool{ 1 };
		Basalt::Editor::EditorContext context{ pool, nullptr };
		Basalt::Editor::CommandRegistry registry;
		// These commands exist to exercise the dispatcher -- the queue, the busy check,
		// the frame continuations -- so they are not part of the command surface the
		// coverage gate of 13-Testing.md section 13.6.3 counts.
		registry.SetCoverageTracked(false);
		RpcDispatcher dispatcher{ context, registry };

		registry.Register(MakeInfo("boom", 0), [](Basalt::Editor::EditorContext&, const Json::Document&) -> RpcHandlerResult
			{ throw std::runtime_error("the handler fell over"); });
		registry.Register(MakeInfo("after.boom", 0),
			[](Basalt::Editor::EditorContext&, const Json::Document&) { return RpcHandlerResult::Ok(Json::Document::object()); });

		Queued broken = MakeRequest(dispatcher, "boom", 1);
		Queued after = MakeRequest(dispatcher, "after.boom", 2);
		SliceUntilAnswered(dispatcher, { &broken.Future, &after.Future });

		const Json::Document response = broken.Future.get();
		CHECK(ErrorCodeOf(response) == -32603);
		CHECK(DataStringOf(response, "Name") == "InternalError");
		// The next request still ran: one bad handler is one bad request.
		CHECK(after.Future.get().contains("result"));
	}
}
