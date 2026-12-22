// The command line of section 11.5 of 11-AgentControl.md: what `basaltctl`
// turns argv into, before anything is sent to an editor.
//
// This file is the part of the CLI that does not touch a socket, a process or a
// project, and that is deliberate. Section 13.6 tests "argument parsing maps to
// requests" with no server at all, so the parser is a pure function of argv and
// the command schemas, and everything with a side effect lives beside it.
//
// It links nothing but nlohmann/json, like the rest of basaltctl
// (02-RepoAndBuild.md section 2.2.6).

#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Basaltctl
{
	// Section 11.5.4's exit codes. They are the CLI's whole contract with a shell
	// script, so they are named here rather than sprinkled through main.
	enum class ExitCode : int
	{
		Success = 0,
		RpcError = 1,
		Usage = 2,
		NoEditor = 3,
		Timeout = 4
	};

	// One command's params schema, as `engine.listCommands --schemas` answers it.
	// The parser types flags by these, which is why it needs them before it can
	// read `--Components`.
	struct CommandSchema
	{
		std::string Method;
		nlohmann::json Params = nlohmann::json::object();
		// Section 11.3.6's flags and result schema. The parser does not need them;
		// the MCP server of 11.5.6 turns both into the tool it exposes.
		std::uint32_t Flags = 0;
		nlohmann::json Result;
		std::string Description;
	};

	// Section 11.5.2's subcommands, plus the generated `<namespace> <verb>` one.
	enum class Subcommand
	{
		Version,
		// `help` and `--help`: the subcommands themselves, which is the one thing
		// that needs neither an editor nor a registry.
		Help,
		Status,
		Call,
		Commands,
		Logs,
		Events,
		Batch,
		Start,
		New,
		Stop,
		Screenshot,
		Test,
		Export,
		Mcp,
		// `<namespace> <verb>` -- the generated form of every registered command.
		Command
	};

	struct ParseResult
	{
		// Which subcommand this is. Not `Subcommand`: a member with the same name as
		// the enum type changes the meaning of that name inside the struct, which
		// GCC rejects and clang accepts, so the build would only fail on one
		// compiler.
		Subcommand SubcommandKind = Subcommand::Version;
		// For `call` and for the generated form: the method to send.
		std::string Method;
		// Its params. An empty object is `{}`, which is what a command with no
		// parameters is called with.
		nlohmann::json Params = nlohmann::json::object();
		// Everything else: a file name, a flag with no target, a log level.
		std::vector<std::string> Positional;
		std::string Level = "Info";
		// Whether `--level` was given at all: `log.poll`'s default is everything, and
		// sending its own default would be a parameter the caller never asked for.
		bool LevelSet = false;
		bool Follow = false;
		bool Pretty = false;
		bool Json = false;
		bool Atomic = false;
		bool Force = false;
		bool Kill = false;
		bool Headless = false;
		bool Windowed = false;
		bool Schemas = false;
		int WaitSeconds = 60;
		std::string Project;
		std::string Name;
		std::string Out;
		std::string Camera;
		// `screenshot --size WxH`, empty when the caller wrote none: the command's own
		// default is then used rather than a copy of it sent as a parameter.
		std::string Size;
		std::string DebugView;
		// `commands [<namespace>]`.
		std::string Namespace;
		// `test [<filter>] [--test-report <path>] [--stop-on-failure] [--coverage]`,
		// section 11.5.2. An empty filter is section 11.4.19's `*`.
		std::string TestFilter;
		std::string TestReport;
		bool StopOnFailure = false;
		bool Coverage = false;
		// `export [--out <dir>] [--config Dist|Release] [--smoke-frames <n>]`, section
		// 11.5.2. `ExportOut` is the `--out` of that row and not of `screenshot`, which
		// keeps its own; empty is the editor's own default output directory. `Config` is
		// empty when the caller wrote none, and `SmokeFrames` negative for the same
		// reason, so the command's defaults are not sent as parameters.
		std::string ExportOut;
		std::string ExportConfig;
		int SmokeFrames = -1;
		std::string Endpoint;
		std::string Token;
		std::string Editor;
		int TimeoutMs = 120000;
		// The command line named a generated `<namespace> <verb>` and no registry was
		// available to type it, so the caller must connect, fetch the schemas and
		// parse again. Not an error: it is what a first pass always looks like.
		bool NeedsRegistry = false;
		// `--help` after the verb: the parameter table, and nothing to send.
		bool HelpRequested = false;
		// Set when parsing failed: what to print, and the exit code to leave with.
		// Section 11.5.3: an unknown flag or a missing required parameter prints
		// the parameter table and exits 2.
		std::string Help;
		std::string Error;
		ExitCode Exit = ExitCode::Success;
	};

	// Turns argv into a request. `schemas` types the flags of a generated command
	// and is what `--help` after the verb prints; an empty list makes every
	// untyped flag a string, which is what `call` does anyway.
	//
	// The result is always filled in; `Error` says whether it is usable.
	ParseResult ParseCommandLine(const std::vector<char*>& arguments, const std::vector<CommandSchema>& schemas);

	// Section 11.5.3's value parsing on its own, so a flag's type is decided by the
	// schema the same way whether it came from a command line or from a test.
	// Returns false and a message when the value does not fit the schema.
	bool ParseValue(const nlohmann::json& schema, const std::string& text, nlohmann::json& out, std::string& outError);

	// The parameter table `--help` prints, and the usage line of a command that was
	// called without what it needs.
	std::string ParameterTable(const CommandSchema& schema);

	// Section 11.5.4's exit codes as a function, so the mapping is testable
	// without a process: `rpcError` is a JSON-RPC error object, `failed` is a
	// test, an export or a batch request that failed, and the rest say why nothing
	// could be sent.
	ExitCode ExitCodeFor(bool parsed, const nlohmann::json* rpcError, bool failed, bool noEditor, bool timedOut);
} // namespace Basaltctl
