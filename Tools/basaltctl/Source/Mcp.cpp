// 11-AgentControl.md section 11.5.6, Tools/basaltctl/Source/Mcp.h.

#include "Mcp.h"

#include "EditorProcess.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace Basaltctl
{
	namespace
	{
		std::string LowerFirst(const std::string& text)
		{
			std::string result = text;
			if (!result.empty()) result[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(result[0])));
			return result;
		}

		// Section 11.5.6: names use only [A-Za-z0-9_], so a camelCase verb keeps its
		// case and everything else becomes an underscore.
		std::string Sanitise(const std::string& text)
		{
			std::string result;
			result.reserve(text.size());
			for (const char character : text)
			{
				const bool allowed = std::isalnum(static_cast<unsigned char>(character)) != 0 || character == '_';
				result += allowed ? character : '_';
			}
			return result;
		}

		// Section 11.5.6's flags line: "Flags: mutating, undoable." A command with no
		// flags says nothing, because "Flags: none." would be a line every tool has
		// and no tool needs.
		std::string FlagsLine(const CommandSchema& schema)
		{
			const struct
			{
				std::uint32_t Flag;
				const char* Name;
			} names[] = {
				{ 1u << 0, "Mutating"             },
                { 1u << 1, "Undoable"             },
                { 1u << 2, "RequiresProject"      },
                { 1u << 3, "EditOnly"             },
				{ 1u << 4, "RequiresPlay"         },
                { 1u << 5, "FrameSpanning"        },
                { 1u << 6, "ReturnsJob"           },
                { 1u << 7, "AllowedInAtomicBatch" }
			};

			const std::uint32_t flags = schema.Flags;
			if (flags == 0) return {};

			std::string line = "Flags:";
			for (const auto& entry : names)
			{
				if ((flags & entry.Flag) == 0) continue;
				line += std::string(" ") + LowerFirst(entry.Name) + ",";
			}
			if (!line.empty() && line.back() == ',') line.pop_back();
			return line + ".";
		}

		nlohmann::json TextContent(const std::string& text)
		{
			return nlohmann::json{
				{ "type", "text" },
                { "text", text   }
			};
		}

		// Section 11.5.6's error text: "<Name> (<code>): <message>" then the data.
		nlohmann::json FromRpcError(const nlohmann::json& error)
		{
			std::string text;
			if (error.contains("data") && error["data"].is_object() && error["data"].contains("Name") && error["data"]["Name"].is_string())
			{
				text = error["data"]["Name"].get<std::string>();
			}
			if (error.contains("code") && error["code"].is_number_integer())
				text += " (" + std::to_string(error["code"].get<int>()) + "): ";
			else
				text += ": ";
			if (error.contains("message") && error["message"].is_string()) text += error["message"].get<std::string>();

			if (error.contains("data") && !error["data"].is_null()) text += "\n" + error["data"].dump();
			return ToolError(text);
		}

		// `engine.listCommands` answers with the flag names, because that is what a
		// person reading the table wants; the bitmask is this build's business.
		std::uint32_t FlagsFromNames(const nlohmann::json& command)
		{
			const struct
			{
				const char* Name;
				std::uint32_t Flag;
			} knownFlags[] = {
				{ "Mutating",             1u << 0 },
                { "Undoable",             1u << 1 },
                { "RequiresProject",      1u << 2 },
                { "EditOnly",             1u << 3 },
				{ "RequiresPlay",         1u << 4 },
                { "FrameSpanning",        1u << 5 },
                { "ReturnsJob",           1u << 6 },
                { "AllowedInAtomicBatch", 1u << 7 }
			};

			std::uint32_t flags = 0;
			if (!command.contains("Flags") || !command["Flags"].is_array()) return flags;
			for (const nlohmann::json& entry : command["Flags"])
			{
				if (!entry.is_string()) continue;
				const std::string text = entry.get<std::string>();
				for (const auto& known : knownFlags)
				{
					if (text == known.Name) flags |= known.Flag;
				}
			}
			return flags;
		}

		// The three documents of section 11.5.6, each served by `engine.docs` of
		// section 11.4.1. The URI's document name is the name that command takes.
		nlohmann::json DocumentNameFor(const std::string& uri)
		{
			if (uri == "engine://docs/agent-guide") return nlohmann::json("AgentGuide");
			if (uri == "engine://docs/scripting-api") return nlohmann::json("ScriptingAPI");
			if (uri == "engine://docs/commands") return nlohmann::json("AgentCommands");
			return nlohmann::json{};
		}

		nlohmann::json Identity()
		{
			return nlohmann::json{
				{ "name",    "basaltctl" },
                { "version", "1.0.0"     }
			};
		}

		nlohmann::json Capabilities()
		{
			return nlohmann::json{
				{ "tools",     { { "listChanged", false } } },
                { "resources", { { "listChanged", false } } }
			};
		}

		nlohmann::json SupportedVersions()
		{
			return nlohmann::json::array({ ModernRevision, LegacyRevision, OldestRevision });
		}

		// Section 11.5.6's editor session: attach on the first request, and start an
		// editor with section 11.5.5's algorithm when there is none to attach to. The
		// caller's project decides where to look and what to start.
		void Attach(McpSession& session)
		{
			if (session.Attached) return;

			std::string reason;
			std::optional<EndpointInfo> endpoint =
				DiscoverEndpoint(session.Project.empty() ? std::filesystem::path{} : std::filesystem::path(session.Project), reason);

			if (!endpoint.has_value())
			{
				// Section 11.5.5 step 1 needs a project, so a session with none has
				// nothing to start and says why it could not attach.
				if (session.Project.empty())
				{
					session.AttachError = reason;
					return;
				}

				StartRequest request;
				request.EditorPath = session.EditorPath;
				request.Project = session.Project;
				request.ProjectDirectory = session.Project;
				request.Headless = !session.Windowed;
				request.WaitSeconds = session.WaitSeconds;

				const StartOutcome started = StartEditor(request);
				if (!started.HasInfo && started.Endpoint.Port == 0)
				{
					session.AttachError = started.Reason.empty() ? reason : started.Reason;
					return;
				}
				endpoint = started.Endpoint;
			}

			session.Client.SetEndpoint(*endpoint);
			const CallOutcome ping = session.Client.Ping();
			if (!ping.Ok)
			{
				session.AttachError = ping.TransportError.empty() ? "the editor did not answer" : ping.TransportError;
				return;
			}

			// The registry becomes the tools, so it is read once, here.
			const CallOutcome listing = session.Client.Call("engine.listCommands",
				{
					{ "IncludeSchemas", true }
            });
			if (!listing.Ok || !listing.Result.contains("Commands") || !listing.Result["Commands"].is_array())
			{
				session.AttachError = "engine.listCommands did not answer";
				return;
			}

			session.Commands.clear();
			for (const nlohmann::json& command : listing.Result["Commands"])
			{
				CommandSchema schema;
				if (command.contains("Method") && command["Method"].is_string()) schema.Method = command["Method"].get<std::string>();
				if (command.contains("Description") && command["Description"].is_string())
				{
					schema.Description = command["Description"].get<std::string>();
				}
				schema.Flags = FlagsFromNames(command);
				if (command.contains("ParamsSchema")) schema.Params = command["ParamsSchema"];
				if (command.contains("ResultSchema")) schema.Result = command["ResultSchema"];
				session.Commands.push_back(std::move(schema));
			}

			session.Attached = true;
			session.Connected = true;
		}
	} // namespace

	std::string ToolName(const std::string& method)
	{
		const std::size_t dot = method.find('.');
		if (dot == std::string::npos) return "engine_" + Sanitise(method);
		return "engine_" + Sanitise(method.substr(0, dot)) + "_" + Sanitise(method.substr(dot + 1));
	}

	std::string ToolDescription(const CommandSchema& schema)
	{
		std::string description = schema.Description;
		const std::string flags = FlagsLine(schema);
		if (flags.empty()) return description;
		if (!description.empty()) description += "\n";
		return description + flags;
	}

	nlohmann::json ToolInputSchema(const CommandSchema& schema)
	{
		nlohmann::json inputSchema = schema.Params.is_null() ? nlohmann::json::object() : schema.Params;
		if (!inputSchema.is_object()) return nlohmann::json::object();

		// Section 11.5.6: a job command takes `NoWait`, which the RPC layer does not
		// have -- waiting is the client's rule (11.4.21), so it is a tool-level flag.
		if ((schema.Flags & (1u << 6)) != 0 && inputSchema.contains("properties") && inputSchema["properties"].is_object())
		{
			inputSchema["properties"]["NoWait"] = nlohmann::json{
				{ "type", "boolean" }
			};
		}
		return inputSchema;
	}

	nlohmann::json ErrorReply(const long long id, const int code, const std::string& message, const nlohmann::json& data)
	{
		nlohmann::json error = nlohmann::json{
			{ "code",    code    },
            { "message", message }
		};
		if (!data.is_null()) error["data"] = data;
		return nlohmann::json{
			{ "jsonrpc", "2.0"            },
            { "id",      id               },
            { "error",   std::move(error) }
		};
	}

	nlohmann::json ToolResult(const nlohmann::json& result, const std::vector<nlohmann::json>& images)
	{
		nlohmann::json structured = result;
		nlohmann::json content = nlohmann::json::array({ TextContent(result.is_null() ? std::string("null") : result.dump()) });
		for (const nlohmann::json& image : images)
			content.push_back(image);

		nlohmann::json answer = nlohmann::json{
			{ "content", std::move(content) }
		};
		if (!structured.is_null()) answer["structuredContent"] = std::move(structured);
		return answer;
	}

	nlohmann::json ToolError(const std::string& text)
	{
		return nlohmann::json{
			{ "content", nlohmann::json::array({ TextContent(text) }) },
            { "isError", true                                         }
		};
	}

	nlohmann::json ResultReply(const long long id, const nlohmann::json& result)
	{
		return nlohmann::json{
			{ "jsonrpc", "2.0"  },
            { "id",      id     },
            { "result",  result }
		};
	}

	std::vector<std::string> ResourceUris()
	{
		return { "engine://docs/agent-guide", "engine://docs/scripting-api", "engine://docs/commands" };
	}

	std::string HandleLine(McpSession& session, const std::string& line)
	{
		const nlohmann::json request = nlohmann::json::parse(line, nullptr, false);
		if (request.is_discarded() || !request.is_object())
		{
			return ErrorReply(0, -32700, "parse error").dump();
		}

		const long long id = request.contains("id") && request["id"].is_number_integer() ? request["id"].get<long long>() : 0;
		const std::string method =
			request.contains("method") && request["method"].is_string() ? request["method"].get<std::string>() : std::string{};
		const nlohmann::json params =
			request.contains("params") && request["params"].is_object() ? request["params"] : nlohmann::json::object();
		const bool isNotification = !request.contains("id") || request["id"].is_null();

		// Section 11.5.6's modern era: a request that carries its version in `_meta`
		// is served statelessly, and a version this server does not speak is -32022.
		if (request.contains("_meta") && request["_meta"].is_object() && request["_meta"].contains(MetaProtocolVersion))
		{
			const std::string requested = request["_meta"][MetaProtocolVersion].get<std::string>();
			const bool supported = requested == ModernRevision || requested == LegacyRevision || requested == OldestRevision;
			if (!supported)
			{
				return ErrorReply(id, UnsupportedProtocolVersion, "Unsupported protocol version",
					{
						{ "supported", SupportedVersions() },
                        { "requested", requested           }
                })
					.dump();
			}
			session.Legacy = false;
		}

		// Section 11.5.6's legacy handshake.
		if (method == "initialize")
		{
			const std::string requested = params.contains("protocolVersion") && params["protocolVersion"].is_string()
				? params["protocolVersion"].get<std::string>()
				: std::string{};
			session.Legacy = true;
			session.Negotiated = requested == LegacyRevision || requested == OldestRevision ? requested : LegacyRevision;
			if (isNotification) return {};
			return ResultReply(id,
				{
					{ "protocolVersion", session.Negotiated },
                    { "capabilities",    Capabilities()     },
                    { "serverInfo",      Identity()         }
            })
				.dump();
		}
		// The legacy client's acknowledgement is a notification and is not answered.
		if (method == "notifications/initialized") return {};

		if (method == "ping") return ResultReply(id, nlohmann::json::object()).dump();

		// Everything below needs an editor. Section 11.5.6: the first request attaches,
		// and `server/discover` is usually that first request, so it attaches too.
		if (!session.Attached && !method.empty()) Attach(session);

		// `server/discover` is the modern era's hello, answered with or without `_meta`:
		// a client that has not read the versioning page still gets a proper answer
		// rather than "method not found".
		if (method == "server/discover")
		{
			return ResultReply(id,
				{
					{ "protocolVersion", ModernRevision },
                    { "capabilities",    Capabilities() },
                    { "serverInfo",      Identity()     }
            })
				.dump();
		}

		if (method == "tools/list")
		{
			nlohmann::json tools = nlohmann::json::array();
			for (const CommandSchema& schema : session.Commands)
			{
				nlohmann::json tool = nlohmann::json{
					{ "name",        ToolName(schema.Method) },
                    { "description", ToolDescription(schema) },
					{ "inputSchema", ToolInputSchema(schema) }
				};
				if (!schema.Result.is_null()) tool["outputSchema"] = schema.Result;
				tools.push_back(std::move(tool));
			}
			return ResultReply(id,
				{
					{ "tools", std::move(tools) }
            })
				.dump();
		}

		if (method == "tools/call")
		{
			const std::string tool =
				params.contains("name") && params["name"].is_string() ? params["name"].get<std::string>() : std::string{};
			const auto found = std::find_if(session.Commands.begin(), session.Commands.end(),
				[&tool](const CommandSchema& schema) { return ToolName(schema.Method) == tool; });
			if (found == session.Commands.end())
			{
				// Section 11.5.6: an unknown tool is a JSON-RPC error, not a tool
				// result, because there is no tool to report an error from.
				return ErrorReply(id, -32602, "unknown tool '" + tool + "'").dump();
			}

			if (!session.Attached)
			{
				return ResultReply(id, ToolError("editor not running; it will be restarted on the next call")).dump();
			}

			nlohmann::json arguments = params.contains("arguments") ? params["arguments"] : nlohmann::json::object();
			if (!arguments.is_object()) return ErrorReply(id, -32602, "arguments must be an object").dump();

			const bool noWait = arguments.contains("NoWait") && arguments["NoWait"].is_boolean() && arguments["NoWait"].get<bool>();
			arguments.erase("NoWait");

			CallOutcome outcome = session.Client.Call(found->Method, arguments);
			if (!outcome.Ok) return ResultReply(id, FromRpcError(outcome.Error)).dump();

			// Section 11.5.6: a job command waits, and the waited result is the job's
			// `Result`. `NoWait` is the tool-level flag that says not to.
			if (!noWait && (found->Flags & (1u << 6)) != 0 && outcome.Result.contains("JobID") && outcome.Result["JobID"].is_string())
			{
				const CallOutcome waited = session.Client.Call("job.wait",
					{
						{ "JobID",     outcome.Result["JobID"] },
                        { "TimeoutMs", 600000                  }
                });
				if (!waited.Ok) return ResultReply(id, FromRpcError(waited.Error)).dump();

				if (waited.Result.contains("State") && waited.Result["State"].is_string() &&
					waited.Result["State"].get<std::string>() == "Failed")
				{
					const nlohmann::json failure = waited.Result.contains("Error") ? waited.Result["Error"] : nlohmann::json::object();
					return ResultReply(id, FromRpcError(failure)).dump();
				}
				if (waited.Result.contains("Result") && !waited.Result["Result"].is_null()) outcome.Result = waited.Result["Result"];
			}

			// Section 11.5.6: the screenshot tools answer with an image, and the base
			//64 field is dropped from the structured content -- a client that reads the
			// structure does not want a megabyte of text in it.
			std::vector<nlohmann::json> images;
			if (tool == "engine_viewport_screenshot" && outcome.Result.contains("PngBase64") && outcome.Result["PngBase64"].is_string())
			{
				images.push_back(nlohmann::json{
					{ "type",     "image"                     },
                    { "data",     outcome.Result["PngBase64"] },
                    { "mimeType", "image/png"                 }
                });
				nlohmann::json structured = outcome.Result;
				structured.erase("PngBase64");
				return ResultReply(id, ToolResult(structured, images)).dump();
			}

			return ResultReply(id, ToolResult(outcome.Result)).dump();
		}

		if (method == "resources/list")
		{
			nlohmann::json resources = nlohmann::json::array();
			for (const std::string& uri : ResourceUris())
			{
				resources.push_back(nlohmann::json{
					{ "uri",      uri             },
                    { "name",     uri             },
                    { "mimeType", "text/markdown" }
                });
			}
			return ResultReply(id,
				{
					{ "resources", std::move(resources) }
            })
				.dump();
		}

		if (method == "resources/read")
		{
			const std::string uri = params.contains("uri") && params["uri"].is_string() ? params["uri"].get<std::string>() : std::string{};

			// A URI this server does not serve is the client's mistake; a URI it does
			// serve whose document has not been generated is the build's, and saying
			// "unknown resource" would send the client looking for a typo.
			const std::vector<std::string> served = ResourceUris();
			const bool known = std::find(served.begin(), served.end(), uri) != served.end();
			if (!known) return ErrorReply(id, -32602, "unknown resource '" + uri + "'").dump();

			// Section 11.5.6: the resources are served by `engine.docs`, so what a client
			// reads is what the editor that is running would answer for itself.
			if (!session.Attached)
			{
				return ErrorReply(id, -32002, "editor not running; the documents are served by it").dump();
			}

			const nlohmann::json document = DocumentNameFor(uri);
			const CallOutcome outcome = session.Client.Call("engine.docs",
				{
					{ "Name", document }
            });
			if (!outcome.Ok) return ErrorReply(id, -32002, FromRpcError(outcome.Error).get<std::string>()).dump();
			if (!outcome.Result.contains("Markdown") || !outcome.Result["Markdown"].is_string())
				return ErrorReply(id, -32002, "engine.docs answered no markdown for '" + uri + "'").dump();

			// One content part, per MCP: the document's text and its mime type. The part is
			// built as an object rather than from a braced pair, which nlohmann reads as a
			// two-element array.
			nlohmann::json part = nlohmann::json::object();
			part["uri"] = uri;
			part["mimeType"] = "text/markdown";
			part["text"] = outcome.Result["Markdown"].get<std::string>();

			return ResultReply(id,
				{
					{ "contents", nlohmann::json::array({ part }) }
            })
				.dump();
		}

		if (isNotification) return {};
		return ErrorReply(id, -32601, "method not found: " + method).dump();
	}
} // namespace Basaltctl
