// The `prefab` RPC commands, Editor/Source/Editor/Rpc/Handlers/PrefabCommands.h,
// over docs/design/11-AgentControl.md section 11.4.8 and the prefab operations of
// 05-ECS-Scene.md sections 5.6.2 to 5.6.5.
//
// Every edit-scene mutation goes through an EditorCommand on the undo stack, so an
// agent and a person undo each other's prefab work.

#include "PrefabCommands.h"

#include "../../Commands/CommandUtils.h"
#include "../../Commands/PrefabCommands.h"
#include "../../EditorContext.h"
#include "../../EditorLayer.h"
#include "../CommandRegistry.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"
#include "AssetRef.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/EulerAngles.h"
#include "Basalt/Scene/PrefabSystem.h"
#include "EntityRef.h"
#include "SceneContext.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		Json::Document UndoIndexSchema()
		{
			return Schema::Nullable(Schema::Integer(0, std::numeric_limits<std::int64_t>::max()));
		}

		std::string StringParam(const Json::Document& params, const char* name)
		{
			const Json::Document* value = Json::FindMember(params, name);
			return value != nullptr && value->is_string() ? value->get<std::string>() : std::string();
		}

		std::vector<UUID> UUIDsOf(const std::vector<Entity>& members)
		{
			std::vector<UUID> ids;
			ids.reserve(members.size());
			for (const Entity& entity : members)
				ids.push_back(entity.GetUUID());
			return ids;
		}

		std::vector<std::string> FieldsParam(const Json::Document& params)
		{
			std::vector<std::string> fields;
			const Json::Document* value = Json::FindMember(params, "Fields");
			if (value == nullptr || !value->is_array()) return fields;
			for (const Json::Document& entry : *value)
			{
				const Result<std::string> text = Json::ToString(entry, "Fields");
				if (text.IsOk()) fields.push_back(text.GetValue());
			}
			return fields;
		}

		// Section 11.4.8's five commands all act on the edit scene. Four of them write
		// the prefab asset, which a play session must not do; the fifth supports Play
		// through its own `Context` and does not go through the stack there.
		Result<Scene*> EditSceneOf(const ResolvedSceneContext& chosen)
		{
			if (chosen.IsPlay())
			{
				return MakeError(ErrorCode::InvalidState, "this prefab command edits the asset and needs Context Edit");
			}
			return chosen.Target;
		}

		// --- prefab.create ---

		RpcHandlerResult PrefabCreate(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, false);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const Result<Scene*> scene = EditSceneOf(chosen.GetValue());
			if (scene.IsError()) return RpcHandlerResult::Failed(scene.GetError());

			const EntityRefResult reference = ResolveEntityRef(*scene.GetValue(), params.at("Entity"));
			if (!reference.Ok()) return RpcHandlerResult::FailedWith(reference.Error);

			const std::string path = params.at("Path").get<std::string>();
			const bool overwrite = params.contains("Overwrite") && params.at("Overwrite").get<bool>();

			auto command = CreateScope<CreatePrefabCommand>(reference.Resolved.GetUUID(), path, overwrite);
			// Section 10.4.1: the stack owns the command once it is pushed, and keeps
			// it for the length of the undo history, which is how long the result is
			// wanted for.
			const CreatePrefabCommand* pushed = command.get();
			const Result<uint64_t> index = PushCommand(context, std::move(command), CommandSource::Rpc);
			if (index.IsError()) return RpcHandlerResult::Failed(index.GetError());

			Json::Document result = Json::Document::object();
			const AssetHandle handle = pushed->GetPrefab();
			result["Handle"] = handle.IsValid() ? Json::Document(AssetHandleToString(handle)) : Json::Document();
			result["Path"] = path;
			result["UndoIndex"] = static_cast<std::int64_t>(index.GetValue());
			return RpcHandlerResult::Ok(std::move(result));
		}

		// --- prefab.instantiate ---

		// The section's spawn params: the fields the caller named, and nothing else,
		// because an unset one keeps the prefab root's own value (section 5.6.3 step 4).
		Result<Scene::PrefabSpawnParams> SpawnParams(const Json::Document& params)
		{
			Scene::PrefabSpawnParams values;
			if (const Json::Document* rotation = Json::FindMember(params, "Rotation"))
			{
				if (Json::FindMember(params, "EulerAngles") != nullptr)
				{
					return MakeError(ErrorCode::ValidationFailed, "Rotation and EulerAngles are exclusive");
				}
				const Result<glm::quat> parsed = Json::ToQuat(*rotation, "Rotation");
				if (parsed.IsError()) return parsed.GetError();
				values.Rotation = parsed.GetValue();
			}
			else if (const Json::Document* euler = Json::FindMember(params, "EulerAngles"))
			{
				const Result<glm::vec3> parsed = Json::ToVec3(*euler, "EulerAngles");
				if (parsed.IsError()) return parsed.GetError();
				values.Rotation = QuatFromEulerDegrees(parsed.GetValue());
			}
			if (const Json::Document* translation = Json::FindMember(params, "Translation"))
			{
				const Result<glm::vec3> parsed = Json::ToVec3(*translation, "Translation");
				if (parsed.IsError()) return parsed.GetError();
				values.Translation = parsed.GetValue();
			}
			if (const Json::Document* scale = Json::FindMember(params, "Scale"))
			{
				const Result<glm::vec3> parsed = Json::ToVec3(*scale, "Scale");
				if (parsed.IsError()) return parsed.GetError();
				values.Scale = parsed.GetValue();
			}
			const std::string name = StringParam(params, "Name");
			if (!name.empty()) values.Name = name;
			return values;
		}

		RpcHandlerResult PrefabInstantiate(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, true);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());

			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			// The shape of the request is checked before anything is looked up: a
			// malformed call should say so rather than depend on which assets happen to
			// exist.
			const Result<Scene::PrefabSpawnParams> values = SpawnParams(params);
			if (values.IsError()) return RpcHandlerResult::Failed(values.GetError());

			const std::string reference = params.at("Prefab").get<std::string>();
			const Result<AssetHandle> resolved = ResolveAssetRef(*assets, reference, "Prefab");
			if (resolved.IsError()) return RpcHandlerResult::Failed(resolved.GetError());
			const AssetMetadata* metadata = assets->GetMetadata(resolved.GetValue());
			if (metadata == nullptr || metadata->Type != AssetType::Prefab)
			{
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "'{}' is not a prefab asset", reference));
			}

			Scene::PrefabSpawnParams spawn = values.GetValue();

			// `UUID()` draws a fresh random value, so a defaulted variable would look
			// like a parent the caller never named (UUID.h: "never 0").
			UUID parentID = UUID::Invalid();
			if (const Json::Document* parent = Json::FindMember(params, "Parent"))
			{
				const EntityRefResult reference2 = ResolveEntityRef(*chosen.GetValue().Target, *parent);
				if (!reference2.Ok()) return RpcHandlerResult::FailedWith(reference2.Error);
				parentID = reference2.Resolved.GetUUID();
			}

			Json::Document result = Json::Document::object();
			if (chosen.GetValue().IsPlay())
			{
				// Section 11.3.4: a write into play mode runs with runtime semantics and
				// is not undoable, so it does not go through the stack.
				if (parentID.IsValid())
				{
					const Entity parent = chosen.GetValue().Target->FindEntityByUUID(parentID);
					if (!parent.IsValid()) return RpcHandlerResult::Failed(MakeError(ErrorCode::NotFound, "no such entity"));
					spawn.Parent = parent;
				}
				const Entity root = chosen.GetValue().Target->InstantiatePrefab(resolved.GetValue(), spawn);
				if (!root.IsValid())
				{
					return RpcHandlerResult::Failed(MakeError(ErrorCode::NotFound, "prefab '{}' could not be instantiated", reference));
				}
				std::vector<Entity> members;
				PrefabSystem::CollectPrefabSubtree(root, members);
				result["ID"] = root.GetUUID().ToString();
				result["IDs"] = Json::FromUUIDList(UUIDsOf(members));
				result["UndoIndex"] = Json::Document();
				return RpcHandlerResult::Ok(std::move(result));
			}

			const Result<Scene*> editScene = EditSceneOf(chosen.GetValue());
			if (editScene.IsError()) return RpcHandlerResult::Failed(editScene.GetError());
			if (parentID.IsValid())
			{
				const Entity parent = chosen.GetValue().Target->FindEntityByUUID(parentID);
				if (!parent.IsValid()) return RpcHandlerResult::Failed(MakeError(ErrorCode::NotFound, "no such entity"));
				spawn.Parent = parent;
			}

			auto command = CreateScope<InstantiatePrefabCommand>(resolved.GetValue(), parentID, spawn);
			const InstantiatePrefabCommand* pushed = command.get();
			const Result<uint64_t> index = PushCommand(context, std::move(command), CommandSource::Rpc);
			if (index.IsError()) return RpcHandlerResult::Failed(index.GetError());

			result["ID"] = pushed->GetRoot().ToString();
			result["IDs"] = Json::FromUUIDList(pushed->GetCreated());
			result["UndoIndex"] = static_cast<std::int64_t>(index.GetValue());
			return RpcHandlerResult::Ok(std::move(result));
		}

		// --- prefab.applyOverrides / prefab.revertOverrides / prefab.unpack ---

		RpcHandlerResult PrefabApplyOverrides(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, false);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const Result<Scene*> scene = EditSceneOf(chosen.GetValue());
			if (scene.IsError()) return RpcHandlerResult::Failed(scene.GetError());

			const EntityRefResult reference = ResolveEntityRef(*scene.GetValue(), params.at("Entity"));
			if (!reference.Ok()) return RpcHandlerResult::FailedWith(reference.Error);
			const Entity entity = reference.Resolved;
			if (entity.TryGetComponent<PrefabComponent>() == nullptr)
			{
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "'{}' is not a prefab instance", entity.GetName()));
			}

			auto command = CreateScope<ApplyPrefabOverridesCommand>(entity.GetUUID(), FieldsParam(params));
			const ApplyPrefabOverridesCommand* pushed = command.get();
			const Result<uint64_t> index = PushCommand(context, std::move(command), CommandSource::Rpc);
			if (index.IsError()) return RpcHandlerResult::Failed(index.GetError());

			Json::Document result = Json::Document::object();
			result["PropagatedInstances"] = static_cast<std::int64_t>(pushed->GetPropagated());
			result["UndoIndex"] = static_cast<std::int64_t>(index.GetValue());
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult PrefabRevertOverrides(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, false);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const Result<Scene*> scene = EditSceneOf(chosen.GetValue());
			if (scene.IsError()) return RpcHandlerResult::Failed(scene.GetError());

			const EntityRefResult reference = ResolveEntityRef(*scene.GetValue(), params.at("Entity"));
			if (!reference.Ok()) return RpcHandlerResult::FailedWith(reference.Error);
			const Entity entity = reference.Resolved;
			if (entity.TryGetComponent<PrefabComponent>() == nullptr)
			{
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "'{}' is not a prefab instance", entity.GetName()));
			}

			// The listed paths, or every claim when there are none, which is what
			// section 11.4.8's "params as applyOverrides" means.
			auto command = CreateScope<RevertPrefabOverridesCommand>(entity.GetUUID(), FieldsParam(params));
			const Result<uint64_t> index = PushCommand(context, std::move(command), CommandSource::Rpc);
			if (index.IsError()) return RpcHandlerResult::Failed(index.GetError());

			Json::Document result = Json::Document::object();
			result["UndoIndex"] = static_cast<std::int64_t>(index.GetValue());
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult PrefabUnpack(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, false);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const Result<Scene*> scene = EditSceneOf(chosen.GetValue());
			if (scene.IsError()) return RpcHandlerResult::Failed(scene.GetError());

			const EntityRefResult reference = ResolveEntityRef(*scene.GetValue(), params.at("Entity"));
			if (!reference.Ok()) return RpcHandlerResult::FailedWith(reference.Error);
			const Entity entity = reference.Resolved;
			if (entity.TryGetComponent<PrefabComponent>() == nullptr)
			{
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "'{}' is not a prefab instance", entity.GetName()));
			}

			auto command = CreateScope<UnpackPrefabCommand>(entity.GetUUID());
			const UnpackPrefabCommand* pushed = command.get();
			const Result<uint64_t> index = PushCommand(context, std::move(command), CommandSource::Rpc);
			if (index.IsError()) return RpcHandlerResult::Failed(index.GetError());

			Json::Document result = Json::Document::object();
			result["Unpacked"] = static_cast<std::int64_t>(pushed->GetUnpacked());
			result["UndoIndex"] = static_cast<std::int64_t>(index.GetValue());
			return RpcHandlerResult::Ok(std::move(result));
		}
	} // namespace

	void RegisterPrefabCommands(CommandRegistry& registry, EditorLayer& layer)
	{
		const Json::Document undoIndex = UndoIndexSchema();

		RpcCommandInfo info;
		info.Method = "prefab.create";
		info.Description = "Turns a subtree into a prefab asset and an instance of it.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder().Entity("Entity", true).AssetsPath("Path", true).Boolean("Overwrite").Build();
		info.Example = Json::Document::object();
		info.Example["Entity"] = Json::Document::object();
		info.Example["Entity"]["Name"] = "Block";
		info.Example["Path"] = "Prefabs/Block.prefab";
		Json::Document createResult = Json::Document::object();
		createResult["type"] = "object";
		createResult["properties"] = Json::Document::object();
		createResult["properties"]["Handle"] = Schema::Nullable(Schema::Uuid());
		createResult["properties"]["Path"] = Schema::String();
		createResult["properties"]["UndoIndex"] = undoIndex;
		info.ResultSchema = std::move(createResult);
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return PrefabCreate(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "prefab.instantiate";
		info.Description = "Adds a subtree from a prefab asset, with the spawn params the section allows.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder()
								.Asset("Prefab", true)
								.Entity("Parent")
								.Vector("Translation", 3)
								.Vector("Rotation", 4)
								.Vector("EulerAngles", 3)
								.Vector("Scale", 3)
								.String("Name")
								.Add("Context", ContextParamSchema())
								.Build();
		info.Example = Json::Document::object();
		info.Example["Prefab"] = "Prefabs/Block.prefab";
		info.Example["Translation"] = Json::Document({ 3.0, 5.0, 0.0 });
		Json::Document instantiateResult = Json::Document::object();
		instantiateResult["type"] = "object";
		instantiateResult["properties"] = Json::Document::object();
		instantiateResult["properties"]["ID"] = Schema::Uuid();
		instantiateResult["properties"]["IDs"] = Schema::List(Schema::Uuid());
		instantiateResult["properties"]["UndoIndex"] = undoIndex;
		info.ResultSchema = std::move(instantiateResult);
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return PrefabInstantiate(layer, params); });

		// The three instance commands share a shape, so they are registered from one
		// place; the method name is captured by value because `info` is rebuilt each
		// turn of the loop.
		struct InstanceCommandSpec
		{
			const char* Method;
			const char* Description;
			const char* ResultField;
			// Unpack takes the whole instance and nothing else, so it does not list
			// `Fields`: a parameter a command ignores is a promise it never keeps, and
			// the schema is where an agent reads what a command accepts.
			bool TakesFields;
			RpcHandlerResult (*Handler)(EditorLayer&, const Json::Document&);
		};

		const InstanceCommandSpec specs[] = {
			{ "prefab.applyOverrides",  "Writes an instance's overrides back into its prefab.",         "PropagatedInstances", true,
             &PrefabApplyOverrides																														   },
			{ "prefab.revertOverrides", "Drops an instance's overrides and takes the prefab's values.", "",                    true,  &PrefabRevertOverrides },
			{ "prefab.unpack",          "Makes a prefab instance ordinary entities.",                   "Unpacked",            false, &PrefabUnpack          },
		};

		for (const InstanceCommandSpec& spec : specs)
		{
			info = RpcCommandInfo{};
			info.Method = spec.Method;
			info.Description = spec.Description;
			info.Flags =
				static_cast<RpcCommandFlags>(RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject);
			ParamsSchemaBuilder builder;
			builder.Entity("Entity", true);
			if (spec.TakesFields) builder.Add("Fields", Schema::List(Schema::String()));
			builder.Add("Context", ContextParamSchema());
			info.ParamsSchema = builder.Build();
			info.Example = Json::Document::object();
			info.Example["Entity"] = "e1e1e1e1e1e1e1e1";
			if (spec.TakesFields) info.Example["Fields"] = Json::Document::array({ "Transform.Scale" });

			Json::Document result = Json::Document::object();
			result["type"] = "object";
			result["properties"] = Json::Document::object();
			if (spec.ResultField[0] != '\0')
				result["properties"][spec.ResultField] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
			result["properties"]["UndoIndex"] = undoIndex;
			info.ResultSchema = std::move(result);

			RpcHandlerResult (*handler)(EditorLayer&, const Json::Document&) = spec.Handler;
			registry.Register(info, [&layer, handler](EditorContext&, const Json::Document& params) { return handler(layer, params); });
		}
	}
} // namespace Basalt::Editor
