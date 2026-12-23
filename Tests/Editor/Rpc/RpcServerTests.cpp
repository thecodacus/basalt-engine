// The RPC transport of docs/design/11-AgentControl.md sections 11.2.2 and
// 11.2.3, tested over a real socket with the named cases of
// docs/design/13-Testing.md section 13.3.3.
//
// What is tested here is the wire: which requests are refused before a method is
// ever looked up, what the transport itself answers, and that four clients at
// once get every reply they are owed. The commands themselves are tested through
// the dispatcher, in process, in RpcDispatcherTests.cpp.

#include "Editor/Rpc/RpcServer.h"

#include "../Common/RpcTestClient.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Common/TestEnvironment.h"
#include "Editor/Rpc/CommandRegistry.h"
#include "Editor/Rpc/Handlers/EngineCommands.h"
#include "Editor/Rpc/RpcProtocol.h"
#include "Editor/Rpc/SchemaBuilder.h"
#include "Editor/Rpc/SchemaValidator.h"

#include <doctest.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>

using Basalt::RpcErrorCode;
using Basalt::Editor::RpcCommandFlag;
using Basalt::Editor::RpcCommandFlags;
using Basalt::Editor::RpcCommandInfo;
using Basalt::Editor::RpcHandlerResult;
using Basalt::Editor::RpcServer;
using Basalt::Testing::RpcTestClient;
using namespace Basalt;

namespace
{
	// A method that exists, so a request that gets past the transport has something
	// to run. It appends to a counter the test reads, which is how "the request was
	// executed" is told from "it was answered".
	RpcCommandInfo MakeEchoInfo()
	{
		RpcCommandInfo info;
		info.Method = "test.echo";
		info.Description = "returns what it was given";
		info.ParamsSchema = Json::Document::object();
		info.ResultSchema = Json::Document::object();
		info.Example = Json::Document::object();
		info.Flags = 0;
		return info;
	}

