// Section 11.5 of 11-AgentControl.md, Tools/basaltctl/Source/Cli.h.

#include "Cli.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace Basaltctl
{
	namespace
	{
		// Section 11.5.1's global options, which every subcommand takes before its
		// own arguments. `--pretty` and `--quiet` are output; the rest are how a
		// call finds an editor.
		bool IsGlobalOption(const std::string& argument)
		{
			static const std::vector<std::string> Options = { "--project", "--endpoint", "--token", "--editor", "--timeout", "--pretty",
				"--quiet" };
			return std::find(Options.begin(), Options.end(), argument) != Options.end();
		}

		std::string Lower(const std::string& text)
		{
			std::string lowered = text;
			std::transform(lowered.begin(), lowered.end(), lowered.begin(),
				[](const unsigned char character) { return static_cast<char>(std::tolower(character)); });
			return lowered;
		}

		// A parameter whose schema is an enum of identifiers: the CLI has to turn what a
		// person typed into one of them, because the server validates the value against the
		// schema and nothing else. `--level warn` is what every example in the repository
		// says and it used to be refused with "must be one of the listed values"; so was
		// `--type scriptError`, which is the spelling the events themselves use.
		//
		// Matching is case-insensitive on the whole identifier, and `Aliases` covers the
		// handful of everyday spellings that are not. The list mirrors the schema in
		// Docs/AgentCommands.md; a value it does not know is passed through untouched, and
		// the editor's own error names the accepted ones.
		nlohmann::json CanonicalEnum(const std::vector<std::string>& values,
			const std::vector<std::pair<std::string, std::string>>& aliases, const std::string& typed)
		{
			const std::string lowered = Lower(typed);
			for (const auto& [spelling, canonical] : aliases)
			{
				if (Lower(spelling) == lowered)
				{
					return nlohmann::json(canonical);
				}
			}
			for (const std::string& value : values)
			{
				if (Lower(value) == lowered)
				{
					return nlohmann::json(value);
				}
			}
			return nlohmann::json(typed);
		}

		// `log.poll`'s MinLevel (Docs/AgentCommands.md) and the everyday words for it.
		nlohmann::json CanonicalLogLevel(const std::string& typed)
		{
			static const std::vector<std::string> Levels = { "Trace", "Info", "Warn", "Error", "Critical" };
			static const std::vector<std::pair<std::string, std::string>> Aliases = {
				{ "warning",  "Warn"     },
				{ "warnings", "Warn"     },
				{ "err",      "Error"    },
				{ "error",    "Error"    },
				{ "fatal",    "Critical" },
				{ "debug",    "Trace"    },
				{ "verbose",  "Trace"    },
				{ "all",      "Trace"    },
			};
			return CanonicalEnum(Levels, Aliases, typed);
		}

		// `events.poll`'s Types.
		nlohmann::json CanonicalEventType(const std::string& typed)
		{
			static const std::vector<std::string> Types = {
				"ScriptError",
				"PlayStateChanged",
				"SceneChanged",
				"ProjectChanged",
				"AssetImported",
				"AssetFailed",
				"AssetRemoved",
				"JobFinished",
				"TestFinished",
				"UndoStackChanged",
			};
			static const std::vector<std::pair<std::string, std::string>> Aliases = {
				{ "script",  "ScriptError"      },
				{ "play",    "PlayStateChanged" },
				{ "scene",   "SceneChanged"     },
				{ "project", "ProjectChanged"   },
				{ "import",  "AssetImported"    },
				{ "asset",   "AssetImported"    },
				{ "job",     "JobFinished"      },
				{ "test",    "TestFinished"     },
				{ "undo",    "UndoStackChanged" },
			};
			return CanonicalEnum(Types, Aliases, typed);
		}

		// Section 11.5.3: the verb may be written as in the method or in kebab-case.
		std::string ToCamel(const std::string& text)
		{
			std::string result;
			bool upper = false;
			for (const char character : text)
			{
				if (character == '-' || character == '_')
				{
					upper = true;
					continue;
				}
				result += upper ? static_cast<char>(std::toupper(static_cast<unsigned char>(character))) : character;
				upper = false;
			}
			return result;
		}

		// `--Fields.Translation` sets a nested value: the flag name is the path and
		// the value is written at the end of it.
		void SetNested(nlohmann::json& target, const std::string& path, const nlohmann::json& value)
		{
			std::vector<std::string> segments;
			std::size_t cursor = 0;
			while (cursor < path.size())
			{
				const std::size_t dot = path.find('.', cursor);
				segments.push_back(path.substr(cursor, dot == std::string::npos ? std::string::npos : dot - cursor));
				cursor = dot == std::string::npos ? path.size() : dot + 1;
			}

			nlohmann::json* node = &target;
			for (std::size_t index = 0; index + 1 < segments.size(); ++index)
			{
				if (!node->contains(segments[index]) || !(*node)[segments[index]].is_object())
				{
					(*node)[segments[index]] = nlohmann::json::object();
				}
				node = &(*node)[segments[index]];
			}
			(*node)[segments.back()] = value;
		}

		// What a schema says its value is. Absent means a string, the section's
		// default for a property the command does not describe.
		std::string SchemaType(const nlohmann::json& schema)
		{
			if (schema.contains("oneOf")) return "ref";
			if (schema.contains("type") && schema["type"].is_string()) return schema["type"].get<std::string>();
			return "string";
		}

		// The schema of one property, or null when the command does not declare it.
		const nlohmann::json* PropertySchema(const CommandSchema& schema, const std::string& name)
		{
			const auto properties = schema.Params.find("properties");
			if (properties == schema.Params.end() || !properties->is_object()) return nullptr;
			const auto property = properties->find(name);
			if (property == properties->end()) return nullptr;
			return &*property;
		}

		// The schema at a dotted path: each segment descends into `properties`, and
		// a path the command does not describe has no schema.
		const nlohmann::json* PropertyPath(const CommandSchema& schema, const std::string& path)
		{
			const nlohmann::json* node = PropertySchema(schema, path);
			if (node != nullptr) return node;

			const std::size_t dot = path.find('.');
			if (dot == std::string::npos) return nullptr;

			const nlohmann::json* parent = PropertyPath(schema, path.substr(0, dot));
			if (parent == nullptr) return nullptr;
			const nlohmann::json* properties = parent->find("properties") == parent->end() ? nullptr : &parent->at("properties");
			if (properties == nullptr || !properties->is_object()) return nullptr;
			const nlohmann::json::const_iterator child = properties->find(path.substr(dot + 1));
			return child == properties->end() ? nullptr : &*child;
		}

		// By value rather than through a static: this runs once per command per
		// invocation, and a mutable static would be state nobody can see.
		std::vector<std::string> RequiredParameters(const CommandSchema& schema)
		{
			std::vector<std::string> required;
			const auto names = schema.Params.find("required");
			if (names == schema.Params.end() || !names->is_array()) return required;

			for (const nlohmann::json& name : *names)
			{
				if (name.is_string()) required.push_back(name.get<std::string>());
			}
			return required;
		}

		const CommandSchema* FindSchema(const std::vector<CommandSchema>& schemas, const std::string& method)
		{
			const auto found =
				std::find_if(schemas.begin(), schemas.end(), [&method](const CommandSchema& schema) { return schema.Method == method; });
			return found == schemas.end() ? nullptr : &*found;
		}

		// Section 11.5.3: `@file.json` reads a value from a file, which is how a
		// component's fields get here without a shell quoting a whole object.
		bool ReadFile(const std::string& path, std::string& out, std::string& outError)
		{
			std::ifstream stream(std::filesystem::path(path.substr(1)), std::ios::binary);
			if (!stream)
			{
				outError = "cannot read " + path;
				return false;
			}
			std::ostringstream contents;
			contents << stream.rdbuf();
			out = contents.str();
			return true;
		}

		bool ParseInteger(const std::string& text, long long& out)
		{
			if (text.empty()) return false;
			std::size_t cursor = 0;
			if (text[0] == '+' || text[0] == '-') cursor = 1;
			if (cursor == text.size()) return false;
			for (std::size_t index = cursor; index < text.size(); ++index)
			{
				if (!std::isdigit(static_cast<unsigned char>(text[index]))) return false;
			}
			out = std::strtoll(text.c_str(), nullptr, 10);
			return true;
		}

		bool ParseNumber(const std::string& text, double& out)
		{
			if (text.empty()) return false;
			const char* start = text.c_str();
			char* end = nullptr;
			out = std::strtod(start, &end);
			return end != nullptr && *end == '\0' && std::isfinite(out);
		}
		// Section 11.5.2's `--camera`: the two names the command knows, or an entity.
		// A UUID is a string the schema accepts as an EntityRef; anything with a slash
		// is a path in the scene and anything else is a name, which is what an agent
		// that read the hierarchy types.
		nlohmann::json ToCameraRef(const std::string& text)
		{
			if (text == "Editor" || text == "Game") return text;
			if (text.size() == 36 && std::count(text.begin(), text.end(), '-') == 4) return text;
			if (text.find('/') != std::string::npos)
				return nlohmann::json{
					{ "Path", text }
				};
			return nlohmann::json{
				{ "Name", text }
			};
		}

		// Section 11.5.2's `--size WxH`, in the physical pixels section 11.4.12 asks
		// for. The default is the command's own, so nothing is sent for it unless the
		// caller wrote one.
		bool ParseScreenshotSize(const std::string& text, ParseResult& result)
		{
			if (text.empty()) return true;

			const std::size_t separator = text.find_first_of("xX*");
			if (separator == std::string::npos || separator == 0 || separator + 1 >= text.size())
			{
				result.Error = "--size is WIDTHxHEIGHT in physical pixels";
				result.Exit = ExitCode::Usage;
				return false;
			}

			const std::string widthText = text.substr(0, separator);
			const std::string heightText = text.substr(separator + 1);
			double width = 0.0;
			double height = 0.0;
			if (!ParseNumber(widthText, width) || !ParseNumber(heightText, height) || width < 16.0 || width > 8192.0 || height < 16.0 ||
				height > 8192.0)
			{
				result.Error = "--size is between 16x16 and 8192x8192";
				result.Exit = ExitCode::Usage;
				return false;
			}

			result.Params["Width"] = static_cast<int>(width);
			result.Params["Height"] = static_cast<int>(height);
			return true;
		}

		nlohmann::json ParseCallParams(const std::vector<std::string>& rest, std::string& outError)
		{
			// `call <method> [<json> | @file.json]`: the params are one argument of
			// JSON, or a file holding it. Nothing else is accepted, because a raw
			// call is what a shell does when the generated form is not enough.
			if (rest.size() <= 1) return nlohmann::json::object();
			const std::string& text = rest[1];
			std::string body = text;
			if (!text.empty() && text[0] == '@')
			{
				if (!ReadFile(text, body, outError)) return nlohmann::json::object();
			}
			nlohmann::json parsed = nlohmann::json::parse(body, nullptr, false);
			if (parsed.is_discarded())
			{
				outError = "'" + text + "' is not valid JSON";
				return nlohmann::json::object();
			}
			if (!parsed.is_object())
			{
				outError = "params must be an object";
				return nlohmann::json::object();
			}
			return parsed;
		}

		// `logs` and `events` take the same flags: a level, a follow, and a filter
		// that may be repeated.
		void ParseLogFlags(const std::vector<std::string>& rest, ParseResult& result)
		{
			for (std::size_t index = 0; index < rest.size(); ++index)
			{
				const std::string& word = rest[index];
				const bool hasValue = index + 1 < rest.size() && rest[index + 1].rfind("--", 0) != 0;
				if (word == "--follow")
				{
					result.Follow = true;
					continue;
				}
				if (word == "--json")
				{
					result.Json = true;
					continue;
				}
				if ((word == "--level" || word == "--type") && hasValue)
				{
					if (word == "--level")
					{
						// Stored in the schema's spelling, so the parameter sent is one
						// the editor's schema accepts whatever the caller typed.
						const nlohmann::json level = CanonicalLogLevel(rest[++index]);
						result.Level = level.is_string() ? level.get<std::string>() : rest[index];
						result.LevelSet = true;
					}
					else
					{
						// `events.poll`'s filter is a list of event types, and the flags
						// are repeatable: every `--type` adds one entry.
						if (!result.Params.contains("Types")) result.Params["Types"] = nlohmann::json::array();
						result.Params["Types"].push_back(CanonicalEventType(rest[++index]));
					}
					continue;
				}
				if (word == "--after" && hasValue)
				{
					long long parsed = 0;
					if (!ParseInteger(rest[++index], parsed))
					{
						result.Error = "--after needs a sequence number";
						result.Exit = ExitCode::Usage;
						return;
					}
					result.Params["After"] = parsed;
					continue;
				}
				if (word == "--tag" && hasValue)
				{
					if (!result.Params.contains("Tags")) result.Params["Tags"] = nlohmann::json::array();
					result.Params["Tags"].push_back(rest[++index]);
					continue;
				}
				result.Error = word + " is not a flag of logs";
				result.Exit = ExitCode::Usage;
				return;
			}
		}

		// Section 11.5.3's flag parsing: `--Name value`, a dotted path, a `--params`
		// base object, and `--help`. Every value is typed by the schema.
		ParseResult ParseCommandFlags(const CommandSchema& schema, const std::vector<std::string>& rest)
		{
			ParseResult parsed;
			parsed.Method = schema.Method;

			if (std::find(rest.begin(), rest.end(), std::string("--help")) != rest.end())
			{
				parsed.HelpRequested = true;
				parsed.Help = ParameterTable(schema);
				return parsed;
			}

			for (std::size_t index = 0; index < rest.size(); ++index)
			{
				const std::string& word = rest[index];
				if (word == "--params")
				{
					if (index + 1 >= rest.size())
					{
						parsed.Error = "--params needs JSON or @file.json";
						return parsed;
					}
					const std::string& text = rest[++index];
					std::string body = text;
					if (!text.empty() && text[0] == '@')
					{
						if (!ReadFile(text, body, parsed.Error)) return parsed;
					}
					const nlohmann::json base = nlohmann::json::parse(body, nullptr, false);
					if (base.is_discarded() || !base.is_object())
					{
						parsed.Error = "--params must be an object";
						return parsed;
					}
					parsed.Params = base;
					continue;
				}

				if (word.rfind("--", 0) != 0)
				{
					parsed.Error = "unexpected argument '" + word + "'";
					return parsed;
				}

				const std::string flag = word.substr(2);
				// Section 11.5.3: "a dotted flag sets a nested value". Its type is
				// the type of the property at the end of the path, not of the first
				// segment, so `--Fields.Translation` is typed by Translation.
				const nlohmann::json* property = PropertyPath(schema, flag);

				// A boolean flag with no value means true, which is the one flag
				// shape a schema cannot show.
				// Section 11.5.3: an unknown flag is a usage error. The schema is what
				// says what a command takes, so a name it does not declare is one the
				// command does not take -- a typo must not be sent and answered.
				if (property == nullptr)
				{
					parsed.Error = "--" + flag + " is not a parameter of this command";
					parsed.Help = ParameterTable(schema);
					return parsed;
				}

				const bool hasValue = index + 1 < rest.size() && rest[index + 1].rfind("--", 0) != 0;
				if (!hasValue)
				{
					if (SchemaType(*property) != "boolean")
					{
						parsed.Error = "--" + flag + " needs a value";
						return parsed;
					}
					nlohmann::json value;
					SetNested(parsed.Params, flag, true);
					continue;
				}

				std::string text = rest[++index];
				// A container takes JSON text or a file, so `@file` is resolved here
				// rather than inside the type parser, which has no filesystem.
				const std::string declared = property == nullptr ? std::string{} : SchemaType(*property);
				if (!text.empty() && text[0] == '@' && (declared == "array" || declared == "object"))
				{
					if (!ReadFile(text, text, parsed.Error)) return parsed;
				}

				nlohmann::json value;
				if (!ParseValue(property == nullptr ? nlohmann::json::object() : *property, text, value, parsed.Error))
				{
					parsed.Error = "--" + flag + ": " + parsed.Error;
					return parsed;
				}
				SetNested(parsed.Params, flag, value);
			}

			// Section 11.5.3: a required parameter that is missing is a usage error,
			// and the table is what says what was missing.
			for (const std::string& name : RequiredParameters(schema))
			{
				if (!parsed.Params.contains(name))
				{
					parsed.Error = "--" + name + " is required";
					parsed.Help = ParameterTable(schema);
					return parsed;
				}
			}
			return parsed;
		}
	} // namespace

	bool ParseValue(const nlohmann::json& schema, const std::string& text, nlohmann::json& out, std::string& outError)
	{
		// Section 11.5.3's table. A schema that says nothing types the value as a
		// string, which is what an unregistered command's flags get.
		std::string type = schema.contains("type") && schema["type"].is_string() ? schema["type"].get<std::string>() : "string";

		// `oneOf` is what an EntityRef or an AssetRef is: JSON text or a string.
		if (schema.contains("oneOf"))
		{
			if (!text.empty() && (text[0] == '{' || text[0] == '['))
			{
				const nlohmann::json parsed = nlohmann::json::parse(text, nullptr, false);
				if (parsed.is_discarded())
				{
					outError = "'" + text + "' is not valid JSON";
					return false;
				}
				out = parsed;
				return true;
			}
			out = text;
			return true;
		}

		if (type == "array" || type == "object")
		{
			// A flag whose schema is a container takes JSON text, and `@file` is
			// resolved by the caller, so by the time it gets here it is text.
			const nlohmann::json parsed = nlohmann::json::parse(text, nullptr, false);
			if (parsed.is_discarded())
			{
				outError = "'" + text + "' is not valid JSON";
				return false;
			}
			out = parsed;
			return true;
		}

		if (type == "boolean")
		{
			if (text == "true" || text == "1")
			{
				out = true;
				return true;
			}
			if (text == "false" || text == "0")
			{
				out = false;
				return true;
			}
			outError = "expected true, false, 1 or 0, got '" + text + "'";
			return false;
		}

		if (type == "integer")
		{
			long long value = 0;
			if (!ParseInteger(text, value))
			{
				outError = "expected an integer, got '" + text + "'";
				return false;
			}
			out = value;
			return true;
		}

		if (type == "number")
		{
			double value = 0.0;
			if (!ParseNumber(text, value))
			{
				outError = "expected a number, got '" + text + "'";
				return false;
			}
			out = value;
			return true;
		}

		// A nullable parameter takes the literal `null`, and nothing else turns into
		// JSON null: an empty string is an empty string.
		if (schema.contains("type") && schema["type"].is_null())
		{
			out = nullptr;
			return true;
		}
		if (text == "null" && schema.contains("null"))
		{
			out = nullptr;
			return true;
		}

		out = text;
		return true;
	}

	std::string ParameterTable(const CommandSchema& schema)
	{
		std::ostringstream table;
		table << schema.Method << " -- " << schema.Description << "\n\nParameters:\n";

		const std::vector<std::string> required = RequiredParameters(schema);
		const auto properties = schema.Params.find("properties");
		if (properties == schema.Params.end() || !properties->is_object() || properties->empty())
		{
			table << "  (none)\n";
			return table.str();
		}

		for (const auto& [name, property] : properties->items())
		{
			const bool isRequired = std::find(required.begin(), required.end(), name) != required.end();
			std::string type = "string";
			if (property.contains("oneOf"))
				type = "ref";
			else if (property.contains("type") && property["type"].is_string())
				type = property["type"].get<std::string>();
			table << "  --" << name << " <" << type << ">" << (isRequired ? " (required)" : "") << "\n";
			if (property.contains("enum"))
			{
				table << "      one of";
				for (const nlohmann::json& value : property["enum"])
					table << " " << value.get<std::string>();
				table << "\n";
			}
		}
		return table.str();
	}

	ExitCode ExitCodeFor(const bool parsed, const nlohmann::json* rpcError, const bool failed, const bool noEditor, const bool timedOut)
	{
		if (!parsed) return ExitCode::Usage;
		if (timedOut) return ExitCode::Timeout;
		if (noEditor) return ExitCode::NoEditor;
		if (rpcError != nullptr) return ExitCode::RpcError;
		if (failed) return ExitCode::RpcError;
		return ExitCode::Success;
	}

	ParseResult ParseCommandLine(const std::vector<char*>& arguments, const std::vector<CommandSchema>& schemas)
	{
		ParseResult result;
		std::vector<std::string> words;
		words.reserve(static_cast<std::size_t>(std::max(0, static_cast<int>(arguments.size()) - 1)));
		for (int index = 1; index < static_cast<int>(arguments.size()); ++index)
			words.emplace_back(arguments[static_cast<std::size_t>(index)]);

		// Section 11.5.1: the global options come first, and a subcommand follows
		// them. `--pretty` and `--quiet` are the only two that change the output.
		std::size_t cursor = 0;
		while (cursor < words.size())
		{
			const std::string& word = words[cursor];
			if (!IsGlobalOption(word)) break;
			if (word == "--pretty")
			{
				result.Pretty = true;
				++cursor;
				continue;
			}
			if (cursor + 1 >= words.size())
			{
				result.Error = word + " needs a value";
				result.Exit = ExitCode::Usage;
				return result;
			}
			const std::string value = words[cursor + 1];
			if (word == "--project")
				result.Project = value;
			else if (word == "--endpoint")
				result.Endpoint = value;
			else if (word == "--token")
				result.Token = value;
			else if (word == "--editor")
				result.Editor = value;
			else if (word == "--timeout")
			{
				double parsed = 0.0;
				if (!ParseNumber(value, parsed) || parsed < 1000.0 || parsed > 3600000.0)
				{
					result.Error = "--timeout is between 1000 and 3600000 milliseconds";
					result.Exit = ExitCode::Usage;
					return result;
				}
				result.TimeoutMs = static_cast<int>(parsed);
			}
			cursor += 2;
		}

		if (cursor >= words.size())
		{
			// No subcommand at all: the version is the one thing that needs no
			// editor and no arguments, and it is what a bare invocation shows.
			result.SubcommandKind = Subcommand::Version;
			return result;
		}

		const std::string name = words[cursor];
		const std::vector<std::string> rest(words.begin() + static_cast<std::ptrdiff_t>(cursor) + 1, words.end());

		// Section 11.5.2's named subcommands. `help` is the version of `--help` a
		// shell user types.
		const std::string lower = Lower(name);
		if (lower == "version" || lower == "--version")
		{
			result.SubcommandKind = Subcommand::Version;
			return result;
		}
		// `--help` is `help`, spelled the way everybody types it. `--version` is
		// already handled below.
		if (lower == "help" || lower == "--help")
		{
			result.SubcommandKind = Subcommand::Help;
			return result;
		}
		if (lower == "status")
		{
			result.SubcommandKind = Subcommand::Status;
			return result;
		}
		if (lower == "call")
		{
			if (rest.empty())
			{
				result.Error = "call needs a method";
				result.Exit = ExitCode::Usage;
				return result;
			}
			result.SubcommandKind = Subcommand::Call;
			result.Method = rest[0];
			result.Params = ParseCallParams(rest, result.Error);
			if (!result.Error.empty())
			{
				result.Exit = ExitCode::Usage;
				return result;
			}
			return result;
		}
		if (lower == "commands")
		{
			result.SubcommandKind = Subcommand::Commands;
			for (const std::string& word : rest)
			{
				if (word == "--schemas")
					result.Schemas = true;
				else
					result.Namespace = word;
			}
			return result;
		}
		if (lower == "logs")
		{
			result.SubcommandKind = Subcommand::Logs;
			ParseLogFlags(rest, result);
			return result;
		}
		if (lower == "events")
		{
			result.SubcommandKind = Subcommand::Events;
			ParseLogFlags(rest, result);
			return result;
		}
		if (lower == "batch")
		{
			result.SubcommandKind = Subcommand::Batch;
			if (rest.empty())
			{
				result.Error = "batch needs a file";
				result.Exit = ExitCode::Usage;
				return result;
			}
			result.Positional.push_back(rest[0]);
			result.Atomic = std::find(rest.begin(), rest.end(), std::string("--atomic")) != rest.end();
			return result;
		}
		if (lower == "start" || lower == "new" || lower == "stop" || lower == "screenshot" || lower == "test" || lower == "export" ||
			lower == "mcp")
		{
			result.SubcommandKind = lower == "start" ? Subcommand::Start
				: lower == "new"                     ? Subcommand::New
				: lower == "stop"                    ? Subcommand::Stop
				: lower == "screenshot"              ? Subcommand::Screenshot
				: lower == "test"                    ? Subcommand::Test
				: lower == "export"                  ? Subcommand::Export
													 : Subcommand::Mcp;

			// Section 11.5.2's own examples put `--project` and `--editor` after the
			// subcommand even though they are global options, so both spellings are
			// accepted here and the one that was given last wins. Anything else that
			// is not one of these flags is a positional: `new`'s directory.
			std::vector<std::string> positional;
			for (std::size_t index = 0; index < rest.size(); ++index)
			{
				const std::string& word = rest[index];
				if (word == "--headless")
				{
					result.Headless = true;
					continue;
				}
				if (word == "--windowed")
				{
					result.Windowed = true;
					continue;
				}
				if (word == "--force")
				{
					result.Force = true;
					continue;
				}
				if (word == "--kill")
				{
					result.Kill = true;
					continue;
				}
				if (word == "--json")
				{
					result.Json = true;
					continue;
				}
				// Section 11.5.2's test flags. They belong to `test` and nowhere else,
				// so on the other subcommands they stay positionals.
				if (lower == "test" && (word == "--test-report" || word == "--stop-on-failure" || word == "--coverage"))
				{
					if (word == "--test-report")
					{
						if (index + 1 >= rest.size())
						{
							result.Error = "--test-report needs a value";
							result.Exit = ExitCode::Usage;
							return result;
						}
						result.TestReport = rest[index + 1];
						++index;
						continue;
					}
					if (word == "--stop-on-failure")
						result.StopOnFailure = true;
					else
						result.Coverage = true;
					continue;
				}
				// Section 11.5.2's screenshot flags. They belong to `screenshot` and
				// nowhere else, so on the other subcommands they stay positionals, which
				// is what an unrecognised word is.
				if (lower == "screenshot" && (word == "--out" || word == "--camera" || word == "--size" || word == "--debug-view"))
				{
					if (index + 1 >= rest.size())
					{
						result.Error = word + " needs a value";
						result.Exit = ExitCode::Usage;
						return result;
					}
					const std::string& value = rest[index + 1];
					if (word == "--out")
						result.Out = value;
					else if (word == "--camera")
						result.Camera = value;
					else if (word == "--size")
						result.Size = value;
					else
						result.DebugView = value;
					++index;
					continue;
				}
				// Section 11.5.2's export flags, which belong to `export` alone.
				if (lower == "export" && (word == "--out" || word == "--config" || word == "--smoke-frames"))
				{
					if (index + 1 >= rest.size())
					{
						result.Error = word + " needs a value";
						result.Exit = ExitCode::Usage;
						return result;
					}
					const std::string& value = rest[index + 1];
					if (word == "--out")
					{
						result.ExportOut = value;
					}
					else if (word == "--config")
					{
						if (value != "Dist" && value != "Release")
						{
							result.Error = "--config is Dist or Release";
							result.Exit = ExitCode::Usage;
							return result;
						}
						result.ExportConfig = value;
					}
					else
					{
						double frames = 0.0;
						if (!ParseNumber(value, frames) || frames < 0.0 || frames > 100000.0 || frames != static_cast<int>(frames))
						{
							result.Error = "--smoke-frames is between 0 and 100000";
							result.Exit = ExitCode::Usage;
							return result;
						}
						result.SmokeFrames = static_cast<int>(frames);
					}
					++index;
					continue;
				}
				if (word == "--project" || word == "--editor" || word == "--endpoint" || word == "--token" || word == "--name")
				{
					if (index + 1 >= rest.size())
					{
						result.Error = word + " needs a value";
						result.Exit = ExitCode::Usage;
						return result;
					}
					const std::string& value = rest[index + 1];
					if (word == "--project")
						result.Project = value;
					else if (word == "--editor")
						result.Editor = value;
					else if (word == "--endpoint")
						result.Endpoint = value;
					else if (word == "--token")
						result.Token = value;
					else
						result.Name = value;
					++index;
					continue;
				}
				if (word == "--wait")
				{
					if (index + 1 >= rest.size())
					{
						result.Error = "--wait needs a value";
						result.Exit = ExitCode::Usage;
						return result;
					}
					double parsed = 0.0;
					if (!ParseNumber(rest[index + 1], parsed) || parsed < 1.0 || parsed > 600.0)
					{
						result.Error = "--wait is between 1 and 600 seconds";
						result.Exit = ExitCode::Usage;
						return result;
					}
					result.WaitSeconds = static_cast<int>(parsed);
					++index;
					continue;
				}
				positional.push_back(word);
			}
			result.Positional = std::move(positional);

			if (lower == "new" && result.Positional.empty())
			{
				result.Error = "new needs a directory";
				result.Exit = ExitCode::Usage;
				return result;
			}
			if (lower == "new" && result.Name.empty())
			{
				result.Error = "new needs --name";
				result.Exit = ExitCode::Usage;
				return result;
			}
			if (lower == "test")
			{
				// Section 11.5.2: `basaltctl test [<filter>]`. No filter is the
				// command's own `*`, so nothing is sent for one.
				if (!result.Positional.empty()) result.TestFilter = result.Positional[0];
			}
			if (lower == "export")
			{
				// Section 11.5.2: only what the caller wrote is sent, so a default stays
				// the editor's own rather than a copy of it in the request.
				if (!result.ExportOut.empty()) result.Params["OutputDir"] = result.ExportOut;
				if (!result.ExportConfig.empty()) result.Params["Config"] = result.ExportConfig;
				if (result.SmokeFrames >= 0) result.Params["SmokeTestFrames"] = result.SmokeFrames;
			}
			if (lower == "screenshot")
			{
				if (!ParseScreenshotSize(result.Size, result))
				{
					return result;
				}
				if (!result.Camera.empty())
				{
					result.Params["Camera"] = ToCameraRef(result.Camera);
				}
				if (!result.DebugView.empty())
				{
					result.Params["DebugView"] = result.DebugView;
				}
			}
			return result;
		}

		// Section 11.5.3's generated form: `<namespace> <verb>`, which is every
		// registered command spelled two ways.
		if (rest.empty())
		{
			result.Error = "'" + name + "' is not a basaltctl command";
			result.Exit = ExitCode::Usage;
			return result;
		}

		// Everything after the verb is a flag; the verb itself is not one.
		const std::vector<std::string> flags(rest.begin() + 1, rest.end());
		const std::string method = name + "." + ToCamel(rest[0]);
		const CommandSchema* schema = FindSchema(schemas, method);
		if (schema == nullptr)
		{
			// With no registry there is nothing to say whether the command exists, so
			// the caller is told to fetch one and parse again rather than being told
			// the command is unknown. Only a registry that was *given* and does not
			// have it is an error.
			if (schemas.empty())
			{
				result.SubcommandKind = Subcommand::Command;
				result.Method = method;
				result.NeedsRegistry = true;
				return result;
			}
			result.Error = "'" + method + "' is not a command of this editor";
			result.Exit = ExitCode::Usage;
			return result;
		}

		const ParseResult typed = ParseCommandFlags(*schema, flags);
		if (!typed.Error.empty())
		{
			result.Error = typed.Error;
			result.Exit = ExitCode::Usage;
			result.Help = typed.Help.empty() ? ParameterTable(*schema) : typed.Help;
			return result;
		}
		if (typed.HelpRequested)
		{
			result.SubcommandKind = Subcommand::Command;
			result.Method = method;
			result.HelpRequested = true;
			result.Help = typed.Help;
			return result;
		}
		result.SubcommandKind = Subcommand::Command;
		result.Method = method;
		result.Params = typed.Params;
		return result;
	}
} // namespace Basaltctl
