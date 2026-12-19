// The `engine.*` commands, Editor/Source/Editor/Rpc/Handlers/EngineCommands.h.

#include "EngineCommands.h"

#include "Editor/EditorContext.h"
#include "Editor/Rpc/CommandRegistry.h"
#include "Editor/Rpc/RpcDispatcher.h"
#include "Editor/Rpc/SchemaBuilder.h"

namespace Basalt::Editor
{
	namespace
	{
		// Section 11.3.6's legend. The name an agent sees is the one the table
		// spells, not the letter, because the letters are a printing shortcut.
		const std::pair<RpcCommandFlag, const char*> FlagNames[] = {
			{ RpcCommandFlag::Mutating,             "Mutating"             },
			{ RpcCommandFlag::Undoable,             "Undoable"             },
			{ RpcCommandFlag::RequiresProject,      "RequiresProject"      },
			{ RpcCommandFlag::EditOnly,             "EditOnly"             },
			{ RpcCommandFlag::RequiresPlay,         "RequiresPlay"         },
			{ RpcCommandFlag::FrameSpanning,        "FrameSpanning"        },
			{ RpcCommandFlag::ReturnsJob,           "ReturnsJob"           },
			{ RpcCommandFlag::AllowedInAtomicBatch, "AllowedInAtomicBatch" },
		};

		Json::Document FlagNamesFor(RpcCommandFlags flags)
		{
			Json::Document document = Json::Document::array();
			for (const auto& [flag, name] : FlagNames)
			{
				if (HasFlag(flags, flag)) document.push_back(name);
			}
			return document;
		}

		RpcHandlerResult ListCommands(EditorContext& context, const Json::Document& params)
		{
			const std::string nameSpace =
				params.contains("Namespace") && params["Namespace"].is_string() ? params["Namespace"].get<std::string>() : std::string();
			const bool includeSchemas =
				!params.contains("IncludeSchemas") || !params["IncludeSchemas"].is_boolean() || params["IncludeSchemas"].get<bool>();

			CommandRegistry* registry = context.GetCommandRegistry();
			if (registry == nullptr)
				return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "the editor has no command registry"));

			Json::Document commands = Json::Document::array();
			// The registry is ordered by method, so this comes out sorted without a
			// second sort (section 11.2.1's List).
			for (const RpcCommandInfo* info : registry->List(nameSpace))
			{
				Json::Document entry = Json::Document::object();
				entry["Method"] = info->Method;
				entry["Description"] = info->Description;
				entry["Flags"] = FlagNamesFor(info->Flags);
				if (includeSchemas)
				{
					entry["ParamsSchema"] = info->ParamsSchema;
					entry["ResultSchema"] = info->ResultSchema;
				}
				commands.push_back(std::move(entry));
			}

			Json::Document result = Json::Document::object();
			result["Commands"] = std::move(commands);
			return RpcHandlerResult::Ok(std::move(result));
		}
	} // namespace

	void RegisterEngineCommands(CommandRegistry& registry)
	{
		RpcCommandInfo info;
		info.Method = "engine.listCommands";
		info.Description = "Lists every command this build registered, with its parameters schema.";
		info.Flags = 0;
		info.ParamsSchema = ParamsSchemaBuilder().String("Namespace").Boolean("IncludeSchemas").Build();
		info.Example = Json::Document::object();
		info.Example["Namespace"] = "selection";
		info.Example["IncludeSchemas"] = false;

		Json::Document entries = Json::Document::object();
		entries["type"] = "object";
		info.ResultSchema = ResultSchemaBuilder().Add("Commands", Schema::List(std::move(entries))).Build();
		registry.Register(std::move(info), &ListCommands);
	}
} // namespace Basalt::Editor
