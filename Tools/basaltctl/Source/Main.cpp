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
#include "Mcp.h"
#include "RpcClient.h"

#include <chrono>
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
} // namespace

// Section 11.5.6: newline-delimited JSON-RPC on stdin, answers on stdout, nothing
// else on either. Diagnostics go to stderr, because a client parses stdout.
int RunMcp(const Basaltctl::ParseResult& parsed)
{
	Basaltctl::McpSession session;
	session.Project = parsed.Project;
	session.Windowed = parsed.Windowed;
	session.Client.SetTimeoutMs(parsed.TimeoutMs);

	// The first request attaches, so a `basaltctl mcp` started before an editor
	// still works once one appears. Section 11.5.5's start algorithm is not
	// implemented, so with no editor to find the tools answer that there is none.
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
	(void)parsed.NeedsRegistry;

	// A command with no editor is a usage problem only for `version`; everything
	// else connects first, and a generated command needs the registry to be typed.
	// `mcp` connects for itself: its first request is what attaches, and a session
	// started before an editor must not exit before one appears.
	if (parsed.SubcommandKind != Basaltctl::Subcommand::Version && parsed.SubcommandKind != Basaltctl::Subcommand::Mcp)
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

		default:
			// `start`, `new`, `stop`, `screenshot`, `test` and `export` need machinery
			// of their own: a child process or a viewport capture. They are not faked
			// here; the parser already accepted them.
			std::cerr << "basaltctl: not implemented yet\n";
			return 2;
	}
}
