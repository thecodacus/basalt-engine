// The MCP stdio server of 11-AgentControl.md section 11.5.6: newline-delimited
// JSON-RPC 2.0 on stdin and stdout, one MCP tool per registered RPC command.
//
// The protocol handling is a pure function of one request line and a session, so
// it is testable without a subprocess and without a client: 13-Testing.md tests
// the tool list against a registry and a call end to end against a headless
// editor, and both can do that by handing lines to `HandleLine`.
//
// Like the rest of basaltctl it links nothing but nlohmann/json and cpp-httplib.

#pragma once

#include "Cli.h"
#include "RpcClient.h"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace Basaltctl
{
	// Section 11.5.6's revisions. The modern one is stateless; the other two are
	// legacy handshakes that select session semantics for the life of the process.
	inline constexpr const char* ModernRevision = "2026-07-28";
	inline constexpr const char* LegacyRevision = "2025-11-25";
	inline constexpr const char* OldestRevision = "2025-06-18";

	// Section 11.5.6's `_meta` key that carries a version on a modern request.
	inline constexpr const char* MetaProtocolVersion = "io.modelcontextprotocol/protocolVersion";

	// Error -32022 of section 11.5.6.
	inline constexpr int UnsupportedProtocolVersion = -32022;

	// What one `basaltctl mcp` process keeps: the editor it is attached to, the
	// schemas that became the tools, and which era it is speaking.
	struct McpSession
	{
		RpcClient Client;
		std::vector<CommandSchema> Commands;
		// True once a legacy `initialize` has been answered.
		bool Legacy = false;
		std::string Negotiated;
		// Whether the registry and the editor connection have been established yet.
		bool Connected = false;
		// The project the tools act on, and the window mode: both come from the
		// command line, and the first request is what connects them.
		std::string Project;
		bool Windowed = false;
		// Section 11.5.6's "starts one with the start algorithm" (§11.5.5): which
		// editor to start when no editor is reachable, and how long to wait. Both come
		// from the command line; the headless default follows `--windowed`.
		std::string EditorPath;
		double WaitSeconds = 60.0;

		bool Attached = false;
		std::string AttachError;
	};

	// One line in, one line out. An empty result means the request was a
	// notification and nothing is answered.
	[[nodiscard]] std::string HandleLine(McpSession& session, const std::string& line);

	// Section 11.5.6's tool names: `engine_<namespace>_<verb>`, using only
	// `[A-Za-z0-9_]`. `entity.createMany` becomes `engine_entity_createMany`.
	[[nodiscard]] std::string ToolName(const std::string& method);

	// The tool description: the command's own, plus the final line naming its flags.
	[[nodiscard]] std::string ToolDescription(const CommandSchema& schema);

	// The `inputSchema` of a tool: the command's params schema, with `NoWait` added
	// to a job command.
	[[nodiscard]] nlohmann::json ToolInputSchema(const CommandSchema& schema);

	// Section 11.5.6's tool result: `structuredContent` and the compact JSON as text,
	// plus any images the command produced.
	[[nodiscard]] nlohmann::json ToolResult(const nlohmann::json& result, const std::vector<nlohmann::json>& images = {});

	// A JSON-RPC error envelope, and a tool result that carries an error.
	[[nodiscard]] nlohmann::json ErrorReply(
		const long long id, const int code, const std::string& message, const nlohmann::json& data = nlohmann::json{});
	[[nodiscard]] nlohmann::json ToolError(const std::string& text);
	[[nodiscard]] nlohmann::json ResultReply(const long long id, const nlohmann::json& result);

	// Section 11.5.6's three resources, all `text/markdown`.
	[[nodiscard]] std::vector<std::string> ResourceUris();
} // namespace Basaltctl
