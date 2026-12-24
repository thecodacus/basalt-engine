// The `lua` RPC namespace, docs/design/11-AgentControl.md section 11.4.15, driven
// through a real headless editor with a play session running.
//
// `lua.eval` runs a chunk in the session's VM, so what is being tested is the
// editor's half: the section 11.3.4 context rules, the `Logs` the chunk printed,
// and the section 11.3.5 `ScriptError` a failure becomes. Section 9.7.3's compile,
// watchdog and conversion have their own cases in
// Tests/Basalt/Scripting/ScriptEngineTests.cpp.
//
// These cases are in no doctest suite, as every case the `Rpc:*` coverage gate of
// 13-Testing.md section 13.6.3 selects is: 13.3 records why, and the gate runs them.

#include "Basalt/FileSystem/FileSystem.h"
#include "Common/TestEnvironment.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/Rpc/RpcError.h"
#include "Editor/Rpc/RpcProtocol.h"

#include <doctest.h>

#include <string>

using namespace Basalt;
using Basalt::Testing::HeadlessEditorFixture;

namespace
{
	// A script class with a property and a callback, so a chunk has something of the
	// running game to look at.
	const char* const BoardSource = "local Board = {\n\tProperties = {\n\t\tScore = { Type = \"Int\", Default = 0 }\n\t}\n}\n"
									"function Board:OnUpdate(dt) end\nreturn Board\n";

	// Starts a project, gives it the board script and plays it. Section 11.3.4's
	// default context is `Play` while the editor is playing, which is the half of
	// `lua.eval` that has a VM behind it.
	void StartPlaying(HeadlessEditorFixture& fixture)
	{
		fixture.Start();
		REQUIRE_MESSAGE(fixture.IsRunning(), "the headless editor is running");

		Json::Document board = Json::Document::object();
		board["Path"] = "Scripts/Board.lua";
		board["Source"] = BoardSource;
		const Basalt::Testing::RpcConnection::Reply written = fixture.Call("script.write", &board);
		if (written.Status != 200) CAPTURE(written.Body);
		REQUIRE_MESSAGE(written.Status == 200, "the board script was written");

		// Started Paused, the way a session an agent inspects is: nothing steps while
		// the handler holds the main thread.
		Json::Document paused = Json::Document::object();
		paused["StartPaused"] = true;
		const Basalt::Testing::RpcConnection::Reply started = fixture.Call("play.start", &paused);
		if (started.Status != 200) CAPTURE(started.Body);
		REQUIRE_MESSAGE(started.Status == 200, "the session started");
	}
} // namespace

TEST_CASE("Rpc: lua.eval succeeds")
{
	HeadlessEditorFixture fixture;
	StartPlaying(fixture);

	// Section 9.7.3 step 1's second attempt: a plain expression is what an agent
	// types, so a chunk that does not compile on its own is retried with `return` in
	// front of it.
	Json::Document expression = Json::Document::object();
	expression["Code"] = "1 + 1";
	const Basalt::Testing::RpcConnection::Reply summed = fixture.Call("lua.eval", &expression);
	if (summed.Status != 200) CAPTURE(summed.Body);
	REQUIRE(summed.Status == 200);
	CHECK(summed.ResultJson().at("Result").get<double>() == 2.0);
	CHECK(summed.ResultJson().at("Logs").empty());

	// Section 11.4.15's example shape: the result is whatever the chunk returned and
	// `Logs` holds what it printed.
	Json::Document look = Json::Document::object();
	look["Code"] = "print('hello from the chunk')\nreturn { Answer = 42, Items = { 1, 2, 3 } }";
	const Basalt::Testing::RpcConnection::Reply looked = fixture.Call("lua.eval", &look);
	if (looked.Status != 200) CAPTURE(looked.Body);
	REQUIRE(looked.Status == 200);
	const Json::Document value = looked.ResultJson().at("Result");
	CHECK(value.at("Answer").get<int>() == 42);
	CHECK(value.at("Items").size() == 3);
	CHECK(value.at("Items")[2].get<int>() == 3);
	CHECK(looked.ResultJson().at("Logs").size() == 1);
	CHECK(looked.ResultJson().at("Logs")[0].get<std::string>() == "hello from the chunk");

	// A chunk that returns nothing at all is null rather than missing.
	Json::Document silent = Json::Document::object();
	silent["Code"] = "local unused = 1";
	const Basalt::Testing::RpcConnection::Reply nothing = fixture.Call("lua.eval", &silent);
	REQUIRE(nothing.Status == 200);
	CHECK(nothing.ResultJson().at("Result").is_null());

	// A chunk that raises is section 11.3.5's `ScriptError`: the file is the chunk
	// name section 9.7.3 compiles under, the line the one Lua blamed, and the
	// traceback the VM rendered while the error was still on its stack.
	Json::Document raising = Json::Document::object();
	raising["Code"] = "local function inner()\n\terror('the chunk failed on purpose')\nend\ninner()";
	const Basalt::Testing::RpcConnection::Reply failed = fixture.Call("lua.eval", &raising);
	CHECK(failed.ErrorCode() == static_cast<int>(RpcErrorCode::ScriptError));
	const Json::Document error = failed.ErrorJson();
	CHECK(error.at("data").at("Name").get<std::string>() == "ScriptError");
	CHECK(error.at("data").at("File").get<std::string>() == "eval");
	CHECK(error.at("data").at("Line").get<int>() > 0);
	CHECK_MESSAGE(!error.at("data").at("Traceback").get<std::string>().empty(), "the traceback names the call that failed");
	// Section 11.3.5's envelope: the message is the error's own `message`, and `data`
	// carries what only a script failure has.
	CHECK_MESSAGE(
		error.at("message").get<std::string>().find("the chunk failed on purpose") != std::string::npos, "the message is Lua's own");

	// The default context follows the editor state (section 11.3.4), and asking for the
	// one that has no VM is refused rather than answered with a chunk that did nothing.
	Json::Document editContext = Json::Document::object();
	editContext["Code"] = "return 1";
	editContext["Context"] = "Edit";
	CHECK(fixture.Call("lua.eval", &editContext).ErrorCode() == static_cast<int>(RpcErrorCode::InvalidState));
}

TEST_CASE("Rpc: lua.eval rejects invalid params")
{
	HeadlessEditorFixture fixture;
	StartPlaying(fixture);

	// `Code` is required, and an unknown parameter is one too many.
	CHECK(fixture.Call("lua.eval").ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	Json::Document extra = Json::Document::object();
	extra["Code"] = "return 1";
	extra["Quiet"] = true;
	CHECK(fixture.Call("lua.eval", &extra).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Section 11.3.4's closed set of contexts.
	Json::Document wrongContext = Json::Document::object();
	wrongContext["Code"] = "return 1";
	wrongContext["Context"] = "Runtime";
	CHECK(fixture.Call("lua.eval", &wrongContext).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Section 11.4.15's bound on a chunk.
	Json::Document tooLarge = Json::Document::object();
	tooLarge["Code"] = std::string(1024 * 1024 + 1, 'x');
	CHECK(fixture.Call("lua.eval", &tooLarge).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}
