// The agent CLI's own tests, docs/design/13-Testing.md section 13.6.
//
// Two of section 11.5's promises are checked here and both are checked without a
// network: what `basaltctl` turns a command line into (the parser of
// 11-AgentControl.md section 11.5.3, which needs no server at all), and what it
// leaves with (section 11.5.4's exit codes, which need an editor for exactly one
// of the four).

#include "Basalt/FileSystem/FileSystem.h"
#include "Common/ChildProcess.h"
#include "Common/TestEnvironment.h"
#include "Editor/Common/HeadlessEditorFixture.h"

#include <Cli.h>
#include <Mcp.h>
#include <RpcClient.h>
#include <doctest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace
{
	using Basaltctl::CommandSchema;
	using Basaltctl::ParseResult;

	// One schema in the shape `engine.listCommands --schemas` answers it, so the
	// parser is exercised against the same document a running editor would give
	// it rather than a look-alike.
	CommandSchema MakeSchema(const std::string& method, nlohmann::json properties, std::vector<std::string> required)
	{
		CommandSchema schema;
		schema.Method = method;
		nlohmann::json params = nlohmann::json::object();
		params["type"] = "object";
		params["properties"] = std::move(properties);
		params["required"] = std::move(required);
		params["additionalProperties"] = false;
		schema.Params = std::move(params);
		return schema;
	}

	nlohmann::json Schema(const std::string& type)
	{
		return nlohmann::json{
			{ "type", type }
		};
	}

	nlohmann::json RefSchema()
	{
		return nlohmann::json{
			{ "oneOf", nlohmann::json::array({ nlohmann::json{ { "type", "string" } }, nlohmann::json{ { "type", "object" } } }) }
		};
	}

	std::vector<char*> MakeArguments(const std::vector<std::string>& words)
	{
		std::vector<char*> arguments;
		arguments.push_back(const_cast<char*>("basaltctl"));
		for (const std::string& word : words)
			arguments.push_back(const_cast<char*>(word.c_str()));
		return arguments;
	}

	// The registry the generated subcommands are typed against: one command per
	// schema type of section 11.5.3's table.
	std::vector<CommandSchema> TestRegistry()
	{
		std::vector<CommandSchema> schemas;
		schemas.push_back(MakeSchema("entity.create",
			{
				{ "Name",       Schema("string")																				  },
                { "Components", Schema("object")																				  },
                { "Position",   Schema("array")                                                                                   },
				{ "Count",      Schema("integer")																				 },
                { "Scale",      Schema("number")																				  },
                { "Active",     Schema("boolean")                                                                                 },
                { "Parent",     RefSchema()                                                                                       },
				{ "Tags",       Schema("array")																				   },
				{ "Fields",
                 { { "type", "object" }, { "properties", { { "Translation", Schema("array") }, { "Scale", Schema("array") } } } } }
        },
			{ "Name" }));
		schemas.push_back(MakeSchema("entity.createMany",
			{
				{ "Entities", Schema("array")  },
                { "Name",     Schema("string") }
        },
			{ "Entities" }));
		schemas.push_back(MakeSchema("scene.new",
			{
				{ "Settings", nlohmann::json{ { "type", "object" }, { "nullable", true } } }
        },
			{}));
		return schemas;
	}

	ParseResult ParseArgs(const std::vector<std::string>& words, const std::vector<CommandSchema>& schemas = TestRegistry())
	{
		std::vector<std::string> storage = words;
		std::vector<char*> arguments = MakeArguments(storage);
		return Basaltctl::ParseCommandLine(arguments, schemas);
	}

} // namespace

