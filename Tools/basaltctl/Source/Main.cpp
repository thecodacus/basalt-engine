// basaltctl: the agent interface's command line, 11-AgentControl.md section 11.5.
//
// This file is `main` and nothing else. What argv becomes is Tools/basaltctl/
// Source/Cli.cpp, and what is sent over the wire is Tools/basaltctl/Source/
// RpcClient.cpp; both are testable on their own and 13-Testing.md tests them
// that way. What is here is the wiring: read the parsed request, make the call,
// print the result or the error, and leave with the exit code of section 11.5.4.
//
// It links nothing but basaltctl_core, nlohmann/json and cpp-httplib, and never
// Basalt (02-RepoAndBuild.md section 2.2.6).

#include "Cli.h"
#include "EditorProcess.h"
#include "Mcp.h"
#include "RpcClient.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace
{
	// Section 11.5.2: `version` answers with the CLI's own version and the protocol
	// it speaks, and needs no editor.
	constexpr const char* CliVersion = "1.0.0";

	void Print(const nlohmann::json& value, const bool pretty)
	{
		std::cout << (pretty ? value.dump(2) : value.dump()) << "\n";
	}

	// A duration to three decimal places, which is how section 13.4.4's line prints one.
	std::string FormatSeconds(const double seconds)
	{
		char buffer[32] = {};
		std::snprintf(buffer, sizeof(buffer), "%.3f", seconds);
		return buffer;
	}

	// Section 13.4.4's line for one test result, spelled the way the editor spells it
	// for `--run-tests`, so the two outputs of one run are the same lines.
	std::string FormatTestLine(const nlohmann::json& result)
	{
		const std::string status = result.value("Status", std::string{ "Passed" });
		const std::string name = result.value("Name", std::string{});
		const std::string frames = std::to_string(result.value("Frames", 0));
		if (status == "Passed")
		{
			return "PASS " + name + " (" + frames + " frames, " + FormatSeconds(result.value("DurationSeconds", 0.0)) + " s)";
		}
		if (status == "Error")
		{
			return "ERROR " + name + ": " + result.value("Message", std::string{ "the test file is not valid" });
		}
		return "FAIL " + name + ": " + result.value("Message", std::string{ "the test failed" }) + " (" + frames + " frames)";
	}

	// Section 11.5.4: on an error the error object goes to stderr, so a pipeline
	// reading stdout never sees a failure as data.
	void PrintError(const nlohmann::json& error)
	{
		if (error.is_null()) return;
		std::cerr << error.dump() << "\n";
	}

	// Section 11.5.1: where the endpoint comes from. An explicit `--endpoint` wins;
	// otherwise the project's `.basalt/rpc.json` says.
	Basaltctl::CallOutcome Connect(const Basaltctl::ParseResult& parsed, Basaltctl::RpcClient& client, std::string& reason)
	{
		if (!parsed.Endpoint.empty())
		{
			Basaltctl::EndpointInfo info;
			if (!Basaltctl::ReadEndpointFile(std::filesystem::path(parsed.Endpoint), info, reason))
			{
				Basaltctl::CallOutcome outcome;
				outcome.NoEditor = true;
				outcome.TransportError = reason;
				return outcome;
			}
			if (!parsed.Token.empty()) info.Token = parsed.Token;
			client.SetEndpoint(info);
			return client.Ping();
		}

		std::filesystem::path project = parsed.Project.empty() ? std::filesystem::path{} : std::filesystem::path(parsed.Project);
		if (project.empty())
		{
			// Without `--project` there is nothing to discover from: basaltctl does
			// not guess a project, because starting one is `start`'s job.
			Basaltctl::CallOutcome outcome;
			outcome.NoEditor = true;
			outcome.TransportError = "no editor endpoint: pass --project or --endpoint";
			return outcome;
		}

		std::optional<Basaltctl::EndpointInfo> endpoint = Basaltctl::DiscoverEndpoint(project, reason);
		if (!endpoint.has_value())
		{
			Basaltctl::CallOutcome outcome;
			outcome.NoEditor = true;
			outcome.TransportError = reason;
			return outcome;
		}
		if (!parsed.Token.empty()) endpoint->Token = parsed.Token;
		client.SetEndpoint(*endpoint);
		return client.Ping();
	}

	// Section 11.5.2: `commands` is `engine.listCommands`, which is also where the
	// generated subcommands get the schemas that type their flags.
	std::vector<Basaltctl::CommandSchema> FetchSchemas(Basaltctl::RpcClient& client)
	{
		std::vector<Basaltctl::CommandSchema> schemas;
		const Basaltctl::CallOutcome outcome = client.Call("engine.listCommands",
			{
				{ "IncludeSchemas", true }
        });
		if (!outcome.Ok || !outcome.Result.contains("Commands") || !outcome.Result["Commands"].is_array()) return schemas;

		for (const nlohmann::json& command : outcome.Result["Commands"])
		{
			Basaltctl::CommandSchema schema;
			if (command.contains("Method") && command["Method"].is_string()) schema.Method = command["Method"].get<std::string>();
			if (command.contains("Description") && command["Description"].is_string())
			{
				schema.Description = command["Description"].get<std::string>();
			}
			if (command.contains("ParamsSchema")) schema.Params = command["ParamsSchema"];
			schemas.push_back(std::move(schema));
		}
		return schemas;
	}

	// Section 11.5.2: `logs` and `events` print one line per record, or NDJSON with
	// `--json`. The follow loop is the only stateful part of the CLI.
	int RunPoll(const Basaltctl::ParseResult& parsed, Basaltctl::RpcClient& client, const std::string& method)
	{
		nlohmann::json params = parsed.Params;
		// `log.poll`'s level parameter is `MinLevel`, and the default of both
		// commands is "everything", so the flag only appears when it was given.
		if (method == "log.poll" && parsed.LevelSet) params["MinLevel"] = parsed.Level;

		std::int64_t after = 0;
		for (;;)
		{
			params["After"] = after;
			const Basaltctl::CallOutcome outcome = client.Call(method, params);
			if (!outcome.Ok)
			{
				PrintError(outcome.Error);
				return static_cast<int>(Basaltctl::ExitCode::RpcError);
			}

			const nlohmann::json& records = outcome.Result.contains("Records") ? outcome.Result["Records"] : nlohmann::json::array();
			for (const nlohmann::json& record : records)
			{
				if (parsed.Json)
				{
					std::cout << record.dump() << "\n";
					continue;
				}
				// "[<seq>] <LEVEL> <Tag>: <message> (<file>:<line>)".
				std::cout << "[" << (record.contains("Seq") ? record["Seq"].get<std::int64_t>() : 0) << "] "
						  << (record.contains("Level") ? record["Level"].get<std::string>() : "?") << " "
						  << (record.contains("Tag") ? record["Tag"].get<std::string>() : "") << ": "
						  << (record.contains("Message") ? record["Message"].get<std::string>() : "");
				if (record.contains("File") && !record["File"].is_null())
				{
					std::cout << " (" << record["File"].get<std::string>() << ":" << record["Line"].get<int>() << ")";
				}
				std::cout << "\n";
			}

			if (outcome.Result.contains("Next") && outcome.Result["Next"].is_number_integer())
			{
				after = outcome.Result["Next"].get<std::int64_t>();
			}
			if (!parsed.Follow) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(250));
		}
		return 0;
	}
	// Section 11.5.2's table, in the shape a shell user reads. It is written here
	// rather than fetched: `help` works with no editor running, which is exactly when
	// somebody reaches for it.
	void PrintUsage()
	{
		std::fputs("basaltctl -- drive the Basalt editor from a shell\n"
				   "\n"
				   "usage: basaltctl [global options] <subcommand> [arguments]\n"
				   "\n"
				   "global options (before the subcommand):\n"
				   "  --project <dir>      the project whose editor to talk to\n"
				   "  --endpoint <file>    a connection-info file instead of discovery\n"
				   "  --token <token>      override the endpoint file's token\n"
				   "  --editor <path>      which BasaltEditor to start\n"
				   "  --timeout <ms>       the client's deadline, 1000..3600000\n"
				   "  --pretty             indent the JSON on stdout\n"
				   "  --quiet              print nothing but errors\n"
				   "\n"
				   "subcommands:\n"
				   "  version                                 this CLI's version and protocol\n"
				   "  status                                  the running editor's engine.info\n"
				   "  start --project <p> [--headless] [--wait <s>]\n"
				   "                                      start an editor and wait for it\n"
				   "  new <dir> --name <N> [--headless] [--wait <s>]\n"
				   "                                      create a project and open it\n"
				   "  stop [--force] [--kill]                 ask the editor to quit\n"
				   "  call <method> [<json> | @file.json]     one raw request\n"
				   "  <namespace> <verb> [--Param value ...]  a registered command\n"
				   "  test [<filter>] [--test-report <p>] [--stop-on-failure] [--coverage]\n"
				   "                                      the project's script tests, and whether they passed\n"
				   "  screenshot [--camera <C>] [--size WxH] [--out <f>] [--debug-view <V>]\n"
				   "                                      a PNG of the viewport, and where it went\n"
				   "  logs [--follow] [--level <L>] [--tag <T>]... [--json]\n"
				   "  events [--follow] [--type <T>]...\n"
				   "  commands [<namespace>] [--schemas]      the registered commands\n"
				   "  mcp [--project <p>] [--windowed]        a Model Context Protocol server\n"
				   "  export [--out <dir>] [--config <C>] [--smoke-frames <n>]\n"
				   "                                      the whole export pipeline and the run of the\n"
				   "                                      packaged game it ends with\n"
				   "\n"
				   "not implemented yet: batch.\n"
				   "\n"
				   "exit codes: 0 success, 1 the editor refused, 2 usage, 3 no editor, 4 timeout.\n",
			stdout);
	}

} // namespace

