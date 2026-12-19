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
#include <RpcClient.h>
#include <doctest.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <filesystem>
#include <fstream>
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