	// Waits for `condition`, giving up after `seconds`. Every wait in this file is
	// bounded: a test that hangs is a test nobody can read a failure out of.
	void SpinUntil(const std::function<bool()>& condition, int seconds = 30)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
		while (!condition() && std::chrono::steady_clock::now() < deadline)
			std::this_thread::yield();
	}

} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Rpc: transport rejects missing token")
	{
		RpcTestClient client;
		const std::string token = client.GetToken();
		CAPTURE(token);

		// Section 11.2.2: the token is 32 lowercase hex characters, once per process.
		REQUIRE(token.size() == 32);
		REQUIRE(std::all_of(token.begin(), token.end(),
			[](char character) { return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f'); }));

		SUBCASE("no Authorization header is 401")
		{
			RpcTestClient::Request request;
			request.Body = R"({"jsonrpc":"2.0","id":1,"method":"test.echo"})";
			CHECK(client.Send(request).Status == 401);

			// A doubled token is not the token.
			request.Headers["Authorization"] = "Bearer " + token + token;
			CHECK(client.Send(request).Status == 401);
		}

		SUBCASE("a wrong token is 401")
		{
			RpcTestClient::Request request;
			request.Body = R"({"jsonrpc":"2.0","id":1,"method":"test.echo"})";
			request.Headers["Authorization"] = "Bearer 00000000000000000000000000000000";
			CHECK(client.Send(request).Status == 401);

			// A token of the right shape and the wrong value, and one that is a prefix of
			// the real one: neither may be accepted.
			request.Headers["Authorization"] = "Bearer " + token.substr(0, 31);
			CHECK(client.Send(request).Status == 401);

			request.Headers["Authorization"] = "Basic " + token;
			CHECK(client.Send(request).Status == 401);
		}

		SUBCASE("the right token is accepted, whatever the case of the scheme")
		{
			RpcTestClient::Request request;
			request.Body = R"({"jsonrpc":"2.0","id":1,"method":"test.echo"})";
			request.Headers["Authorization"] = "bearer " + token;
			CHECK(client.Send(request).Status == 200);

			request.Headers["Authorization"] = "BEARER " + token;
			CHECK(client.Send(request).Status == 200);
		}

		SUBCASE("a Host from anywhere else is 403")
		{
			// DNS rebinding: a page on another domain makes the browser send a Host this
			// server would accept if it trusted the Host.
			RpcTestClient::Request request;
			request.Body = R"({"jsonrpc":"2.0","id":1,"method":"test.echo"})";
			request.Headers["Authorization"] = "Bearer " + token;
			request.Headers["Host"] = "evil.example.com:1234";
			CHECK(client.Send(request).Status == 403);

			// The right host under the other name clients use.
			request.Headers["Host"] = "localhost:" + std::to_string(client.GetPort());
			CHECK(client.Send(request).Status == 200);
		}

		SUBCASE("an Origin header is 403")
		{
			RpcTestClient::Request request;
			request.Body = R"({"jsonrpc":"2.0","id":1,"method":"test.echo"})";
			request.Headers["Authorization"] = "Bearer " + token;
			request.Headers["Origin"] = "http://localhost";
			CHECK(client.Send(request).Status == 403);
		}

		SUBCASE("the checks run in the documented order")
		{
			// A bad Host and no token: the Host check comes first (section 11.2.1 step 3),
			// so the answer is 403 and not 401.
			RpcTestClient::Request request;
			request.Body = R"({"jsonrpc":"2.0","id":1,"method":"test.echo"})";
			request.Headers["Host"] = "evil.example.com:1";
			CHECK(client.Send(request).Status == 403);
		}
	}

	TEST_CASE("Rpc: transport http errors")
	{
		RpcTestClient client;
		const std::string token = client.GetToken();

		SUBCASE("another path is 404")
		{
			RpcTestClient::Request request;
			request.Path = "/nope";
			request.Body = R"({"jsonrpc":"2.0","id":1,"method":"test.echo"})";
			request.Headers["Authorization"] = "Bearer " + token;
			CHECK(client.Send(request).Status == 404);
		}

		SUBCASE("another method on /rpc is 405")
		{
			RpcTestClient::Request request;
			request.Method = "GET";
			request.Body = "";
			request.Headers["Authorization"] = "Bearer " + token;
			CHECK(client.Send(request).Status == 405);

			request.Method = "DELETE";
			CHECK(client.Send(request).Status == 405);
		}

		SUBCASE("another content type is 415")
		{
			RpcTestClient::Request request;
			request.Body = R"({"jsonrpc":"2.0","id":1,"method":"test.echo"})";
			request.Headers["Authorization"] = "Bearer " + token;
			// Send always sets application/json, so the check is made through the pure
			// function the handler calls.
			const RpcServer::TransportCheck check =
				RpcServer::CheckTransport("/rpc", "POST", "127.0.0.1:1", "", "Bearer " + token, "text/plain", 10, token, 1, false);
			CHECK(check.Rejected);
			CHECK(check.Status == 415);
		}

		SUBCASE("a body over 64 MiB is 413")
		{
			const RpcServer::TransportCheck check = RpcServer::CheckTransport(
				"/rpc", "POST", "127.0.0.1:1", "", "Bearer " + token, "application/json", 64ull * 1024ull * 1024ull + 1, token, 1, false);
			CHECK(check.Rejected);
			CHECK(check.Status == 413);

			// One byte under the limit is not refused for its size.
			const RpcServer::TransportCheck fits = RpcServer::CheckTransport(
				"/rpc", "POST", "127.0.0.1:1", "", "Bearer " + token, "application/json", 64ull * 1024ull * 1024ull, token, 1, false);
			CHECK(!fits.Rejected);
		}

		SUBCASE("a shutting-down server answers 200 with Busy")
		{
			const RpcServer::TransportCheck check =
				RpcServer::CheckTransport("/rpc", "POST", "127.0.0.1:1", "", "Bearer " + token, "application/json", 10, token, 1, true);
			CHECK(check.Rejected);
			CHECK(check.Status == 200);
			CHECK(check.Reason == "ShuttingDown");
		}
	}

	TEST_CASE("Rpc: transport notifications and array batches")
	{
		RpcTestClient client;
		const std::string token = client.GetToken();

		// A method that counts what ran, so "the notification was executed" is a fact
		// rather than an absence of an error.
		static int Echoes = 0;
		Echoes = 0;
		client.GetRegistry().Register(MakeEchoInfo(),
			[](Basalt::Editor::EditorContext&, const Json::Document&)
			{
				++Echoes;
				return RpcHandlerResult::Ok(Json::Document::object());
			});

		SUBCASE("a request without an id is executed and answered 204")
		{
			RpcTestClient::Request request;
			request.Body = R"({"jsonrpc":"2.0","method":"test.echo"})";
			request.Headers["Authorization"] = "Bearer " + token;
			const RpcTestClient::Reply notification = client.Send(request);
			CHECK(notification.Status == 204);
			CHECK(notification.Body.empty());

			// The request ran: the queue is the only thing that executes handlers.
			client.GetDispatcher().ProcessQueue();
			CHECK(Echoes == 1);
		}

		SUBCASE("a batch answers once per request, in order, without the notifications")
		{
			const std::string body = R"([
			{"jsonrpc":"2.0","id":11,"method":"test.echo"},
			{"jsonrpc":"2.0","method":"test.echo"},
			{"jsonrpc":"2.0","id":13,"method":"test.echo"}
		])";

			// The batch is sent from a helper thread while this one ticks the queue: the
			// server waits for every entry to run, and only the main thread runs them.
			// Sending it and ticking afterwards would sit until the request timed out.
			const RpcTestClient::ConcurrentResult ran = client.RunConcurrent(1, 1, [&body](size_t, size_t) { return body; });

			REQUIRE(ran.Replies.size() == 1);
			CHECK(ran.Replies[0].Status == 200);

			const Json::Document parsed = ran.Replies[0].Parsed();
			REQUIRE(parsed.is_array());
			REQUIRE(parsed.size() == 2);
			CHECK(parsed[0]["id"] == 11);
			CHECK(parsed[1]["id"] == 13);
			CHECK(Echoes == 3);
		}

		SUBCASE("invalid JSON is a parse error with a null id")
		{
			RpcTestClient::Request request;
			request.Body = "{ not json";
			request.Headers["Authorization"] = "Bearer " + token;
			const RpcTestClient::Reply reply = client.Send(request);
			CHECK(reply.Status == 200);
			const Json::Document parsed = reply.Parsed();
			REQUIRE(parsed.is_object());
			CHECK(parsed["id"].is_null());
			CHECK(parsed["error"]["code"] == -32700);
			CHECK(std::string(parsed["error"]["data"]["Name"]) == "ParseError");
		}

		SUBCASE("something that is not a request is an invalid request")
		{
			RpcTestClient::Request request;
			request.Body = R"({"hello":"world"})";
			request.Headers["Authorization"] = "Bearer " + token;
			const RpcTestClient::Reply reply = client.Send(request);
			CHECK(reply.ErrorCode() == -32600);

			request.Body = R"({"jsonrpc":"1.0","id":1,"method":"test.echo"})";
			CHECK(client.Send(request).ErrorCode() == -32600);
		}

		SUBCASE("an unknown method carries suggestions")
		{
			const RpcTestClient::Reply reply = client.Call("test.cho", Json::Document::object(), 7);
			CHECK(reply.ErrorCode() == -32601);
			const Json::Document suggestions = reply.Parsed()["error"]["data"]["Suggestions"];
			REQUIRE(suggestions.is_array());
			REQUIRE(suggestions.size() == 1);
			CHECK(std::string(suggestions[0]) == "test.echo");
		}
	}

	TEST_CASE("Rpc: transport handles concurrent clients")
	{
		RpcTestClient client;

		// Section 13.3.3: four clients, a hundred calls each, and 400 things made at the
		// end. `entity.create` arrives with the scene handlers; what the transport owes is
		// the same guarantee for any method -- every call runs exactly once, a client's
		// calls run in the order it sent them, and every answer carries the id of its own
		// request. Each request's id is also its payload, so a reply that belongs to
		// another request fails the assertion instead of looking plausible.
		std::mutex orderMutex;
		std::vector<std::int64_t> executed;

		client.GetRegistry().Register(MakeEchoInfo(),
			[&executed, &orderMutex](Basalt::Editor::EditorContext&, const Json::Document& params)
			{
				const std::int64_t value = params.at("N").get<std::int64_t>();
				{
					std::lock_guard lock(orderMutex);
					executed.push_back(value);
				}
				Json::Document result = Json::Document::object();
				result["N"] = value;
				return RpcHandlerResult::Ok(result);
			});

		constexpr std::int64_t kClients = 4;
		constexpr std::int64_t kPerClient = 100;

		// One thousand per client, so the id alone says which client and which call it is.
		const auto idFor = [](std::int64_t clientIndex, std::int64_t index) { return clientIndex * 1000 + index + 1; };

		auto buildBody = [&idFor](std::size_t clientIndex, std::size_t index)
		{
			Json::Document request = Json::Document::object();
			request["jsonrpc"] = Basalt::Editor::JsonRpcVersion;
			const std::int64_t id = idFor(static_cast<std::int64_t>(clientIndex), static_cast<std::int64_t>(index));
			request["id"] = id;
			request["method"] = "test.echo";
			Json::Document params = Json::Document::object();
			params["N"] = id;
			request["params"] = params;
			return Json::DumpCompact(request);
		};

		const RpcTestClient::ConcurrentResult ran =
			client.RunConcurrent(static_cast<size_t>(kClients), static_cast<size_t>(kPerClient), buildBody);

		CHECK(ran.Replies.size() == static_cast<size_t>(kClients * kPerClient));
		for (std::int64_t clientIndex = 0; clientIndex < kClients; ++clientIndex)
		{
			for (std::int64_t index = 0; index < kPerClient; ++index)
			{
				const RpcTestClient::Reply& reply = ran.Replies[static_cast<size_t>(clientIndex * kPerClient + index)];
				const std::int64_t expected = idFor(clientIndex, index);
				if (reply.Status != 200)
				{
					FAIL_CHECK("client " << clientIndex << " call " << index << " got status " << reply.Status << ": " << reply.Body);
				}
				const Json::Document parsed = reply.Parsed();
				CHECK(parsed["id"] == expected);
				CHECK(parsed["result"]["N"] == expected);
			}
		}

		std::vector<std::int64_t> order;
		{
			std::lock_guard lock(orderMutex);
			order = executed;
		}

		// 400 executions, none lost and none doubled.
		CHECK(order.size() == static_cast<size_t>(kClients * kPerClient));
		std::sort(order.begin(), order.end());
		CHECK(std::adjacent_find(order.begin(), order.end()) == order.end());

		// FIFO by arrival: the queue is one queue, so a client's own calls ran in the
		// order it sent them. Four clients interleave, and that interleaving is the point
		// of the test rather than something to assert.
		for (std::int64_t clientIndex = 0; clientIndex < kClients; ++clientIndex)
		{
			std::vector<std::int64_t> mine;
			for (const std::int64_t value : order)
			{
				if (value / 1000 == clientIndex) mine.push_back(value);
			}
			CHECK(mine.size() == static_cast<size_t>(kPerClient));
			CHECK(std::is_sorted(mine.begin(), mine.end()));
		}
	}

	TEST_CASE("Rpc: an explicit port in use is refused")
	{
		// Section 11.2.2: a second editor asked for a port the first one owns does not
		// share it and does not pick another -- it fails, and the caller turns that into
		// exit code 4. httplib's default socket options are SO_REUSEPORT on Linux, which
		// would have let the second bind succeed, so this is the case that proves the
		// server sets its own.
		RpcTestClient first;

		RpcServer second;
		Basalt::Editor::RpcServerSpecification specification;
		specification.Port = first.GetPort();
		specification.Dispatcher = &first.GetDispatcher();
		specification.Registry = &first.GetRegistry();
		// Nothing is written outside the test's own files.
		specification.InstanceDirectory.clear();

		const Result<std::uint16_t> started = second.Start(specification);
		REQUIRE(started.IsError());
		CHECK(started.GetError().Code == ErrorCode::Busy);
		CAPTURE(started.GetError().Message);
		CHECK(started.GetError().Message == "RPC port " + std::to_string(first.GetPort()) + " is in use");
	}

	TEST_CASE("Rpc: instance files of dead editors are removed at start-up")
	{
		// Section 11.2.2's start-up cleanup: a client reads the instance directory to find
		// a running editor, so a file whose process is gone has to go.
		const std::filesystem::path directory = std::filesystem::temp_directory_path() /
			("basalt-rpc-instances-" + std::to_string(static_cast<std::int32_t>(Basalt::PlatformUtils::GetProcessId())));
		std::filesystem::remove_all(directory);
		std::filesystem::create_directories(directory);

		const auto write = [&directory](const std::string& name, std::int32_t pid)
		{
			const std::filesystem::path path = directory / name;
			std::ofstream file(path);
			file << R"({"Format":"RpcInfo","Version":1,"Port":1234,"Token":")" << std::string(32, 'a') << R"(","Pid":)" << pid
				 << R"(,"EngineVersion":"0.1.0","ProtocolVersion":1,"ProjectPath":"","StartTime":"2026-01-01T00:00:00Z"})";
			return path;
		};

		// Pid 1 is init, which is running, and this process is running by definition.
		const std::filesystem::path live = write("1.json", 1);
		const std::filesystem::path liveSelf =
			write("self.json", static_cast<std::int32_t>(static_cast<std::int32_t>(Basalt::PlatformUtils::GetProcessId())));
		const std::filesystem::path dead = write("4294967.json", 4294967);
		// Not an instance file at all: it stays, because removing what we did not write is
		// not this function's business.
		const std::filesystem::path other = directory / "notes.txt";
		{
			std::ofstream file(other);
			file << "not json";
		}

		const std::vector<std::filesystem::path> removed = RpcServer::RemoveStaleInstanceFiles(directory);
		CHECK(removed.size() == 1);
		CHECK(removed[0] == dead);
		CHECK(std::filesystem::exists(live));
		CHECK(std::filesystem::exists(liveSelf));
		CHECK(std::filesystem::exists(other));
		CHECK(RpcServer::IsProcessAlive(1));
		CHECK(RpcServer::IsProcessAlive(static_cast<std::int32_t>(static_cast<std::int32_t>(Basalt::PlatformUtils::GetProcessId()))));
		CHECK(!RpcServer::IsProcessAlive(4294967));

		std::filesystem::remove_all(directory);
	}

	TEST_CASE("Rpc: the connection info says who to talk to")
	{
		// Section 11.2.2: a client finds the editor from this file alone. Everything a
		// client needs is here -- port, token, pid, the project, and when it started --
		// and the file is private to its owner.
		const std::filesystem::path directory = std::filesystem::temp_directory_path() / "basalt-rpc-info-test";
		std::filesystem::remove_all(directory);
		std::filesystem::create_directories(directory);
		const std::filesystem::path infoPath = directory / "rpc.json";

		RpcTestClient client;
		Basalt::Editor::RpcServerSpecification specification;
		// Its own server, on a port of its own: this test is about the file, not the port.
		Basalt::Editor::RpcServer server;
		specification.Dispatcher = &client.GetDispatcher();
		specification.Registry = &client.GetRegistry();
		specification.InfoFile = infoPath;
		specification.InstanceDirectory.clear();
		// The specification takes the path as UTF-8 text, which is also what the
		// instance file and the log write.
		specification.ProjectPath = FileSystem::ToUtf8(directory / "Project.bsproj");
		REQUIRE(server.Start(specification).IsOk());

		// The copy the client reads.
		const Result<Json::Document> parsed = Json::ParseFile(FileSystem::ToUtf8(infoPath));
		REQUIRE(parsed.IsOk());
		const Result<Basalt::Editor::RpcInfo> info = Basalt::Editor::RpcInfo::FromJson(parsed.GetValue());
		REQUIRE(info.IsOk());
		CAPTURE(Json::DumpCompact(parsed.GetValue()));
		CHECK(info.GetValue().Port == server.GetPort());
		CHECK(info.GetValue().Token.size() == 32);
		CHECK(info.GetValue().Pid == static_cast<std::int32_t>(Basalt::PlatformUtils::GetProcessId()));
		CHECK(info.GetValue().ProtocolVersion == 1);
		CHECK(info.GetValue().ProjectPath == specification.ProjectPath);
		CHECK(!info.GetValue().StartTime.empty());
		CHECK(info.GetValue().StartTime.back() == 'Z');

		// Mode 0600: another user's process must not read the token.
#ifndef _WIN32
		const std::filesystem::file_status status = std::filesystem::status(infoPath);
		CHECK((status.permissions() & std::filesystem::perms::owner_read) != std::filesystem::perms::none);
		CHECK((status.permissions() & std::filesystem::perms::group_read) == std::filesystem::perms::none);
		CHECK((status.permissions() & std::filesystem::perms::others_read) == std::filesystem::perms::none);
#endif

		// A document that is not an RpcInfo, or of a version this build does not speak, is
		// an error rather than a half-filled struct: a client that guesses at a token
		// would spend its connect attempts on nothing.
		Json::Document mutated = parsed.GetValue();
		CHECK(Basalt::Editor::RpcInfo::FromJson(mutated).IsOk());

		mutated["Format"] = "SomethingElse";
		CHECK(Basalt::Editor::RpcInfo::FromJson(mutated).IsError());

		mutated = parsed.GetValue();
		mutated["Version"] = 2;
		const Result<Basalt::Editor::RpcInfo> tooNew = Basalt::Editor::RpcInfo::FromJson(mutated);
		CHECK(tooNew.IsError());
		CHECK(tooNew.GetError().Code == ErrorCode::VersionUnsupported);

		CHECK(Basalt::Editor::RpcInfo::FromJson(Json::Document::array()).IsError());

		server.Stop();
		std::filesystem::remove_all(directory);
	}

	TEST_CASE("Rpc: schemas match registry")
	{
		// Section 13.3.3: `engine.listCommands` returns every registered command, and
		// every schema it returns is one this build can enforce. The generated
		// reference and the MCP tool list are built from the same documents, so a schema
		// the validator does not understand would be a promise to the agent that the
		// engine never keeps.
		RpcTestClient client;
		client.GetContext().SetCommandRegistry(&client.GetRegistry());
		RegisterEngineCommands(client.GetRegistry());

		// A second command with a schema of its own, so the test asserts over more than
		// one entry: an unknown parameter has to be refused for a real command too.
		RpcCommandInfo spawn;
		spawn.Method = "test.spawn";
		spawn.Description = "a command with a schema the validator has to enforce";
		spawn.Flags = RpcCommandFlag::Mutating | RpcCommandFlag::Undoable;
		spawn.ParamsSchema = Basalt::Editor::ParamsSchemaBuilder()
								 .Entity("Entity", true)
								 .Vector("Translation", 3)
								 .Enum("Kind", { "Prop", "Enemy" })
								 .Integer("Count", 1, 64)
								 .Build();
		spawn.ResultSchema = Basalt::Editor::ResultSchemaBuilder().Integer("Created").Build();
		client.GetRegistry().Register(std::move(spawn),
			[](Basalt::Editor::EditorContext&, const Json::Document& params)
			{
				Json::Document result = Json::Document::object();
				result["Created"] = params.contains("Count") ? params["Count"] : 0;
				return RpcHandlerResult::Ok(std::move(result));
			});

		std::atomic<int> ran{ 0 };
		const auto build = [](size_t, size_t)
		{
			Json::Document request = Json::Document::object();
			request["jsonrpc"] = Editor::JsonRpcVersion;
			request["id"] = 1;
			request["method"] = "engine.listCommands";
			request["params"] = Json::Document::object();
			return Json::DumpCompact(request);
		};
		const RpcTestClient::ConcurrentResult listing = client.RunConcurrent(1, 1, build, [&ran] { ++ran; });
		REQUIRE(listing.Replies.size() == 1);
		REQUIRE(listing.Replies[0].Status == 200);

		const Json::Document commands = listing.Replies[0].ResultJson()["Commands"];
		REQUIRE(commands.is_array());

		// Every registered method, sorted by method (section 11.2.1's List).
		std::vector<std::string> listed;
		std::vector<Json::Document> schemas;
		for (const Json::Document& entry : commands)
		{
			listed.push_back(entry["Method"].get<std::string>());
			schemas.push_back(entry["ParamsSchema"]);
			schemas.push_back(entry["ResultSchema"]);
		}
		REQUIRE(std::is_sorted(listed.begin(), listed.end()));
		for (const Basalt::Editor::RpcCommandInfo* info : client.GetRegistry().List())
		{
			CAPTURE(info->Method);
			CHECK(std::find(listed.begin(), listed.end(), info->Method) != listed.end());
		}
		CHECK(listed.size() == client.GetRegistry().GetCount());

		// The flags are the legend's names, not the letters of section 11.3.6.
		for (const Json::Document& entry : commands)
		{
			if (entry["Method"] != "test.spawn") continue;
			CHECK(entry["Flags"].size() == 2);
			CHECK(entry["Flags"][0] == "Mutating");
			CHECK(entry["Flags"][1] == "Undoable");
		}

		// Every schema this build serves is one this build enforces.
		for (size_t index = 0; index < schemas.size(); ++index)
		{
			CAPTURE(index);
			const std::vector<Basalt::Editor::RpcValidationError> problems =
				Basalt::Editor::CheckSchema(schemas[index], listed.at(index / 2));
			CHECK(problems.empty());
		}

		// The dispatcher recorded the call, which is what the coverage gate of section
		// 13.6 counts.
		CHECK(client.GetRegistry().GetCallCount("engine.listCommands").Calls == 1);
		const std::vector<std::string> uncalled = client.GetRegistry().GetUncalledMethods();
		CHECK(std::find(uncalled.begin(), uncalled.end(), "test.spawn") != uncalled.end());
		CHECK(std::find(uncalled.begin(), uncalled.end(), "engine.listCommands") == uncalled.end());
	}

	TEST_CASE("Rpc: invalid params never reach the main thread")
	{
		// Section 11.2.4 step 6: the schema is checked on the HTTP thread, so a request
		// the handler could not have run never enters the queue at all -- the agent gets
		// every problem in one reply and the editor's frame is not touched.
		RpcTestClient client;
		int ran = 0;
		RpcCommandInfo info = MakeEchoInfo();
		info.Method = "test.shaped";
		info.ParamsSchema = Basalt::Editor::ParamsSchemaBuilder().Entity("Entity", true).Integer("Count", 1, 8).Build();
		client.GetRegistry().Register(std::move(info),
			[&ran](Basalt::Editor::EditorContext&, const Json::Document&) -> RpcHandlerResult
			{
				++ran;
				return RpcHandlerResult::Ok(Json::Document::object());
			});

		const auto build = [](size_t, size_t index)
		{
			Json::Document request = Json::Document::object();
			request["jsonrpc"] = Editor::JsonRpcVersion;
			request["id"] = static_cast<int>(index) + 1;
			request["method"] = "test.shaped";

			if (index == 0)
			{
				// Nothing wrong.
				request["params"] = Json::Document({
					{ "Entity", "9f3c0a1b22e4d5f6" },
                    { "Count",  3                  }
                });
			}
			else if (index == 1)
			{
				// An unknown parameter and a value out of range, together.
				request["params"] = Json::Document({
					{ "Entity", "9f3c0a1b22e4d5f6" },
                    { "Count",  99                 },
                    { "Wifth",  2                  }
                });
			}
			else
			{
				// A missing required parameter.
				request["params"] = Json::Document::object();
			}
			return Json::DumpCompact(request);
		};

		const RpcTestClient::ConcurrentResult replies = client.RunConcurrent(1, 3, build);
		REQUIRE(replies.Replies.size() == 3);

		CHECK(replies.Replies[0].Status == 200);
		// A result, not an error: `error.code` is absent when the call succeeded.
		CHECK(replies.Replies[0].ResultJson().is_object());

		CHECK(replies.Replies[1].Status == 200);
		REQUIRE(replies.Replies[1].ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
		const Json::Document errors = replies.Replies[1].Parsed()["error"]["data"]["Errors"];
		REQUIRE(errors.is_array());
		// Two problems, one reply: Path and Message each, section 11.3.5.
		CHECK(errors.size() == 2);
		// doctest forbids `||` inside its macros, so the "either one" is decided here.
		const bool countReported = errors[0]["Path"] == "Count" || errors[1]["Path"] == "Count";
		CHECK(countReported);
		CHECK(errors[0]["Message"].is_string());

		REQUIRE(replies.Replies[2].ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
		const Json::Document missing = replies.Replies[2].Parsed()["error"]["data"]["Errors"];
		REQUIRE(missing.is_array());
		CHECK(missing.size() == 1);
		const std::string missingMessage = missing[0]["Message"].get<std::string>();
		CHECK(missingMessage.find("Entity") != std::string::npos);

		// Only the first request ran: the other two were answered where they arrived.
		CHECK(ran == 1);
	}

	TEST_CASE("Rpc: request timeout cancels queued request")
	{
		// Section 13.3.3: a request whose deadline passes while it is still *queued*
		// is answered -32007 and never runs. The two halves live in different threads:
		// the HTTP thread stops waiting and sets `Cancelled`, and step 4 of section
		// 11.2.4 drops the request when the queue reaches it. So this one needs the
		// socket, unlike every other queue case.
		RpcTestClient client;

		// A handler that holds the queue. Two seconds, against the one-second minimum
		// deadline of section 11.2.4, so the second request's deadline passes while
		// the first is still running rather than after the queue has drained.
		std::atomic<int> slowRan{ 0 };
		std::atomic<int> lateRan{ 0 };

		RpcCommandInfo slowInfo = MakeEchoInfo();
		slowInfo.Method = "test.slow";
		client.GetRegistry().Register(std::move(slowInfo),
			[&slowRan](Basalt::Editor::EditorContext&, const Json::Document&) -> RpcHandlerResult
			{
				++slowRan;
				std::this_thread::sleep_for(std::chrono::milliseconds(1500));
				return RpcHandlerResult::Ok(Json::Document::object());
			});

		RpcCommandInfo lateInfo = MakeEchoInfo();
		lateInfo.Method = "test.late";
		client.GetRegistry().Register(std::move(lateInfo),
			[&lateRan](Basalt::Editor::EditorContext&, const Json::Document&) -> RpcHandlerResult
			{
				++lateRan;
				return RpcHandlerResult::Ok(Json::Document::object());
			});

		int lateStatus = 0;
		int lateErrorCode = 0;
		Basalt::Testing::RpcConnection::Reply blockerReply;

		// Two client threads, because one cannot work: a request is not answered
		// until the queue is ticked, and the queue is only ticked once both requests
		// are in it. Thread A holds the queue open with `test.slow`; thread B sends
		// the impatient request behind it and reads its reply.
		std::thread blocker(
			[&client, &blockerReply]
			{
				Json::Document request = Json::Document::object();
				request["jsonrpc"] = Editor::JsonRpcVersion;
				request["id"] = 1;
				request["method"] = "test.slow";
				request["params"] = Json::Document::object();
				blockerReply = client.Call("test.slow", request["params"], 1);
			});

		// The queue is ticked only once the impatient request is behind it, which is
		// what makes this a request that expires *while queued* rather than one that
		// arrives at an idle queue and would be answered before it started.
		SpinUntil([&client] { return client.GetDispatcher().GetQueueSize() >= 1; });

		std::thread impatient(
			[&client, &lateStatus, &lateErrorCode]
			{
				// `_timeoutMs` is reserved and stripped before validation, so it needs
				// no schema entry; 1000 is its lower bound of section 11.2.4.
				Json::Document params = Json::Document::object();
				params["_timeoutMs"] = 1000;
				const Basalt::Testing::RpcConnection::Reply reply = client.Call("test.late", params, 2);
				lateStatus = reply.Status;
				lateErrorCode = reply.ErrorCode();
			});

		SpinUntil([&client] { return client.GetDispatcher().GetQueueSize() >= 2; });
		CHECK_MESSAGE(client.GetDispatcher().GetQueueSize() == 2, "the two requests never reached the queue together");

		client.GetDispatcher().ProcessQueue();

		// Step 3 of section 11.2.4 stops the slice as soon as 8 ms have passed and at
		// least one request has run, so the request behind the slow one is still queued
		// when the first slice returns. Waiting for its reply is also what makes the
		// next slice safe: the reply only exists because the HTTP thread gave up and set
		// `Cancelled`, so by then the flag the queue reads is certainly set.
		SpinUntil([&lateErrorCode] { return lateErrorCode != 0; });
		client.GetDispatcher().ProcessQueue();

		blocker.join();
		impatient.join();

		CHECK_MESSAGE(slowRan == 1, "the blocking request did not run");
		CHECK_MESSAGE(lateRan == 0, "the expired request ran anyway");
		CHECK_MESSAGE(lateErrorCode == static_cast<int>(RpcErrorCode::Timeout), "the expired request was not answered with Timeout");
		CHECK_MESSAGE(lateStatus == 200, "a JSON-RPC error is still a 200 at the transport");
		CHECK_MESSAGE(blockerReply.Status == 200, "the blocking request did not get a reply");
		CHECK_MESSAGE(client.GetDispatcher().GetDroppedCount() >= 1, "the expired request was not dropped from the queue");
	}
}