TEST_CASE("Enginectl: argument parsing maps to requests")
{
	SUBCASE("the documented example becomes one request")
	{
		const ParseResult parsed =
			ParseArgs({ "entity", "create", "--Name", "Block", "--Components", R"({"Mesh":{"Mesh":"engine://Meshes/Cube"}})" });
		CHECK_MESSAGE(parsed.Error.empty(), parsed.Error);
		CHECK(parsed.SubcommandKind == Basaltctl::Subcommand::Command);
		CHECK(parsed.Method == "entity.create");

		const nlohmann::json expected = {
			{ "Name",       "Block"												},
            { "Components", { { "Mesh", { { "Mesh", "engine://Meshes/Cube" } } } } }
		};
		CHECK(parsed.Params == expected);
	}

	SUBCASE("a flag of every schema type is parsed by its type")
	{
		const ParseResult parsed = ParseArgs({ "entity", "create", "--Name", "Block", "--Count", "3", "--Scale", "1.5", "--Active",
			"--Position", "[0,1,0]", "--Tags", R"(["a","b"])", "--Parent", R"({"Path":"Root/Block"})" });
		CHECK_MESSAGE(parsed.Error.empty(), parsed.Error);
		CHECK(parsed.Params.at("Name").is_string());
		CHECK(parsed.Params.at("Count").is_number_integer());
		CHECK(parsed.Params.at("Count").get<int>() == 3);
		CHECK(parsed.Params.at("Scale").is_number_float());
		CHECK(parsed.Params.at("Scale").get<double>() == doctest::Approx(1.5));
		// A boolean flag with no value means true, which is the one shape the schema
		// cannot show.
		CHECK(parsed.Params.at("Active").get<bool>());
		CHECK(parsed.Params.at("Position").is_array());
		CHECK(parsed.Params.at("Tags").size() == 2);
		// An EntityRef is JSON text or a string; both are legal, and `{` decides.
		CHECK(parsed.Params.at("Parent").is_object());
	}

	SUBCASE("a ref flag also accepts a plain string")
	{
		const ParseResult parsed = ParseArgs({ "entity", "create", "--Name", "Block", "--Parent", "Root/Block" });
		CHECK_MESSAGE(parsed.Error.empty(), parsed.Error);
		CHECK(parsed.Params.at("Parent").is_string());
		CHECK(parsed.Params.at("Parent").get<std::string>() == "Root/Block");
	}

	SUBCASE("a dotted flag sets a nested value")
	{
		const ParseResult parsed =
			ParseArgs({ "entity", "create", "--Name", "Block", "--Fields.Translation", "[0,1,0]", "--Fields.Scale", "[2,2,2]" });
		CHECK_MESSAGE(parsed.Error.empty(), parsed.Error);
		CHECK(parsed.Params.at("Fields").at("Translation") == nlohmann::json::array({ 0, 1, 0 }));
		CHECK(parsed.Params.at("Fields").at("Scale") == nlohmann::json::array({ 2, 2, 2 }));
	}

	SUBCASE("--params supplies a base object and the flags override it")
	{
		const ParseResult parsed =
			ParseArgs({ "entity", "create", "--params", R"({"Name":"Base","Count":1})", "--Name", "Block", "--Count", "2" });
		CHECK_MESSAGE(parsed.Error.empty(), parsed.Error);
		CHECK(parsed.Params.at("Name").get<std::string>() == "Block");
		CHECK(parsed.Params.at("Count").get<int>() == 2);
	}

	SUBCASE("the verb may be kebab-case")
	{
		const ParseResult parsed = ParseArgs({ "entity", "create-many", "--Entities", R"([{"Name":"Block"}])" });
		CHECK_MESSAGE(parsed.Error.empty(), parsed.Error);
		CHECK(parsed.Method == "entity.createMany");
		CHECK(parsed.Params.at("Entities").size() == 1);
	}

	SUBCASE("a value of the wrong type, and a missing required parameter, are usage errors")
	{
		const ParseResult notANumber = ParseArgs({ "entity", "create", "--Name", "Block", "--Count", "three" });
		CHECK_FALSE(notANumber.Error.empty());
		CHECK(notANumber.Exit == Basaltctl::ExitCode::Usage);
		// Section 11.5.3: the table is printed with it, so the caller sees what was
		// missing rather than only that something was.
		CHECK(notANumber.Help.find("--Name") != std::string::npos);

		const ParseResult missing = ParseArgs({ "entity", "create" });
		CHECK_FALSE(missing.Error.empty());
		CHECK(missing.Error.find("Name") != std::string::npos);
		CHECK(missing.Exit == Basaltctl::ExitCode::Usage);
	}

	SUBCASE("--help prints the parameter table and sends nothing")
	{
		const ParseResult parsed = ParseArgs({ "entity", "create", "--help" });
		CHECK(parsed.HelpRequested);
		CHECK(parsed.Error.empty());
		CHECK(parsed.Help.find("entity.create") != std::string::npos);
		CHECK(parsed.Help.find("--Count <integer>") != std::string::npos);
	}

	SUBCASE("the subcommands that need no schema parse without a registry")
	{
		const std::vector<CommandSchema> none;
		CHECK(ParseArgs({ "version" }, none).SubcommandKind == Basaltctl::Subcommand::Version);

		const ParseResult call = ParseArgs({ "call", "entity.create", R"({"Name":"Block"})" }, none);
		CHECK(call.SubcommandKind == Basaltctl::Subcommand::Call);
		CHECK(call.Method == "entity.create");
		CHECK(call.Params.at("Name").get<std::string>() == "Block");

		const ParseResult bare = ParseArgs({ "call", "engine.ping" }, none);
		CHECK(bare.Params == nlohmann::json::object());

		const ParseResult logs = ParseArgs({ "logs", "--level", "Warn", "--tag", "Renderer", "--follow" }, none);
		CHECK(logs.SubcommandKind == Basaltctl::Subcommand::Logs);
		CHECK(logs.Level == "Warn");
		CHECK(logs.Follow);
		CHECK(logs.Params.at("Tags")[0].get<std::string>() == "Renderer");

		CHECK(ParseArgs({ "status" }, none).SubcommandKind == Basaltctl::Subcommand::Status);
		CHECK(ParseArgs({ "commands", "--schemas" }, none).Schemas);
		CHECK(ParseArgs({ "batch", "requests.json", "--atomic" }, none).Atomic);
		CHECK(ParseArgs({ "--pretty", "version" }, none).Pretty);
		CHECK(ParseArgs({ "--project", "/tmp/x", "status" }, none).Project == "/tmp/x");
	}
}

TEST_CASE("Enginectl: exit codes")
{
	using Basalt::Testing::HeadlessEditorFixture;
	using Basalt::Testing::RunChildProcess;

	// The child's output goes to a file of this test's own, which exists for as long
	// as the environment does: four subcases each run the executable and each needs
	// somewhere to put what it said.
	const Basalt::Testing::TestEnvironment environment;
	const std::string output = Basalt::FileSystem::ToUtf8(environment.GetTempDirectory() / "basaltctl.out");

	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE_MESSAGE(fixture.IsRunning(), "the headless editor is running");
	fixture.Tick(2);

	const std::string project = Basalt::FileSystem::ToUtf8(fixture.GetProjectDirectory());

	// What the child said, for the failure message: an exit code with no reason is
	// the hardest kind of failure to read.
	const auto ReportOutput = [&output](const int status)
	{
		std::ifstream stream(output);
		std::ostringstream contents;
		contents << stream.rdbuf();
		INFO("basaltctl left " << status << " and said: " << contents.str());
	};

	// The editor is this process and its dispatcher answers between frames, so the
	// child runs on a thread while the frames run here: waiting for the child on the
	// main thread would be a deadlock, and the request would time out instead of
	// being answered. The deadline is short for the same reason in reverse -- a call
	// that is never answered must not cost two minutes.
	bool ran = false;
	const auto RunCtl = [&](const std::vector<std::string>& arguments, int& status)
	{
		std::vector<std::string> withDeadline = arguments;
		withDeadline.insert(withDeadline.begin(), { "--timeout", "3000" });

		std::atomic<bool> finished{ false };
		std::thread child(
			[&]
			{
				status = -1;
				ran = RunChildProcess(BS_ENGINECTL_EXECUTABLE, withDeadline, output, status);
				finished = true;
			});
		for (int frame = 0; frame < 6000 && !finished.load(); ++frame)
			fixture.Tick(1);
		child.join();
	};

	SUBCASE("a successful call leaves 0")
	{
		int status = -1;
		RunCtl({ "--project", project, "status" }, status);
		REQUIRE_MESSAGE(ran, "basaltctl ran");
		if (status != 0) ReportOutput(status);
		CHECK(status == 0);
	}

	SUBCASE("an RPC error leaves 1")
	{
		int status = -1;
		RunCtl({ "--project", project, "call", "engine.noSuchMethod", "{}" }, status);
		REQUIRE_MESSAGE(ran, "basaltctl ran");
		if (status != 1) ReportOutput(status);
		CHECK(status == 1);
	}

	SUBCASE("a usage error leaves 2")
	{
		int status = -1;
		RunCtl({ "--project", project, "entity", "noSuchVerb", "--Name", "Block" }, status);
		REQUIRE_MESSAGE(ran, "basaltctl ran");
		if (status != 2) ReportOutput(status);
		CHECK(status == 2);

		int unknownFlag = -1;
		RunCtl({ "--project", project, "entity", "create", "--NoSuchParameter", "1" }, unknownFlag);
		REQUIRE_MESSAGE(ran, "basaltctl ran");
		if (unknownFlag != 2) ReportOutput(unknownFlag);
		CHECK(unknownFlag == 2);
	}

	SUBCASE("no running editor leaves 3")
	{
		// A project with no `.basalt/rpc.json`: nothing is reachable, which is exit 3
		// rather than the RPC error a reachable editor would give.
		const std::filesystem::path empty = environment.GetTempDirectory() / "EmptyProject";
		std::filesystem::create_directories(empty);

		// No frames are needed: nothing is sent, because there is nothing to send to.
		int status = -1;
		ran = RunChildProcess(BS_ENGINECTL_EXECUTABLE, { "--project", Basalt::FileSystem::ToUtf8(empty), "status" }, output, status);
		REQUIRE_MESSAGE(ran, "basaltctl ran");
		if (status != 3) ReportOutput(status);
		CHECK(status == 3);
	}

	SUBCASE("the exit codes are decided by the outcome, not by the plumbing")
	{
		using Basaltctl::ExitCodeFor;
		const nlohmann::json error = {
			{ "code",    -32601      },
            { "message", "not found" }
		};

		CHECK(ExitCodeFor(true, nullptr, false, false, false) == Basaltctl::ExitCode::Success);
		CHECK(ExitCodeFor(true, &error, false, false, false) == Basaltctl::ExitCode::RpcError);
		CHECK(ExitCodeFor(true, nullptr, true, false, false) == Basaltctl::ExitCode::RpcError);
		CHECK(ExitCodeFor(false, nullptr, false, false, false) == Basaltctl::ExitCode::Usage);
		CHECK(ExitCodeFor(true, nullptr, false, true, false) == Basaltctl::ExitCode::NoEditor);
		CHECK(ExitCodeFor(true, nullptr, false, false, true) == Basaltctl::ExitCode::Timeout);
		// A usage error is decided before anything is sent, so it wins over the rest.
		CHECK(ExitCodeFor(false, &error, true, true, true) == Basaltctl::ExitCode::Usage);
	}

	fixture.Stop();
}

namespace
{
	// Indexing a missing key of a `const` nlohmann document is an assertion, not a
	// null, so every field the protocol may omit is read through this.
	const nlohmann::json& At(const nlohmann::json& object, const std::string& key)
	{
		static const nlohmann::json absent = nlohmann::json{};
		if (!object.is_object() || !object.contains(key)) return absent;
		return object[key];
	}
} // namespace

TEST_CASE("Enginectl: mcp tools list matches registry")
{
	using Basalt::Testing::HeadlessEditorFixture;

	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE_MESSAGE(fixture.IsRunning(), "the headless editor is running");
	fixture.Tick(2);

	// A session against the running editor, driven by handing it request lines: the
	// stdio loop of section 11.5.6 is a function of one line and a session, so the
	// protocol is tested without a subprocess and a client.
	Basaltctl::McpSession session;
	session.Project = Basalt::FileSystem::ToUtf8(fixture.GetProjectDirectory());
	// The session runs its own client on this thread and the editor answers between
	// frames, so the request is made while the frames run -- the same shape as the
	// CLI's exit-code test, minus the subprocess.
	const auto OnEditorThread = [&fixture](const std::function<void()>& work)
	{
		std::atomic<bool> finished{ false };
		std::thread worker(
			[&]
			{
				work();
				finished = true;
			});
		for (int frame = 0; frame < 6000 && !finished.load(); ++frame)
			fixture.Tick(1);
		worker.join();
	};

	const auto RoundTrip = [&](const std::string& line)
	{
		std::string answer;
		OnEditorThread([&] { answer = Basaltctl::HandleLine(session, line); });
		return nlohmann::json::parse(answer, nullptr, false);
	};
	(void)RoundTrip(R"({"jsonrpc":"2.0","id":1,"method":"server/discover"})");
	INFO("attach error: " << session.AttachError);
	REQUIRE_MESSAGE(session.Attached, "the session attached to the running editor");

	const nlohmann::json listing = RoundTrip(R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})");
	REQUIRE_MESSAGE(listing.contains("result"), listing.dump());
	const nlohmann::json& tools = At(At(listing, "result"), "tools");

	SUBCASE("every registered command is one tool, named engine_<namespace>_<verb>")
	{
		Basaltctl::CallOutcome registry;
		OnEditorThread(
			[&]
			{
				registry = session.Client.Call("engine.listCommands",
					{
						{ "IncludeSchemas", true }
                });
			});
		REQUIRE_MESSAGE(registry.Ok, registry.TransportError);

		std::set<std::string> expected;
		for (const nlohmann::json& command : registry.Result["Commands"])
		{
			expected.insert(Basaltctl::ToolName(At(command, "Method").get<std::string>()));
		}

		std::set<std::string> listed;
		for (const nlohmann::json& tool : tools)
		{
			// Section 11.5.6: names use only [A-Za-z0-9_].
			const std::string name = At(tool, "name").get<std::string>();
			CHECK(std::all_of(
				name.begin(), name.end(), [](const unsigned char character) { return std::isalnum(character) != 0 || character == '_'; }));
			listed.insert(name);
		}
		CHECK(listed == expected);
	}

	SUBCASE("a tool carries the command's description, flags, input and output schemas")
	{
		const auto find = [&tools](const std::string& name)
		{
			const auto found =
				std::find_if(tools.begin(), tools.end(), [&name](const nlohmann::json& tool) { return At(tool, "name") == name; });
			return found == tools.end() ? nlohmann::json{} : *found;
		};

		const nlohmann::json create = find("engine_entity_create");
		REQUIRE_MESSAGE(!create.is_null(), "entity.create is exposed");
		CHECK(At(create, "description").get<std::string>().find("mutating") != std::string::npos);
		CHECK(At(create, "inputSchema").contains("properties"));
		CHECK(create.contains("outputSchema"));

		// Section 11.5.6: a job command's tool takes `NoWait`, which the RPC layer has
		// no such parameter -- waiting is the client's rule (11.4.21). Which commands
		// those are is the registry's answer, not this test's, so the check follows it.
		int jobTools = 0;
		for (const nlohmann::json& tool : tools)
		{
			// A command with no parameters has no `properties` at all, and indexing a
			// missing key is an assertion, not a false.
			const bool hasNoWait =
				At(tool, "inputSchema").contains("properties") && At(tool, "inputSchema").at("properties").contains("NoWait");
			if (hasNoWait) ++jobTools;
		}
		// Every tool that takes NoWait is a job command, and at least one exists: the
		// asset pipeline's imports return jobs (11.4.21).
		CHECK(jobTools > 0);
		const nlohmann::json thumbnail = find("engine_asset_thumbnail");
		if (!thumbnail.is_null())
		{
			// A frame-spanning command is not a job command, and does not take NoWait.
			CHECK_FALSE(At(thumbnail, "inputSchema").at("properties").contains("NoWait"));
		}

		// A command with no parameters still has a schema, and it rejects extras.
		const nlohmann::json ping = find("engine_engine_ping");
		if (!ping.is_null())
		{
			// `value("additionalProperties", false)` reads the flag through
			// get<bool>, which GCC 13 flags as a possible null dereference inside
			// nlohmann's narrowing conversion; compare the published value instead.
			CHECK(At(ping, "inputSchema").contains("additionalProperties"));
			CHECK(At(ping, "inputSchema").at("additionalProperties") == false);
		}
	}

	SUBCASE("the three protocol revisions are served, and a fourth is refused")
	{
		const nlohmann::json discover = RoundTrip(R"({"jsonrpc":"2.0","id":3,"method":"server/discover"})");
		CHECK(At(At(discover, "result"), "protocolVersion") == Basaltctl::ModernRevision);
		CHECK(At(At(At(discover, "result"), "serverInfo"), "name") == "basaltctl");
		CHECK(At(At(At(At(discover, "result"), "capabilities"), "tools"), "listChanged") == false);

		for (const char* revision : { Basaltctl::LegacyRevision, Basaltctl::OldestRevision })
		{
			const std::string line =
				std::string("{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"") + revision +
				"\"}}";
			const nlohmann::json answer = RoundTrip(line);
			INFO("initialize request: " << line);
			REQUIRE_MESSAGE(answer.is_object(), "the initialize answer is JSON");
			CHECK(At(At(answer, "result"), "protocolVersion") == revision);
		}

		// An `initialize` naming a revision nobody speaks gets the modern legacy one.
		const nlohmann::json unknown =
			RoundTrip(R"({"jsonrpc":"2.0","id":5,"method":"initialize","params":{"protocolVersion":"1999-01-01"}})");
		CHECK(At(At(unknown, "result"), "protocolVersion") == Basaltctl::LegacyRevision);

		// A modern request carrying a version this server does not speak is -32022.
		const nlohmann::json refused =
			RoundTrip(R"({"jsonrpc":"2.0","id":6,"_meta":{"io.modelcontextprotocol/protocolVersion":"1999-01-01"},"method":"tools/list"})");
		CHECK(At(At(refused, "error"), "code") == Basaltctl::UnsupportedProtocolVersion);
		CHECK(At(At(At(refused, "error"), "data"), "requested") == "1999-01-01");
		CHECK(At(At(At(refused, "error"), "data"), "supported").size() == 3);
	}

	fixture.Stop();
}

TEST_CASE("Enginectl: mcp call round trip")
{
	using Basalt::Testing::HeadlessEditorFixture;

	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE_MESSAGE(fixture.IsRunning(), "the headless editor is running");
	fixture.Tick(2);

	Basaltctl::McpSession session;
	session.Project = Basalt::FileSystem::ToUtf8(fixture.GetProjectDirectory());
	// The session runs its own client on this thread and the editor answers between
	// frames, so the request is made while the frames run -- the same shape as the
	// CLI's exit-code test, minus the subprocess.
	const auto OnEditorThread = [&fixture](const std::function<void()>& work)
	{
		std::atomic<bool> finished{ false };
		std::thread worker(
			[&]
			{
				work();
				finished = true;
			});
		for (int frame = 0; frame < 6000 && !finished.load(); ++frame)
			fixture.Tick(1);
		worker.join();
	};

	const auto RoundTrip = [&](const std::string& line)
	{
		std::string answer;
		OnEditorThread([&] { answer = Basaltctl::HandleLine(session, line); });
		return nlohmann::json::parse(answer, nullptr, false);
	};
	(void)RoundTrip(R"({"jsonrpc":"2.0","id":1,"method":"server/discover"})");
	INFO("attach error: " << session.AttachError);
	REQUIRE_MESSAGE(session.Attached, "the session attached to the running editor");

	SUBCASE("tools/call creates an entity and answers with structured content")
	{
		const nlohmann::json answer = RoundTrip(
			R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"engine_entity_create","arguments":{"Name":"FromMcp"}}})");
		REQUIRE_MESSAGE(answer.contains("result"), answer.dump());
		CHECK(At(At(At(answer, "result"), "structuredContent"), "Path").get<std::string>().find("FromMcp") != std::string::npos);
		// The compact JSON of the same result, because a client that reads only
		// `content` still has to get the data.
		const nlohmann::json& content = At(At(answer, "result"), "content");
		REQUIRE_MESSAGE(content.is_array(), "the result carries a content array");
		REQUIRE_MESSAGE(!content.empty(), "the result carries at least one content part");
		CHECK(At(content[0], "type") == "text");
		CHECK(nlohmann::json::parse(At(content[0], "text").get<std::string>()).contains("ID"));
		CHECK_FALSE(At(answer, "result").contains("isError"));
	}

	SUBCASE("an RPC error is a tool result that says it failed")
	{
		const nlohmann::json answer = RoundTrip(
			R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"engine_entity_get","arguments":{"Entity":"not-a-uuid"}}})");
		REQUIRE_MESSAGE(answer.contains("result"), answer.dump());
		CHECK(At(At(answer, "result"), "isError") == true);
		// Section 11.5.6's text: "<Name> (<code>): <message>" then the data.
		const nlohmann::json& content = At(At(answer, "result"), "content");
		REQUIRE_MESSAGE(content.is_array(), "the failed result carries a content array");
		REQUIRE_MESSAGE(!content.empty(), "the failed result carries at least one part");
		CHECK(At(content[0], "text").get<std::string>().find("(") != std::string::npos);
	}

	SUBCASE("an unknown tool is a JSON-RPC error, not a tool result")
	{
		const nlohmann::json answer = RoundTrip(R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"engine_nope_nope"}})");
		CHECK(At(At(answer, "error"), "code") == -32602);
	}

	SUBCASE("resources list the three documents")
	{
		const nlohmann::json answer = RoundTrip(R"({"jsonrpc":"2.0","id":5,"method":"resources/list"})");
		REQUIRE_MESSAGE(answer.contains("result"), answer.dump());
		std::vector<std::string> uris;
		for (const nlohmann::json& resource : At(At(answer, "result"), "resources"))
		{
			uris.push_back(At(resource, "uri").get<std::string>());
			CHECK(At(resource, "mimeType") == "text/markdown");
		}
		CHECK(uris == Basaltctl::ResourceUris());

		// A URI this server does not serve is the client's mistake (-32602); a URI it
		// does serve whose document is not generated in this build is the build's
		// (-32002). The two must not look alike.
		const nlohmann::json typo =
			RoundTrip(R"({"jsonrpc":"2.0","id":6,"method":"resources/read","params":{"uri":"engine://docs/nope"}})");
		CHECK(At(At(typo, "error"), "code") == -32602);

		const nlohmann::json unbuilt =
			RoundTrip(R"({"jsonrpc":"2.0","id":7,"method":"resources/read","params":{"uri":"engine://docs/commands"}})");
		// The documents are generated in M10.10; until then the URI is known and the
		// file is not there.
		const int code = At(At(unbuilt, "error"), "code").get<int>();
		INFO("read answer: " << unbuilt.dump());
		const bool served = At(unbuilt, "result").contains("contents");
		if (!served) CHECK_MESSAGE(code == -32002, "the read reports a missing document");
	}

	fixture.Stop();
}
