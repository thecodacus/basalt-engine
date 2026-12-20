// The HTTP RPC test client, docs/design/13-Testing.md section 13.2.3's table:
// "Starts the real HTTP server and returns an RpcTestClient that sends real HTTP
// requests from a helper thread while the test thread keeps ticking."
//
// Only the `Rpc: transport ...` cases of section 13.3.3 use it. Everything else
// the agent interface does is tested through the dispatcher in process, which
// needs no socket and no thread.
//
// NOTE (M10.1): of section 13.2.4's four operations this has the third, "call raw"
// -- it returns the response whether it is a result or an error, and asserts
// nothing. `call`, `call expecting error` and `call job` need commands to call and
// jobs to wait for, so they arrive with M10.3 and M10.5.

#pragma once

#include "Basalt/Core/Result.h"
#include "Basalt/Core/ThreadPool.h"
#include "Editor/EditorContext.h"
#include "Editor/Rpc/CommandRegistry.h"
#include "Editor/Rpc/RpcDispatcher.h"
#include "Editor/Rpc/RpcProtocol.h"
#include "Editor/Rpc/RpcServer.h"

#include <httplib.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace Basalt::Testing
{
	using Editor::CommandRegistry;
	using Editor::EditorContext;
	using Editor::JsonRpcVersion;
	using Editor::RpcDispatcher;
	using Editor::RpcServer;
	using Editor::RpcServerSpecification;

	// Where to send requests: a port and the token that editor picked. Two ways to
	// get one: RpcTestClient starts a server of its own, and
	// HeadlessEditorFixture::GetRpc() points at the editor that is already running.
	struct RpcEndpoint
	{
		std::uint16_t Port = 0;
		std::string Token;
	};

	// Sends JSON-RPC over HTTP and parses the reply. Owns nothing: the editor it
	// talks to does.
	class RpcConnection
	{
	public:
		RpcConnection() = default;
		explicit RpcConnection(RpcEndpoint endpoint) : m_Endpoint(std::move(endpoint)) {}

		struct Reply
		{
			int Status = 0;
			std::string Body;
			// The parsed body, or null when it was not JSON (a 204 has none). The
			// accessor is not called `Json`: a member of that name would hide the
			// namespace in its own return type.
			Json::Document Parsed() const
			{
				Json::Document document;
				if (Body.empty()) return document;
				const Result<Json::Document> parsed = Json::Parse(Body, "reply");
				return parsed.IsOk() ? parsed.GetValue() : Json::Document();
			}
			// `reply.result`, or `reply.error` when there is one. The name is not
			// `Result`: a member of that name would be what `Result<T>` resolves to
			// inside this class.
			//
			// It parses and returns by value, so a subscript of the call names memory
			// that dies at the end of that expression: `reply.ResultJson()["Records"]`
			// may be read inside the expression, but a loop or a reference over it has
			// to bind a named document first (ASan found one that did not).
			[[nodiscard]] Json::Document ResultJson() const
			{
				const Json::Document parsed = Parsed();
				if (!parsed.is_object()) return parsed;
				const auto found = parsed.find("result");
				return found != parsed.end() ? *found : Json::Document();
			}
			// `reply.error`, or null when the reply carried a result.
			[[nodiscard]] Json::Document ErrorJson() const
			{
				const Json::Document parsed = Parsed();
				if (!parsed.is_object()) return Json::Document();
				const auto found = parsed.find("error");
				if (found == parsed.end() || !found->is_object()) return Json::Document();
				return *found;
			}
			[[nodiscard]] int ErrorCode() const
			{
				const Json::Document parsed = Parsed();
				if (!parsed.is_object()) return 0;
				const auto found = parsed.find("error");
				if (found == parsed.end() || !found->is_object()) return 0;
				const auto code = found->find("code");
				return code != found->end() && code->is_number_integer() ? code->get<int>() : 0;
			}
		};

		// One POST with the given headers. `headers` is name → value; an empty
		// Authorization means the header is left off, which is how the transport
		// tests ask for a 401.
		struct Request
		{
			std::string Body;
			std::unordered_map<std::string, std::string> Headers;
			std::string Path = "/rpc";
			std::string Method = "POST";
		};

		// `readTimeoutSeconds` bounds how long the reply may take to arrive. The
		// default is what a test of the transport itself wants -- a hung server is a
		// failure, not a slow machine -- and a test driving a real editor passes a
		// larger one, because under load a frame of that editor can take a second.
		[[nodiscard]] Reply Send(const Request& request, int readTimeoutSeconds = 30) const
		{
			httplib::Client client("127.0.0.1", static_cast<int>(m_Endpoint.Port));
			client.set_read_timeout(readTimeoutSeconds);
			client.set_connection_timeout(10);

			httplib::Request outgoing;
			outgoing.method = request.Method;
			outgoing.path = request.Path;
			outgoing.headers.emplace("Content-Type", "application/json");
			for (const auto& [name, value] : request.Headers)
				outgoing.headers.emplace(name, value);
			// The Host is the client's own unless the caller set one: two Host lines
			// are rejected outright (RFC 9112 section 3.2), and the transport tests
			// need to send a Host of their own.
			if (!outgoing.has_header("Host")) outgoing.headers.emplace("Host", "127.0.0.1:" + std::to_string(m_Endpoint.Port));
			outgoing.body = request.Body;

			httplib::Response response;
			httplib::Error error;
			const bool sent = client.send(outgoing, response, error);
			if (!sent)
			{
				Reply reply;
				reply.Status = -1;
				reply.Body = httplib::to_string(error);
				return reply;
			}
			Reply reply;
			reply.Status = response.status;
			reply.Body = response.body;
			return reply;
		}

		// A well-formed call: the envelope of section 11.3.6, the token, and
		// `application/json`.
		[[nodiscard]] Reply Call(
			std::string_view method, const Json::Document& params = Json::Document::object(), std::int64_t id = 1) const
		{
			Json::Document request = Json::Document::object();
			request["jsonrpc"] = JsonRpcVersion;
			request["id"] = id;
			request["method"] = std::string(method);
			request["params"] = params;

			Request outgoing;
			outgoing.Body = Json::DumpCompact(request);
			outgoing.Headers["Authorization"] = "Bearer " + GetToken();
			return Send(outgoing);
		}

		[[nodiscard]] std::uint16_t GetPort() const { return m_Endpoint.Port; }
		[[nodiscard]] const std::string& GetToken() const { return m_Endpoint.Token; }

	protected:
		RpcEndpoint m_Endpoint;
	};

	// An editor that listens: a context, a registry, a queue and a real server on
	// 127.0.0.1 with an ephemeral port and a token of its own. The instance directory
	// is empty, so nothing is written outside the test's own temporary files.
	class RpcTestClient : public RpcConnection
	{
	public:
		RpcTestClient()
		{
			RpcServerSpecification specification;
			specification.InstanceDirectory.clear();
			specification.Dispatcher = &m_Dispatcher;
			specification.Registry = &m_Registry;
			// The client's registry holds whatever a transport test registers on the
			// wire, not the editor's commands, so it stays out of the coverage gate of
			// 13-Testing.md section 13.6.3.
			m_Registry.SetCoverageTracked(false);
			const Result<std::uint16_t> started = m_Server.Start(specification);
			BS_CORE_ASSERT(started.IsOk(), "the test rpc server did not start: {}", started.IsError() ? started.GetError().Message : "");
			m_Port = started.GetValue();
			m_Endpoint.Port = m_Port;
			m_Endpoint.Token = m_Server.GetToken();
		}

		~RpcTestClient() { m_Server.Stop(); }

		RpcTestClient(const RpcTestClient&) = delete;
		RpcTestClient& operator=(const RpcTestClient&) = delete;

		[[nodiscard]] CommandRegistry& GetRegistry() { return m_Registry; }
		[[nodiscard]] RpcDispatcher& GetDispatcher() { return m_Dispatcher; }
		[[nodiscard]] EditorContext& GetContext() { return m_Context; }

		// Section 13.3.3's concurrency case: `clientCount` threads each send
		// `requestsPerClient` calls, and the test thread ticks the queue until every
		// reply is in. Returns one entry per request, in the order they were sent.
		// `onRequest` runs on the main thread each time the queue is ticked, which is
		// where a test asserts on what the handler saw.
		struct ConcurrentResult
		{
			std::vector<Reply> Replies;
			size_t Ticks = 0;
		};
		[[nodiscard]] ConcurrentResult RunConcurrent(size_t clientCount, size_t requestsPerClient,
			const std::function<std::string(size_t clientIndex, size_t index)>& buildBody, const std::function<void()>& onTick = {})
		{
			ConcurrentResult result;
			result.Replies.resize(clientCount * requestsPerClient);

			std::atomic<size_t> completed{ 0 };
			std::vector<std::thread> threads;
			threads.reserve(clientCount);
			for (size_t client = 0; client < clientCount; ++client)
			{
				threads.emplace_back(
					[this, client, requestsPerClient, &buildBody, &result, &completed]
					{
						for (size_t index = 0; index < requestsPerClient; ++index)
						{
							Request outgoing;
							outgoing.Body = buildBody(client, index);
							outgoing.Headers["Authorization"] = "Bearer " + GetToken();
							result.Replies[client * requestsPerClient + index] = Send(outgoing);
							completed.fetch_add(1, std::memory_order_release);
						}
					});
			}

			// The main thread is the one that runs the queue, exactly as the editor's
			// frame does; the helper threads are the HTTP clients of section 11.2.1.
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
			while (completed.load(std::memory_order_acquire) < result.Replies.size() && std::chrono::steady_clock::now() < deadline)
			{
				GetDispatcher().ProcessQueue();
				if (onTick) onTick();
				++result.Ticks;
				std::this_thread::yield();
			}

			for (std::thread& thread : threads)
				thread.join();
			return result;
		}

	private:
		mutable ThreadPool m_Pool{ 1 };
		mutable EditorContext m_Context{ m_Pool, nullptr };
		CommandRegistry m_Registry;
		RpcDispatcher m_Dispatcher{ m_Context, m_Registry };
		RpcServer m_Server;
		std::uint16_t m_Port = 0;
	};
} // namespace Basalt::Testing
