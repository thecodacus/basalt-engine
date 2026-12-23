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
#include <EditorProcess.h>
#include <Mcp.h>
#include <RpcClient.h>
#include <doctest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#include <stdlib.h>
#else
#include <stdlib.h>
#include <unistd.h>
#endif

namespace
{
	using Basaltctl::CommandSchema;
	using Basaltctl::ParseResult;

	// This process's own identifier, which is the one that makes a connection-info
	// file's `Pid` alive without starting anything.
	std::int32_t CurrentProcessId()
	{
#if defined(_WIN32)
		return static_cast<std::int32_t>(::_getpid());
#else
		return static_cast<std::int32_t>(::getpid());
#endif
	}

	// Runs `work` on its own thread while the editor is ticked, and keeps ticking
	// until it is done. The tick count is not the limit -- the wall clock is. The
	// editor answers a queued request on its next frame, so a loop that runs out of
	// frames stops answering while the worker is still waiting for the answer: the
	// frames go by in a fraction of a second and the worker, competing for a core
	// with everything else the machine is doing, has not even connected yet. This is
	// the shape HeadlessEditorFixture::Call uses, for the same reason.
	void RunWhileTicking(Basalt::Testing::HeadlessEditorFixture& fixture, const std::function<void()>& work)
	{
		std::atomic<bool> finished{ false };
		std::thread worker(
			[&]
			{
				work();
				finished = true;
			});
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(180);
		while (!finished.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
			fixture.Tick(1);
		worker.join();
	}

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

TEST_SUITE("Editor")
{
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

		SUBCASE("screenshot's flags become the command's own params")
		{
			const ParseResult parsed = ParseArgs(
				{ "screenshot", "--camera", "Game", "--size", "720x900", "--out", "/tmp/tetris.png", "--debug-view", "Wireframe" });
			CHECK_MESSAGE(parsed.Error.empty(), parsed.Error);
			CHECK(parsed.SubcommandKind == Basaltctl::Subcommand::Screenshot);
			CHECK(parsed.Camera == "Game");
			CHECK(parsed.Out == "/tmp/tetris.png");
			CHECK(parsed.Params.at("Width").get<int>() == 720);
			CHECK(parsed.Params.at("Height").get<int>() == 900);
			CHECK(parsed.Params.at("DebugView").get<std::string>() == "Wireframe");
			// The two names are what the command knows; an entity is named the way section
			// 11.3.2 names one, and a path is a path rather than a name.
			CHECK(ParseArgs({ "screenshot", "--camera", "Editor" }).Params.at("Camera") == "Editor");
			CHECK(ParseArgs({ "screenshot", "--camera", "Root/Camera" }).Params.at("Camera").at("Path") == "Root/Camera");
			CHECK(ParseArgs({ "screenshot", "--camera", "MainCamera" }).Params.at("Camera").at("Name") == "MainCamera");

			// A size the command would refuse is refused here, where the reason is readable.
			const ParseResult tooSmall = ParseArgs({ "screenshot", "--size", "8x8" });
			CHECK(!tooSmall.Error.empty());
			CHECK(tooSmall.Exit == Basaltctl::ExitCode::Usage);
			const ParseResult malformed = ParseArgs({ "screenshot", "--size", "720" });
			CHECK(!malformed.Error.empty());
			CHECK(malformed.Exit == Basaltctl::ExitCode::Usage);
			// Nothing written means nothing sent: the command's own default is used.
			CHECK(ParseArgs({ "screenshot" }).Params.empty());
		}

		SUBCASE("export's flags become the command's own params")
		{
			const ParseResult parsed = ParseArgs({ "export", "--out", "/tmp/tetris", "--config", "Release", "--smoke-frames", "60" });
			CHECK_MESSAGE(parsed.Error.empty(), parsed.Error);
			CHECK(parsed.SubcommandKind == Basaltctl::Subcommand::Export);
			CHECK(parsed.ExportOut == "/tmp/tetris");
			CHECK(parsed.Params.at("OutputDir").get<std::string>() == "/tmp/tetris");
			CHECK(parsed.Params.at("Config").get<std::string>() == "Release");
			CHECK(parsed.Params.at("SmokeTestFrames").get<int>() == 60);

			// Nothing written means nothing sent, so the editor's own defaults hold.
			CHECK(ParseArgs({ "export" }).Params.empty());
			// Zero is a value the section allows -- it skips the smoke test -- and is
			// not mistaken for "not given".
			CHECK(ParseArgs({ "export", "--smoke-frames", "0" }).Params.at("SmokeTestFrames").get<int>() == 0);

			const ParseResult badConfig = ParseArgs({ "export", "--config", "Debug" });
			CHECK(!badConfig.Error.empty());
			CHECK(badConfig.Exit == Basaltctl::ExitCode::Usage);
			const ParseResult badFrames = ParseArgs({ "export", "--smoke-frames", "100001" });
			CHECK(!badFrames.Error.empty());
			CHECK(badFrames.Exit == Basaltctl::ExitCode::Usage);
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

			// Section 11.5.2's `test [<filter>]`, whose flags belong to it and nowhere
			// else: on another subcommand they are positionals.
			const ParseResult testRun =
				ParseArgs({ "test", "Board/*", "--test-report", "junit.xml", "--stop-on-failure", "--coverage" }, none);
			CHECK(testRun.SubcommandKind == Basaltctl::Subcommand::Test);
			CHECK(testRun.TestFilter == "Board/*");
			CHECK(testRun.TestReport == "junit.xml");
			CHECK(testRun.StopOnFailure);
			CHECK(testRun.Coverage);
			// No filter is section 11.4.19's `*`, so nothing is sent for one.
			CHECK(ParseArgs({ "test" }, none).TestFilter.empty());
			CHECK(ParseArgs({ "--pretty", "version" }, none).Pretty);
			CHECK(ParseArgs({ "--project", "/tmp/x", "status" }, none).Project == "/tmp/x");

			// `help` needs neither an editor nor a registry, which is when somebody
			// reaches for it, so it is its own subcommand rather than `commands`.
			CHECK(ParseArgs({ "help" }, none).SubcommandKind == Basaltctl::Subcommand::Help);
			CHECK(ParseArgs({ "--help" }, none).SubcommandKind == Basaltctl::Subcommand::Help);
		}

		SUBCASE("the flags whose parameter is an enum take the spellings a person types")
		{
			const std::vector<CommandSchema> none;

			// `basaltctl logs --level warn` is the spelling the repository's own examples
			// use, and `MinLevel`'s schema is an enum of identifiers: it used to be sent
			// verbatim and refused with "must be one of the listed values".
			CHECK(ParseArgs({ "logs", "--level", "warn" }, none).Level == "Warn");
			CHECK(ParseArgs({ "logs", "--level", "WARNING" }, none).Level == "Warn");
			CHECK(ParseArgs({ "logs", "--level", "error" }, none).Level == "Error");
			CHECK(ParseArgs({ "logs", "--level", "fatal" }, none).Level == "Critical");
			CHECK(ParseArgs({ "logs", "--level", "debug" }, none).Level == "Trace");
			// The schema's own spelling still parses, and an unknown one is passed through
			// for the editor's schema to name.
			CHECK(ParseArgs({ "logs", "--level", "Warn" }, none).Level == "Warn");
			CHECK(ParseArgs({ "logs", "--level", "chatty" }, none).Level == "chatty");
			// Without the flag there is no level, and `LevelSet` is what keeps the default
			// out of the request.
			CHECK_FALSE(ParseArgs({ "logs" }, none).LevelSet);

			// `events --type` collected positionals that were never sent, so the filter was
			// silently ignored.
			const ParseResult events = ParseArgs({ "events", "--type", "scriptError", "--type", "job" }, none);
			CHECK(events.SubcommandKind == Basaltctl::Subcommand::Events);
			CHECK(events.Params.at("Types").size() == 2);
			CHECK(events.Params.at("Types")[0].get<std::string>() == "ScriptError");
			CHECK(events.Params.at("Types")[1].get<std::string>() == "JobFinished");

			// `--level` belongs to logs and events, and is not a type filter there.
			const ParseResult both = ParseArgs({ "events", "--type", "undo", "--level", "warn" }, none);
			CHECK(both.Params.at("Types").size() == 1);
			CHECK(both.Level == "Warn");
		}

		SUBCASE("start, new and stop carry the child process's flags")
		{
			const std::vector<CommandSchema> none;

			// Section 11.5.2 puts `--project` after the subcommand even though it is a
			// global option, so both spellings are accepted.
			const ParseResult start = ParseArgs({ "start", "--project", "/tmp/x", "--headless", "--wait", "90" }, none);
			CHECK(start.SubcommandKind == Basaltctl::Subcommand::Start);
			CHECK(start.Project == "/tmp/x");
			CHECK(start.Headless);
			CHECK(start.WaitSeconds == 90);

			// Section 11.5.5 bounds the wait at 1 to 600 seconds: 0 would mean "do not
			// wait at all", which is not a readiness check.
			CHECK(ParseArgs({ "start", "--project", "/tmp/x", "--wait", "0" }, none).Exit == Basaltctl::ExitCode::Usage);
			CHECK(ParseArgs({ "start", "--project", "/tmp/x", "--wait", "601" }, none).Exit == Basaltctl::ExitCode::Usage);

			const ParseResult created = ParseArgs({ "new", "/tmp/y", "--name", "Demo" }, none);
			CHECK(created.SubcommandKind == Basaltctl::Subcommand::New);
			REQUIRE(created.Positional.size() == 1);
			CHECK(created.Positional.front() == "/tmp/y");
			CHECK(created.Name == "Demo");
			// `--new-project` without `--name` is a usage error in BasaltEditor, so it is
			// one here rather than a child that exits 2.
			CHECK(ParseArgs({ "new", "/tmp/y" }, none).Exit == Basaltctl::ExitCode::Usage);

			const ParseResult stopped = ParseArgs({ "stop", "--force", "--kill" }, none);
			CHECK(stopped.SubcommandKind == Basaltctl::Subcommand::Stop);
			CHECK(stopped.Force);
			CHECK(stopped.Kill);
			CHECK_FALSE(stopped.Positional.size() == 1);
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
		// that is never answered must not cost two minutes -- but it is not tiny: the
		// editor answers on its next frame, and a frame on a loaded machine can take
		// longer than 3 s to arrive.
		bool ran = false;
		const auto RunCtl = [&](const std::vector<std::string>& arguments, int& status)
		{
			std::vector<std::string> withDeadline = arguments;
			withDeadline.insert(withDeadline.begin(), { "--timeout", "20000" });

			RunWhileTicking(fixture,
				[&]
				{
					status = -1;
					ran = RunChildProcess(BS_ENGINECTL_EXECUTABLE, withDeadline, output, status);
				});
		};

		SUBCASE("a successful call leaves 0")
		{
			int status = -1;
			RunCtl({ "--project", project, "status" }, status);
			REQUIRE_MESSAGE(ran, "basaltctl ran");
			if (status != 0) ReportOutput(status);
			CHECK(status == 0);
		}

		SUBCASE("screenshot writes a PNG where it says")
		{
			const std::filesystem::path out = environment.GetTempDirectory() / "ctl-shot.png";
			std::filesystem::remove(out);

			int status = -1;
			RunCtl(
				{ "--project", project, "screenshot", "--camera", "Editor", "--size", "96x64", "--out", Basalt::FileSystem::ToUtf8(out) },
				status);
			REQUIRE_MESSAGE(ran, "basaltctl ran");
			if (status != 0) ReportOutput(status);
			CHECK_MESSAGE(status == 0, "the shot was taken");

			std::ifstream file(out, std::ios::binary);
			REQUIRE_MESSAGE(file.is_open(), "the PNG is where --out pointed");
			std::uint8_t header[24] = {};
			file.read(reinterpret_cast<char*>(header), sizeof(header));
			CHECK(header[0] == 0x89);
			CHECK(header[1] == 'P');
			CHECK(header[2] == 'N');
			CHECK(header[3] == 'G');
			CHECK(((static_cast<uint32_t>(header[16]) << 24) | (static_cast<uint32_t>(header[17]) << 16) |
					  (static_cast<uint32_t>(header[18]) << 8) | header[19]) == 96u);
			CHECK(((static_cast<uint32_t>(header[20]) << 24) | (static_cast<uint32_t>(header[21]) << 16) |
					  (static_cast<uint32_t>(header[22]) << 8) | header[23]) == 64u);

			// A size the command would refuse never reaches the editor.
			int badSize = -1;
			RunCtl({ "--project", project, "screenshot", "--size", "4x4" }, badSize);
			REQUIRE_MESSAGE(ran, "basaltctl ran");
			if (badSize != 2) ReportOutput(badSize);
			CHECK(badSize == 2);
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

	TEST_CASE("Enginectl: endpoint discovery and start")
	{
		// 11-AgentControl.md section 11.5.1's discovery order and section 11.5.5's
		// spawn algorithm, both against the stub editor of Tests/Editor/Enginectl/
		// StubEditor.cpp. Neither needs a device, a project or a scene: discovery is a
		// question about files, and start is a question about a child process.
		using Basaltctl::EndpointInfo;
		using Basaltctl::ParseResult;

		const Basalt::Testing::TestEnvironment environment;
		const std::filesystem::path temp = environment.GetTempDirectory();

		// The stub's behaviour is chosen by an environment variable, because `start`
		// spawns it with BasaltEditor's command line and nothing else.
		const auto SetStubMode = [](const char* mode)
		{
#if defined(_WIN32)
			::_putenv_s("BS_STUB_EDITOR_MODE", mode == nullptr ? "" : mode);
#else
			if (mode == nullptr)
				::unsetenv("BS_STUB_EDITOR_MODE");
			else
				::setenv("BS_STUB_EDITOR_MODE", mode, 1);
#endif
		};

		// A project directory of this test's own, with `.basalt` in it when the case
		// needs one: `start` writes the editor's log beside the project it starts.
		const auto MakeProject = [&temp](const std::string& name)
		{
			const std::filesystem::path project = temp / name;
			std::filesystem::create_directories(project / ".basalt");
			return project;
		};

		const auto WriteEndpoint = [](const std::filesystem::path& project, const EndpointInfo& info)
		{
			const nlohmann::json document{
				{ "Port",            info.Port            },
                { "Token",           info.Token           },
                { "Pid",             info.Pid             },
                { "ProtocolVersion", info.ProtocolVersion }
			};
			std::ofstream stream(project / ".basalt" / "rpc.json", std::ios::binary | std::ios::trunc);
			stream << document.dump() << "\n";
		};

		SUBCASE("discovery follows the documented order")
		{
			std::string reason;

			// Nothing there at all is not an error, it is the answer: no project is open.
			const std::filesystem::path empty = MakeProject("DiscoveryEmpty");
			CHECK_FALSE(Basaltctl::DiscoverEndpoint(empty, reason).has_value());
			CHECK(reason.find("no project is open") != std::string::npos);

			// A file that names a process which is gone is stale, and a client must not
			// treat it as reachable: that is a crashed editor, not a live one.
			EndpointInfo stale;
			stale.Port = 4321;
			stale.Token = "token";
			stale.Pid = std::numeric_limits<std::int32_t>::max();
			stale.ProtocolVersion = Basaltctl::RpcClient::ProtocolVersion;
			const std::filesystem::path crashed = MakeProject("DiscoveryCrashed");
			WriteEndpoint(crashed, stale);
			CHECK_FALSE(Basaltctl::DiscoverEndpoint(crashed, reason).has_value());
			CHECK(reason.find("not running") != std::string::npos);

			// A file that speaks another protocol is refused for the same reason.
			EndpointInfo foreign = stale;
			foreign.Pid = CurrentProcessId();
			foreign.ProtocolVersion = Basaltctl::RpcClient::ProtocolVersion + 1;
			const std::filesystem::path wrongProtocol = MakeProject("DiscoveryForeign");
			WriteEndpoint(wrongProtocol, foreign);
			CHECK_FALSE(Basaltctl::DiscoverEndpoint(wrongProtocol, reason).has_value());
			CHECK(reason.find("protocol") != std::string::npos);

			// And one that is all three is the endpoint.
			EndpointInfo live = foreign;
			live.ProtocolVersion = Basaltctl::RpcClient::ProtocolVersion;
			const std::filesystem::path running = MakeProject("DiscoveryLive");
			WriteEndpoint(running, live);
			const std::optional<EndpointInfo> found = Basaltctl::DiscoverEndpoint(running, reason);
			REQUIRE_MESSAGE(found.has_value(), "the live endpoint was found");
			CHECK(found->Port == 4321);
			CHECK(found->Pid == CurrentProcessId());
			CHECK(reason.empty());
		}

		SUBCASE("the first request starts an editor when there is none")
		{
			// Section 11.5.6: a `basaltctl mcp` started before an editor works once an editor
			// exists, and with a project it starts one itself. The stub is the editor here,
			// and it answers `engine.listCommands`, which is what the tools are made from.
			const std::filesystem::path project = MakeProject("McpStarts");
			Basaltctl::McpSession session;
			session.Project = Basalt::FileSystem::ToUtf8(project);
			session.EditorPath = BS_STUB_EDITOR_EXECUTABLE;
			session.WaitSeconds = 20.0;

			std::string reason;
			CHECK_FALSE(Basaltctl::DiscoverEndpoint(project, reason).has_value());

			const std::string answer = Basaltctl::HandleLine(session, R"({"jsonrpc":"2.0","id":1,"method":"tools/list","params":{}})");
			INFO("the session said: " << session.AttachError);
			CHECK(session.Attached);
			REQUIRE_MESSAGE(answer.find("engine_engine_ping") != std::string::npos, "the stub's one command became a tool");

			// The editor it started writes its own info file, which is what the next client
			// finds; stopping it leaves nothing reachable behind.
			const Basaltctl::StopOutcome stopped =
				Basaltctl::StopEditor(session.Client.GetEndpoint(), project, /*force=*/true, /*kill=*/true, 2.0);
			CHECK(stopped.Stopped);
		}

		SUBCASE("start spawns the editor and returns what it answers")
		{
			SetStubMode(nullptr);
			const std::filesystem::path project = MakeProject("StartReady");

			Basaltctl::StartRequest request;
			request.EditorPath = BS_STUB_EDITOR_EXECUTABLE;
			request.Project = Basalt::FileSystem::ToUtf8(project);
			request.ProjectDirectory = project;
			request.WaitSeconds = 20.0;

			const Basaltctl::StartOutcome outcome = Basaltctl::StartEditor(request);
			INFO("start said: " << outcome.Reason << "\n" << outcome.LogTail);
			CHECK(outcome.Exit == Basaltctl::ExitCode::Success);
			CHECK(outcome.HasInfo);
			CHECK(outcome.Info.value("Stub", false) == true);
			CHECK(outcome.Endpoint.Port > 0);
			CHECK(outcome.Endpoint.Pid > 0);

			// Section 11.5.5 step 5's last move: the temporary info file is gone once the
			// editor is reachable, so nothing is left pointing at a port nobody owns.
			// Step 2's half of `start`, though: the same call again answers from the
			// project's own file and spawns nothing.
			WriteEndpoint(project, outcome.Endpoint);
			const Basaltctl::StartOutcome again = Basaltctl::StartEditor(request);
			CHECK_FALSE(again.Spawned);
			CHECK(again.HasInfo);
			CHECK(again.Exit == Basaltctl::ExitCode::Success);

			// `stop` is the same endpoint's other half: quit, then wait for the process.
			const Basaltctl::StopOutcome stopped = Basaltctl::StopEditor(outcome.Endpoint, project, /*force=*/false, /*kill=*/false);
			INFO("stop said: " << stopped.Reason);
			CHECK(stopped.QuitSent);
			CHECK(stopped.Stopped);
			CHECK(stopped.Exit == Basaltctl::ExitCode::Success);
		}

		SUBCASE("start reports a child that died before it was ready")
		{
			SetStubMode("exit:7");
			const std::filesystem::path project = MakeProject("StartDied");

			Basaltctl::StartRequest request;
			request.EditorPath = BS_STUB_EDITOR_EXECUTABLE;
			request.Project = Basalt::FileSystem::ToUtf8(project);
			request.ProjectDirectory = project;
			request.WaitSeconds = 10.0;

			const Basaltctl::StartOutcome outcome = Basaltctl::StartEditor(request);
			CHECK(outcome.Exit == Basaltctl::ExitCode::NoEditor);
			CHECK(outcome.ChildDied);
			CHECK(outcome.ChildExitCode == 7);
			// Section 11.5.5 step 5: the child's own words are what a shell user gets,
			// because an exit code alone says nothing about why.
			CHECK(outcome.LogTail.find("leaving with 7") != std::string::npos);
			SetStubMode(nullptr);
		}

		SUBCASE("start gives up on an editor that never becomes ready")
		{
			SetStubMode("never-ready");
			const std::filesystem::path project = MakeProject("StartSilent");

			Basaltctl::StartRequest request;
			request.EditorPath = BS_STUB_EDITOR_EXECUTABLE;
			request.Project = Basalt::FileSystem::ToUtf8(project);
			request.ProjectDirectory = project;
			request.WaitSeconds = 1.0;

			const Basaltctl::StartOutcome outcome = Basaltctl::StartEditor(request);
			CHECK(outcome.Exit == Basaltctl::ExitCode::NoEditor);
			CHECK_FALSE(outcome.HasInfo);
			CHECK(outcome.Reason.find("did not become ready") != std::string::npos);
			SetStubMode(nullptr);
		}

		SUBCASE("an editor that cannot be started or found is exit 3")
		{
			Basaltctl::StartRequest request;
			request.ProjectDirectory = MakeProject("StartMissing");
			request.WaitSeconds = 1.0;

			request.EditorPath = "/no/such/BasaltEditor";
			const Basaltctl::StartOutcome missing = Basaltctl::StartEditor(request);
			CHECK(missing.Exit == Basaltctl::ExitCode::NoEditor);
			CHECK(missing.Reason.find("no editor") != std::string::npos);

			// A directory is not an executable: the spawn itself fails, which is a
			// different failure from the file not existing and the same exit code.
			request.EditorPath = Basalt::FileSystem::ToUtf8(request.ProjectDirectory);
			const Basaltctl::StartOutcome notExecutable = Basaltctl::StartEditor(request);
			CHECK(notExecutable.Exit == Basaltctl::ExitCode::NoEditor);
			CHECK_FALSE(notExecutable.Spawned);
		}

		SUBCASE("stop kills what will not quit")
		{
			SetStubMode("ignore-quit");
			const std::filesystem::path project = MakeProject("StopHung");

			Basaltctl::StartRequest request;
			request.EditorPath = BS_STUB_EDITOR_EXECUTABLE;
			request.Project = Basalt::FileSystem::ToUtf8(project);
			request.ProjectDirectory = project;
			request.WaitSeconds = 20.0;

			const Basaltctl::StartOutcome started = Basaltctl::StartEditor(request);
			REQUIRE_MESSAGE(started.HasInfo, "the stub editor became ready");
			WriteEndpoint(project, started.Endpoint);

			// Section 11.5.2: without `--kill` a hung editor is reported, not terminated.
			const Basaltctl::StopOutcome polite = Basaltctl::StopEditor(started.Endpoint, project, /*force=*/true, /*kill=*/false, 1.0);
			CHECK(polite.QuitSent);
			CHECK_FALSE(polite.Stopped);
			CHECK(polite.Exit == Basaltctl::ExitCode::NoEditor);

			// With `--kill` it is terminated, and the info file that would still look
			// reachable is removed: a killed editor cannot remove its own.
			const Basaltctl::StopOutcome forceful = Basaltctl::StopEditor(started.Endpoint, project, /*force=*/true, /*kill=*/true, 1.0);
			INFO("kill said: " << forceful.Reason);
			CHECK(forceful.Killed);
			CHECK(forceful.Stopped);
			CHECK(forceful.Exit == Basaltctl::ExitCode::Success);
			CHECK_FALSE(std::filesystem::exists(project / ".basalt" / "rpc.json"));
			SetStubMode(nullptr);
		}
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
		const auto OnEditorThread = [&fixture](const std::function<void()>& work) { RunWhileTicking(fixture, work); };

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
				CHECK(std::all_of(name.begin(), name.end(),
					[](const unsigned char character) { return std::isalnum(character) != 0 || character == '_'; }));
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

		fixture.Stop();
	}

	// 13-Testing.md "Enginectl: mcp protocol revisions", and 11-AgentControl.md
	// section 11.10's first and third bullets. It was a SUBCASE of the tools-list case
	// until the coverage audit found the name it is required under does not exist: a
	// doctest SUBCASE is not a test case, so `--list-test-cases` never reported it and
	// the row of 13.3.3 had nothing behind it.
	TEST_CASE("Enginectl: mcp protocol revisions")
	{
		using Basalt::Testing::HeadlessEditorFixture;

		HeadlessEditorFixture fixture;
		fixture.Start();
		REQUIRE_MESSAGE(fixture.IsRunning(), "the headless editor is running");
		fixture.Tick(2);

		Basaltctl::McpSession session;
		session.Project = Basalt::FileSystem::ToUtf8(fixture.GetProjectDirectory());
		const auto OnEditorThread = [&fixture](const std::function<void()>& work) { RunWhileTicking(fixture, work); };

		const auto RoundTrip = [&](const std::string& line)
		{
			std::string answer;
			OnEditorThread([&] { answer = Basaltctl::HandleLine(session, line); });
			return nlohmann::json::parse(answer, nullptr, false);
		};

		// The modern era's hello, and the first request, which is what attaches.
		const nlohmann::json discover = RoundTrip(R"({"jsonrpc":"2.0","id":1,"method":"server/discover"})");
		INFO("attach error: " << session.AttachError);
		REQUIRE_MESSAGE(session.Attached, "the session attached to the running editor");
		REQUIRE_MESSAGE(At(At(discover, "result"), "protocolVersion") == Basaltctl::ModernRevision, discover.dump());
		CHECK(At(At(At(discover, "result"), "serverInfo"), "name") == "basaltctl");
		CHECK(At(At(At(At(discover, "result"), "capabilities"), "tools"), "listChanged") == false);

		// Section 11.5.6: the two legacy handshake revisions are answered with what was
		// asked for. Each one is its own session, because `initialize` selects legacy
		// semantics for the rest of the process and the second would not be a fresh
		// handshake.
		for (const char* revision : { Basaltctl::LegacyRevision, Basaltctl::OldestRevision })
		{
			Basaltctl::McpSession legacy;
			legacy.Project = session.Project;
			const std::string line =
				std::string("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"") + revision +
				"\"}}";
			std::string answer;
			OnEditorThread([&] { answer = Basaltctl::HandleLine(legacy, line); });
			const nlohmann::json reply = nlohmann::json::parse(answer, nullptr, false);
			INFO("initialize request: " << line);
			REQUIRE_MESSAGE(reply.is_object(), "the initialize answer is JSON");
			CHECK_MESSAGE(At(At(reply, "result"), "protocolVersion") == revision,
				std::string("a legacy handshake does not negotiate ").append(revision));
			// The acknowledgement is a notification, so nothing is answered.
			CHECK_MESSAGE(Basaltctl::HandleLine(legacy, R"({"jsonrpc":"2.0","method":"notifications/initialized"})").empty(),
				"notifications/initialized is not answered");
			// And the session then serves the tools, which is what the handshake is for.
			std::string listing;
			OnEditorThread([&] { listing = Basaltctl::HandleLine(legacy, R"({"jsonrpc":"2.0","id":3,"method":"tools/list"})"); });
			CHECK_MESSAGE(!nlohmann::json::parse(listing, nullptr, false).contains("error"),
				std::string("a legacy session cannot list tools after negotiating ").append(revision));
		}

		// An `initialize` naming a revision nobody speaks gets the modern legacy one.
		const nlohmann::json unknown =
			RoundTrip(R"({"jsonrpc":"2.0","id":4,"method":"initialize","params":{"protocolVersion":"1999-01-01"}})");
		CHECK(At(At(unknown, "result"), "protocolVersion") == Basaltctl::LegacyRevision);

		// A modern request carrying a version this server does not speak is -32022, and
		// the error says what it does speak and what was asked for.
		const nlohmann::json refused =
			RoundTrip(R"({"jsonrpc":"2.0","id":5,"_meta":{"io.modelcontextprotocol/protocolVersion":"1999-01-01"},"method":"tools/list"})");
		CHECK(At(At(refused, "error"), "code") == Basaltctl::UnsupportedProtocolVersion);
		CHECK(At(At(At(refused, "error"), "data"), "requested") == "1999-01-01");
		CHECK(At(At(At(refused, "error"), "data"), "supported").size() == 3);

		// Each of the three supported revisions is served when a modern request names it.
		for (const char* revision : { Basaltctl::ModernRevision, Basaltctl::LegacyRevision, Basaltctl::OldestRevision })
		{
			const std::string line =
				std::string("{\"jsonrpc\":\"2.0\",\"id\":6,\"_meta\":{\"io.modelcontextprotocol/protocolVersion\":\"") + revision +
				"\"},\"method\":\"ping\"}";
			std::string answer;
			OnEditorThread([&] { answer = Basaltctl::HandleLine(session, line); });
			const nlohmann::json reply = nlohmann::json::parse(answer, nullptr, false);
			CHECK_MESSAGE(!reply.contains("error"), std::string("a modern request naming ").append(revision).append(" was refused"));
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
		const auto OnEditorThread = [&fixture](const std::function<void()>& work) { RunWhileTicking(fixture, work); };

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
			const nlohmann::json answer =
				RoundTrip(R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"engine_nope_nope"}})");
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
			// does serve whose document the editor cannot answer for is the build's
			// (-32002). The two must not look alike.
			const nlohmann::json typo =
				RoundTrip(R"({"jsonrpc":"2.0","id":6,"method":"resources/read","params":{"uri":"engine://docs/nope"}})");
			CHECK(At(At(typo, "error"), "code") == -32602);

			// Section 11.5.6: the documents are served by `engine.docs`, so all three come
			// back as the running editor answers them -- not as files beside the project.
			const struct
			{
				const char* Uri;
				const char* Heading;
			} documents[] = {
				{ "engine://docs/agent-guide",   "# Basalt agent guide"         },
				{ "engine://docs/scripting-api", "# Basalt scripting reference" },
				{ "engine://docs/commands",      "# Basalt agent commands"      },
			};

			int id = 7;
			for (const auto& document : documents)
			{
				const std::string request = std::string(R"({"jsonrpc":"2.0","id":)") + std::to_string(++id) +
					std::string(R"(,"method":"resources/read","params":{"uri":)") + '\"' + document.Uri + "\"}}";
				const nlohmann::json read = RoundTrip(request);
				const bool answered = read.contains("result");
				REQUIRE_MESSAGE(answered, document.Uri << " is served: " << read.dump());
				const nlohmann::json& contents = At(At(read, "result"), "contents");
				const bool hasParts = contents.is_array();
				const bool notEmpty = hasParts && !contents.empty();
				REQUIRE_MESSAGE(notEmpty, "the read carries a content array");
				CHECK(At(contents[0], "uri").get<std::string>() == document.Uri);
				CHECK(At(contents[0], "mimeType").get<std::string>() == "text/markdown");
				const std::string text = At(contents[0], "text").get<std::string>();
				CHECK_MESSAGE(text.size() > 2048, document.Uri << " is not a stub");
				CHECK_MESSAGE(text.find(document.Heading) != std::string::npos, document.Uri << " is the document it claims to be");
			}
		}

		fixture.Stop();
	}
}