// Section 11.5.6: newline-delimited JSON-RPC on stdin, answers on stdout, nothing
// else on either. Diagnostics go to stderr, because a client parses stdout.
int RunMcp(const Basaltctl::ParseResult& parsed)
{
	Basaltctl::McpSession session;
	session.Project = parsed.Project;
	session.Windowed = parsed.Windowed;
	session.EditorPath = parsed.Editor;
	session.WaitSeconds = static_cast<double>(parsed.WaitSeconds);
	session.Client.SetTimeoutMs(parsed.TimeoutMs);

	// The first request attaches, and a `basaltctl mcp` started before an editor
	// starts one: section 11.5.6 attaches, and with nothing to attach to it runs
	// section 11.5.5's algorithm on the project it was given.
	std::string line;
	while (std::getline(std::cin, line))
	{
		if (line.empty()) continue;
		const std::string answer = Basaltctl::HandleLine(session, line);
		if (answer.empty()) continue;
		std::cout << answer << "\n";
		std::cout.flush();
	}
	return 0;
}

int main(int argc, char** argv)
{
	std::vector<char*> arguments(argv, argv + argc);
	std::vector<Basaltctl::CommandSchema> schemas;
	Basaltctl::RpcClient client;
	client.SetTimeoutMs(120000);

	// The generated subcommands need the schemas, and those are only known once an
	// editor answers, so the command line is parsed twice: once to find out whether
	// an editor is needed at all, and again with the registry in hand.
	Basaltctl::ParseResult parsed = Basaltctl::ParseCommandLine(arguments, schemas);
	if (!parsed.Error.empty())
	{
		if (!parsed.Help.empty()) std::cout << parsed.Help << "\n";
		std::cerr << parsed.Error << "\n";
		return static_cast<int>(Basaltctl::ExitCode::Usage);
	}
	// The deadline is this process's, not only the ones that start an editor. Left
	// here it would reach StartRequest and the MCP session and nothing else, so
	// `--timeout` would do nothing for the commands a shell reaches for most.
	client.SetTimeoutMs(parsed.TimeoutMs);
	(void)parsed.NeedsRegistry;

	// A command with no editor is a usage problem only for `version`; everything
	// else connects first, and a generated command needs the registry to be typed.
	// `mcp` connects for itself: its first request is what attaches, and a session
	// started before an editor must not exit before one appears. `start` and `new`
	// do not connect at all: finding an editor that is not there is their job.
	const bool startsEditor = parsed.SubcommandKind == Basaltctl::Subcommand::Start || parsed.SubcommandKind == Basaltctl::Subcommand::New;
	const bool needsEditor = parsed.SubcommandKind != Basaltctl::Subcommand::Version &&
		parsed.SubcommandKind != Basaltctl::Subcommand::Mcp && parsed.SubcommandKind != Basaltctl::Subcommand::Help && !startsEditor;
	if (needsEditor)
	{
		std::string reason;
		const Basaltctl::CallOutcome hello = Connect(parsed, client, reason);
		if (!hello.Ok)
		{
			// Whichever of the three there is: `reason` says which endpoint was
			// rejected, the error object what the editor answered, and the transport
			// string what happened on the way.
			if (!reason.empty()) std::cerr << reason << "\n";
			if (!hello.Error.is_null()) std::cerr << hello.Error.dump() << "\n";
			if (!hello.TransportError.empty()) std::cerr << hello.TransportError << "\n";
			return static_cast<int>(hello.NoEditor ? Basaltctl::ExitCode::NoEditor : Basaltctl::ExitCode::RpcError);
		}

		// Re-parse with the real schemas now that the flags can be typed.
		schemas = FetchSchemas(client);
		parsed = Basaltctl::ParseCommandLine(arguments, schemas);
		if (!parsed.Error.empty())
		{
			if (!parsed.Help.empty()) std::cout << parsed.Help << "\n";
			std::cerr << parsed.Error << "\n";
			return static_cast<int>(Basaltctl::ExitCode::Usage);
		}
		client.SetTimeoutMs(parsed.TimeoutMs);
	}

	switch (parsed.SubcommandKind)
	{
		case Basaltctl::Subcommand::Version:
			Print(
				{
					{ "Version",         CliVersion                            },
                    { "ProtocolVersion", Basaltctl::RpcClient::ProtocolVersion }
            },
				parsed.Pretty);
			return 0;

		case Basaltctl::Subcommand::Help:
			PrintUsage();
			return 0;

		case Basaltctl::Subcommand::Status:
		{
			// `status` answers with `engine.info`, and exit 3 when nothing is there --
			// which is what the connection above already decided.
			const Basaltctl::CallOutcome outcome = client.Call("engine.info");
			if (!outcome.Ok)
			{
				PrintError(outcome.Error.is_null() ? nlohmann::json{ { "code", -32002 }, { "message", outcome.TransportError } } : outcome.Error);
				return static_cast<int>(Basaltctl::ExitCode::RpcError);
			}
			Print(outcome.Result, parsed.Pretty);
			return 0;
		}

		case Basaltctl::Subcommand::Call:
		{
			const Basaltctl::CallOutcome outcome = client.Call(parsed.Method, parsed.Params);
			if (!outcome.Ok)
			{
				PrintError(outcome.Error);
				return static_cast<int>(
					Basaltctl::ExitCodeFor(true, outcome.Error.is_null() ? nullptr : &outcome.Error, false, outcome.NoEditor, false));
			}
			Print(outcome.Result, parsed.Pretty);
			return 0;
		}

		case Basaltctl::Subcommand::Commands:
		{
			nlohmann::json request = nlohmann::json{
				{ "IncludeSchemas", parsed.Schemas }
			};
			// An omitted namespace is every command; an empty one would be a filter that
			// matches nothing.
			if (!parsed.Namespace.empty()) request["Namespace"] = parsed.Namespace;

			const Basaltctl::CallOutcome outcome = client.Call("engine.listCommands", request);
			if (!outcome.Ok)
			{
				PrintError(outcome.Error);
				return 1;
			}
			if (parsed.Schemas)
			{
				Print(outcome.Result, true);
				return 0;
			}
			// A table rather than JSON: this is the one a person reads.
			if (outcome.Result.contains("Commands") && outcome.Result["Commands"].is_array())
			{
				for (const nlohmann::json& command : outcome.Result["Commands"])
				{
					std::cout << command.value("Method", "?") << "\t" << command.value("Description", "") << "\n";
				}
			}
			return 0;
		}

		case Basaltctl::Subcommand::Logs:
			return RunPoll(parsed, client, "log.poll");

		case Basaltctl::Subcommand::Events:
			return RunPoll(parsed, client, "events.poll");

		case Basaltctl::Subcommand::Command:
		{
			const Basaltctl::CallOutcome outcome = client.Call(parsed.Method, parsed.Params);
			if (!outcome.Ok)
			{
				PrintError(outcome.Error);
				return 1;
			}
			Print(outcome.Result, parsed.Pretty);
			return 0;
		}

		case Basaltctl::Subcommand::Mcp:
			return RunMcp(parsed);

		case Basaltctl::Subcommand::Start:
		case Basaltctl::Subcommand::New:
		{
			// Section 11.5.5 in full: resolve the editor, spawn it, wait for the info
			// file and the ping, and print `engine.info`. Everything the algorithm needs
			// to say when it fails is in the outcome, because a shell user wants the
			// child's own log rather than a bare exit code.
			Basaltctl::StartRequest request;
			request.EditorPath = parsed.Editor;
			request.Headless = parsed.Headless;
			request.WaitSeconds = parsed.WaitSeconds;
			request.ClientTimeoutMs = parsed.TimeoutMs;

			if (parsed.SubcommandKind == Basaltctl::Subcommand::New)
			{
				request.NewProject = parsed.Positional.empty() ? std::string{} : parsed.Positional.front();
				request.ProjectName = parsed.Name;
				request.ProjectDirectory = request.NewProject;
			}
			else
			{
				if (parsed.Project.empty())
				{
					std::cerr << "start needs --project\n";
					return static_cast<int>(Basaltctl::ExitCode::Usage);
				}
				request.Project = parsed.Project;
				request.ProjectDirectory = parsed.Project;
			}

			const Basaltctl::StartOutcome outcome = Basaltctl::StartEditor(request);
			if (outcome.HasInfo)
			{
				Print(outcome.Info, parsed.Pretty);
				return static_cast<int>(outcome.Exit);
			}
			if (!outcome.Reason.empty()) std::cerr << "basaltctl: " << outcome.Reason << "\n";
			if (!outcome.Error.is_null()) PrintError(outcome.Error);
			if (!outcome.LogTail.empty()) std::cerr << outcome.LogTail << "\n";
			return static_cast<int>(outcome.Exit);
		}

		case Basaltctl::Subcommand::Stop:
		{
			// The connection above already found the editor and pinged it, so what is
			// left is section 11.5.2's quit, wait and --kill.
			const Basaltctl::StopOutcome outcome = Basaltctl::StopEditor(client.GetEndpoint(), parsed.Project, parsed.Force, parsed.Kill);
			if (outcome.Stopped)
			{
				Print(
					{
						{ "Stopped", true }
                },
					parsed.Pretty);
				return static_cast<int>(outcome.Exit);
			}
			if (!outcome.Reason.empty()) std::cerr << "basaltctl: " << outcome.Reason << "\n";
			if (!outcome.Error.is_null()) PrintError(outcome.Error);
			return static_cast<int>(outcome.Exit);
		}

		case Basaltctl::Subcommand::Screenshot:
		{
			// Section 11.5.2: `viewport.screenshot`, and `--out` is where the picture
			// ends up. The editor writes it, so an absolute `--out` is simply the path
			// the command is asked for; without one the editor picks its own name under
			// `.basalt/screenshots` and the answer says which.
			nlohmann::json params = parsed.Params;
			if (!parsed.Out.empty())
			{
				std::filesystem::path out(parsed.Out);
				if (!out.is_absolute())
				{
					out = std::filesystem::current_path() / out;
				}
				params["Path"] = Basaltctl::ToPathString(out);
			}

			const Basaltctl::CallOutcome outcome = client.Call("viewport.screenshot", params);
			if (!outcome.Ok)
			{
				PrintError(outcome.Error);
				return 1;
			}
			if (parsed.Json)
			{
				Print(outcome.Result, parsed.Pretty);
				return 0;
			}

			const std::string path = outcome.Result.contains("PngPath") ? outcome.Result["PngPath"].get<std::string>() : std::string();
			if (path.empty())
			{
				std::cerr << "basaltctl: the editor answered without a picture\n";
				return 1;
			}
			std::cout << path << "\n";
			return 0;
		}

		case Basaltctl::Subcommand::Test:
		{
			// Section 11.5.2's `basaltctl test [<filter>]`: `test.run`, then the job's
			// answer read once, and section 13.4.4's lines printed from it. The job is
			// polled rather than awaited in one `job.wait` call because a batch runs for
			// minutes and a client that blocks in one request shows nothing while it does
			// -- `export` polls for the same reason.
			nlohmann::json params = nlohmann::json::object();
			if (!parsed.TestFilter.empty()) params["Filter"] = parsed.TestFilter;
			if (parsed.StopOnFailure) params["StopOnFailure"] = true;
			if (parsed.Coverage) params["Coverage"] = true;
			if (!parsed.TestReport.empty()) params["JUnitPath"] = parsed.TestReport;

			const Basaltctl::CallOutcome submitted = client.Call("test.run", params);
			if (!submitted.Ok)
			{
				PrintError(submitted.Error);
				return 1;
			}
			if (!submitted.Result.contains("JobID"))
			{
				std::cerr << "basaltctl: the editor answered without a job\n";
				return 1;
			}
			const std::string jobId = submitted.Result["JobID"].get<std::string>();

			nlohmann::json status;
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(parsed.WaitSeconds);
			for (;;)
			{
				nlohmann::json query = nlohmann::json::object();
				query["JobID"] = jobId;
				const Basaltctl::CallOutcome polled = client.Call("job.status", query);
				if (!polled.Ok)
				{
					PrintError(polled.Error);
					return 1;
				}
				status = polled.Result;
				const std::string state = status.value("State", std::string{ "Running" });
				if (state != "Running" && state != "Queued") break;
				if (std::chrono::steady_clock::now() >= deadline)
				{
					std::cerr << "basaltctl: the test run did not finish within " << parsed.WaitSeconds << " seconds\n";
					return 1;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(500));
			}

			if (status.value("State", std::string{}) != "Succeeded")
			{
				// The run itself could not happen -- no test matched, or a file could not
				// be read. Section 11.4.19: that is a failed job, not a failed test.
				PrintError(status.value("Error", nlohmann::json{}));
				return 1;
			}

			const nlohmann::json& result = status["Result"];
			for (const nlohmann::json& test : result.value("Results", nlohmann::json::array()))
			{
				std::cout << FormatTestLine(test) << "\n";
			}
			const int passed = result.value("Passed", 0);
			const int total = passed + result.value("Failed", 0) + result.value("Errored", 0);
			std::cout << passed << " of " << total << " test(s) passed\n";

			// Section 13.6.1's gate, printed the way `--coverage` prints it.
			bool gatePassed = true;
			if (parsed.Coverage && result.contains("Coverage") && !result["Coverage"].is_null())
			{
				const std::size_t missing = result["Coverage"].value("Uncovered", nlohmann::json::array()).size();
				if (missing != 0)
				{
					gatePassed = false;
					std::cout << "Script API coverage gate FAILED: " << missing << " of " << result["Coverage"].value("Total", 0)
							  << " entries never called\n";
				}
			}

			// Section 11.5.4: the exit code says whether the run passed, which is what
			// makes `basaltctl test` usable as a CI gate.
			return passed == total && gatePassed ? 0 : 1;
		}

		case Basaltctl::Subcommand::Export:
		{
			// Section 11.5.2's `basaltctl export`: `export.build`, then the job's phases
			// printed as they change. Like `test` it polls rather than awaiting one
			// `job.wait`, because an export runs for as long as its cook and its smoke
			// test take and a client blocked in one request shows nothing.
			nlohmann::json params = parsed.Params;

			const Basaltctl::CallOutcome submitted = client.Call("export.build", params);
			if (!submitted.Ok)
			{
				PrintError(submitted.Error);
				return 1;
			}
			if (!submitted.Result.contains("JobID"))
			{
				std::cerr << "basaltctl: the editor answered without a job\n";
				return 1;
			}
			const std::string jobId = submitted.Result["JobID"].get<std::string>();

			nlohmann::json status;
			std::string printedPhase;
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(parsed.WaitSeconds * 10);
			for (;;)
			{
				nlohmann::json query = nlohmann::json::object();
				query["JobID"] = jobId;
				const Basaltctl::CallOutcome polled = client.Call("job.status", query);
				if (!polled.Ok)
				{
					PrintError(polled.Error);
					return 1;
				}
				status = polled.Result;
				const std::string phase = status.value("Phase", std::string{});
				if (!phase.empty() && phase != printedPhase)
				{
					printedPhase = phase;
					std::cout << "[export] " << phase << "\n";
				}
				const std::string state = status.value("State", std::string{ "Running" });
				if (state != "Running" && state != "Queued") break;
				if (std::chrono::steady_clock::now() >= deadline)
				{
					std::cerr << "basaltctl: the export did not finish within " << parsed.WaitSeconds * 10 << " seconds\n";
					return 1;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(500));
			}

			if (status.value("State", std::string{}) != "Succeeded")
			{
				const nlohmann::json error = status.value("Error", nlohmann::json{});
				std::cout << "[export] FAILED: " << error.value("message", std::string{ "the export failed" }) << "\n";
				// Section 10.1.4.3: up to 50 lines of the run's log after the failure.
				if (error.contains("data") && error["data"].contains("ExportResult") && error["data"]["ExportResult"].contains("SmokeTest"))
				{
					int lines = 0;
					for (const nlohmann::json& line : error["data"]["ExportResult"]["SmokeTest"].value("LogTail", nlohmann::json::array()))
					{
						if (lines++ >= 50) break;
						std::cout << line << "\n";
					}
				}
				return 1;
			}

			const nlohmann::json& result = status["Result"];
			for (const nlohmann::json& warning : result.value("Warnings", nlohmann::json::array()))
			{
				std::cout << "[export] warning: " << warning.value("Message", std::string{}) << "\n";
			}
			std::cout << "[export] Package ... " << result.value("PackagePath", std::string{}) << "\n";
			const nlohmann::json& smoke = result["SmokeTest"];
			if (smoke.value("Ran", false))
			{
				std::cout << "[export] Smoke test ... " << (smoke.value("Passed", false) ? "passed" : "failed") << " ("
						  << smoke.value("Frames", 0) << " frames)\n";
			}
			else
			{
				std::cout << "[export] Smoke test ... skipped\n";
			}
			return 0;
		}

		default:
			// A batch needs a client-side file runner of its own, which does not exist
			// yet. It is not faked here; the parser already accepted it.
			std::cerr << "basaltctl: not implemented yet\n";
			return 2;
	}
}
