// The RPC server as the editor itself runs it, docs/design/11-AgentControl.md
// sections 11.2.1 and 11.4.1.
//
// RpcServerTests.cpp builds its own registry and its own server; this file drives
// a real headless editor and talks to the server the editor started for itself,
// which is the only way to test that the layer wired the two together -- that the
// commands are registered, that the context can reach the registry, and that the
// port and token in the editor's connection file are the ones that work.

#include "Common/TestEnvironment.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorLayer.h"
#include "Editor/Rpc/SchemaValidator.h"

#include <doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

using namespace Basalt;
using Basalt::Testing::HeadlessEditorFixture;

TEST_CASE("Rpc: the editor serves its own command list")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// The editor's own server, on the port it picked at start-up.
	const Basalt::Testing::RpcConnection connection = fixture.GetRpc();
	CHECK(connection.GetPort() != 0);
	CHECK(connection.GetToken().size() == 32);

	Basalt::Testing::RpcConnection::Request outgoing;
	Json::Document request = Json::Document::object();
	request["jsonrpc"] = Editor::JsonRpcVersion;
	request["id"] = 1;
	request["method"] = "engine.listCommands";
	request["params"] = Json::Document({
		{ "IncludeSchemas", true }
    });
	outgoing.Body = Json::DumpCompact(request);
	outgoing.Headers["Authorization"] = "Bearer " + connection.GetToken();

	// The request runs its handler on the main thread, so it is sent from a helper
	// thread while the test thread ticks the editor: sending it from here and
	// ticking afterwards would wait for a queue that only this thread runs.
	Basalt::Testing::RpcConnection::Reply reply;
	std::atomic<bool> answered{ false };
	std::thread sender(
		[&]
		{
			// A long read timeout: under load a frame of this editor takes a second
			// rather than a millisecond, and a slow machine is not a failure.
			reply = connection.Send(outgoing, 180);
			answered.store(true);
		});
	// A wall clock rather than a frame count for the same reason.
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(180);
	while (!answered.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
	{
		fixture.Tick();
	}
	sender.join();

	CHECK(reply.Status == 200);
	const Json::Document commands = reply.ResultJson()["Commands"];
	REQUIRE(commands.is_array());
	CHECK(commands.size() >= 1);

	std::vector<std::string> methods;
	for (const Json::Document& entry : commands)
	{
		methods.push_back(entry["Method"].get<std::string>());
		const std::vector<Basalt::Editor::RpcValidationError> problems =
			Basalt::Editor::CheckSchema(entry["ParamsSchema"], entry["Method"].get<std::string>());
		CHECK(problems.empty());
	}
	CHECK(std::find(methods.begin(), methods.end(), "engine.listCommands") != methods.end());

	// The same registry the running editor answers from, so the two answers agree.
	const std::vector<const Editor::RpcCommandInfo*> registered = fixture.GetEditorLayer().GetCommandRegistry().List();
	CHECK(commands.size() == registered.size());
	CHECK(fixture.GetEditorLayer().GetContext().GetCommandRegistry() == &fixture.GetEditorLayer().GetCommandRegistry());
}
