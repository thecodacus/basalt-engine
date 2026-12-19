// The `selection` RPC commands, Editor/Source/Editor/Rpc/Handlers/SelectionCommands.h.

#include "SelectionCommands.h"

#include "../../EditorContext.h"
#include "../../Selection.h"
#include "../CommandRegistry.h"
#include "../SchemaBuilder.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "EntityRef.h"

namespace Basalt::Editor
{
	namespace
	{
		RpcHandlerResult SelectionGet(EditorContext& context, const Json::Document& params)
		{
			(void)params;
			const Selection& selection = context.GetSelection();

			Json::Document result = Json::Document::object();
			Json::Document entities = Json::Document::array();
			for (const UUID& id : selection.GetAll())
				entities.push_back(id.ToString());
			result["Entities"] = std::move(entities);
			// Null rather than absent: an agent that reads `Active` without checking
			// for the key gets null either way, and the schema says null is allowed.
			const UUID active = selection.GetActive();
			result["Active"] = active.IsValid() ? Json::Document(active.ToString()) : Json::Document();
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult SelectionSet(EditorContext& context, const Json::Document& params)
		{
			// Section 10.1.2: the selection holds UUIDs, so every reference is
			// resolved now and the list handed to Selection is what the caller sent.
			// The first entry that does not resolve fails the whole call: selecting
			// half of a list would leave the editor in a state nobody asked for.
			// Every reference is resolved against the edit scene: selecting in play
			// mode selects in the copy, and that is the selection the caller asked
			// about only if it asked during play.
			const Ref<Scene> scene = context.GetEditSceneRef();
			if (scene == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no scene is open"));
			std::vector<UUID> ids;
			ids.reserve(params.at("Entities").size());
			for (const Json::Document& ref : params.at("Entities"))
			{
				const EntityRefResult resolved = ResolveEntityRef(*scene, ref);
				if (!resolved.Ok()) return RpcHandlerResult::FailedWith(resolved.Error);
				ids.push_back(resolved.Resolved.GetUUID());
			}

			// Not undoable (section 11.4.13), and the order matters: the last entry is
			// the active entity, so the caller's last entry decides what the inspector
			// shows. Selection::Set drops duplicates, keeping the first.
			context.GetSelection().Set(ids);

			Json::Document result = Json::Document::object();
			Json::Document selected = Json::Document::array();
			for (const UUID& id : context.GetSelection().GetAll())
				selected.push_back(id.ToString());
			result["Entities"] = std::move(selected);
			return RpcHandlerResult::Ok(std::move(result));
		}
	} // namespace

	void RegisterSelectionCommands(CommandRegistry& registry)
	{
		RpcCommandInfo info;
		info.Method = "selection.get";
		info.Description = "The selected entities, in selection order; the last one is the active entity.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		Json::Document getResult = Json::Document::object();
		getResult["type"] = "object";
		getResult["properties"] = Json::Document::object();
		getResult["properties"]["Entities"] = Schema::List(Schema::Uuid());
		getResult["properties"]["Active"] = Schema::Nullable(Schema::Uuid());
		info.ResultSchema = std::move(getResult);
		registry.Register(info, &SelectionGet);

		info = RpcCommandInfo{};
		info.Method = "selection.set";
		info.Description = "Replaces the selection; the last entry becomes the active entity. Not undoable.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder().Add("Entities", Schema::ArrayRange(0, 10000, Schema::EntityRef()), true).Build();
		info.Example = Json::Document::object();
		info.Example["Entities"] = Json::Document::array();
		info.Example["Entities"].push_back(Json::Document({
			{ "Name", "Floor" }
        }));
		Json::Document setResult = Json::Document::object();
		setResult["type"] = "object";
		setResult["properties"] = Json::Document::object();
		setResult["properties"]["Entities"] = Schema::List(Schema::Uuid());
		info.ResultSchema = std::move(setResult);
		registry.Register(info, &SelectionSet);
	}
} // namespace Basalt::Editor
