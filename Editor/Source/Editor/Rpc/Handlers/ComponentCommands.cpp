// The `component` RPC commands, Editor/Source/Editor/Rpc/Handlers/ComponentCommands.h.

#include "ComponentCommands.h"

#include "../../Commands/CommandUtils.h"
#include "../../Commands/ComponentCommands.h"
#include "../../Commands/CompositeCommand.h"
#include "../../EditorContext.h"
#include "../CommandRegistry.h"
#include "../SchemaBuilder.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "ComponentReflection.h"
#include "EntityRef.h"
#include "SceneContext.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <limits>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// Section 11.3.5: `data.What` names the kind of thing that was missing. The
		// message says what happened to the entity rather than repeating the reference,
		// because "'Floor' has no Camera" is what an agent can act on.
		RpcErrorObject NotFoundOn(std::string_view path, std::string_view component)
		{
			RpcErrorObject error = MakeRpcError(RpcErrorCode::NotFound, fmt::format("'{}' has no {}", path, component));
			error.Data["What"] = "Component";
			error.Data["Ref"] = std::string(component);
			return error;
		}

		// The registry reports the fields it clamped by name ("NearClip"); section
		// 11.4.6 asks for "<Component>.<Field>", because a caller that set fields on
		// one component and read about another would have nothing to tell them apart.
		Json::Document Qualify(std::string_view component, const std::vector<std::string>& fields)
		{
			Json::Document list = Json::Document::array();
			for (const std::string& field : fields)
				list.push_back(fmt::format("{}.{}", component, field));
			return list;
		}

		// The keys of `patch`, at the values the component holds now. Section 11.4.6's
		// `Applied` is "the values after validation and clamping", which is exactly
		// what reading them back means.
		Json::Document ReadBack(const ComponentDescriptor& descriptor, void* storage, const Json::Document& patch)
		{
			const Json::Document held = ComponentRegistry::Serialize(descriptor, storage, false);
			Json::Document applied = Json::Document::object();
			for (const auto& [key, value] : patch.items())
			{
				(void)value;
				if (const auto found = held.find(key); found != held.end()) applied[key] = *found;
			}
			return applied;
		}

		// The entity and the component both parameters name. The failures are wire
		// errors rather than engine ones: an EntityRef can be Ambiguous, which has no
		// engine code and carries `data.Candidates`.
		struct ResolvedTarget
		{
			// `Resolved` rather than `Entity`: a member of that name inside namespace
			// Basalt::Editor changes what the name means for everything after it.
			Entity Resolved;
			std::string Path;
			const ComponentDescriptor* Descriptor = nullptr;

			// The component's storage, or null when the entity does not have it.
			[[nodiscard]] void* Storage() const { return Descriptor->TryGet != nullptr ? Descriptor->TryGet(Resolved) : nullptr; }
			[[nodiscard]] bool Present() const { return Storage() != nullptr; }
		};

		// Fills `out`, or returns the error to send.
		std::optional<RpcErrorObject> ResolveTarget(const ResolvedSceneContext& target, const Json::Document& params, ResolvedTarget& out)
		{
			const EntityRefResult resolved = ResolveEntityRef(*target.Target, params.at("Entity"));
			if (!resolved.Ok()) return resolved.Error;
			out.Resolved = resolved.Resolved;
			out.Path = EntityPathOf(out.Resolved);

			const Result<std::string> name = Json::ToString(params.at("Component"), "Component");
			if (name.IsError())
			{
				return MakeRpcError(RpcErrorCode::ValidationFailed, name.GetError().Message);
			}
			const ComponentDescriptor* descriptor = ComponentRegistry::FindByName(name.GetValue());
			if (descriptor == nullptr) return RpcNotFound("component", name.GetValue());
			out.Descriptor = descriptor;
			return std::nullopt;
		}

		// The `Fields` object, or `{}`: a command whose Fields is optional says what an
		// empty one means, and an empty one is what a fresh component already holds.
		const Json::Document& FieldsOf(const Json::Document& params)
		{
			static const Json::Document Empty = Json::Document::object();
			const Json::Document* found = Json::FindMember(params, "Fields");
			return found != nullptr ? *found : Empty;
		}

		// Section 11.3.3: the asset-typed fields of a `Fields` object take the same
		// four forms as an `Asset` parameter. The registry decodes them as UUIDs, so
		// they are resolved before the patch is built -- and before the command is
		// pushed, so the undo entry records the handle rather than the path the caller
		// happened to type.
		std::optional<Error> ResolveFields(EditorContext& context, const ComponentDescriptor& descriptor, Json::Document& fields)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return std::nullopt;
			return ResolveAssetRefsInFields(*assets, descriptor, fields, descriptor.Name);
		}

		RpcHandlerResult ComponentTypes(EditorContext& context, const Json::Document& params)
		{
			(void)context;
			(void)params;
			return RpcHandlerResult::Ok(BuildComponentTypes());
		}

		RpcHandlerResult ComponentSchema(EditorContext& context, const Json::Document& params)
		{
			(void)context;
			const Result<std::string> name = Json::ToString(params.at("Component"), "Component");
			if (name.IsError()) return RpcHandlerResult::Failed(MakeError(name.GetError().Code, "{}", name.GetError().Message));

			const ComponentDescriptor* descriptor = ComponentRegistry::FindByName(name.GetValue());
			if (descriptor == nullptr) return RpcHandlerResult::FailedWith(RpcNotFound("component", name.GetValue()));

			Json::Document result = Json::Document::object();
			result["Schema"] = BuildComponentSchema(*descriptor);
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult ComponentGet(EditorContext& context, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, false);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());

			ResolvedTarget target;
			if (const std::optional<RpcErrorObject> failure = ResolveTarget(chosen.GetValue(), params, target))
				return RpcHandlerResult::FailedWith(*failure);
			if (!target.Present()) return RpcHandlerResult::FailedWith(NotFoundOn(target.Path, target.Descriptor->Name));

			Json::Document result = Json::Document::object();
			// Every field the component stores, at the default of the ones never
			// written: what the scene file would hold, and what the inspector shows.
			result["Fields"] = ComponentRegistry::Serialize(*target.Descriptor, target.Storage(), false);
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult ComponentAdd(EditorContext& context, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, true);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const ResolvedSceneContext& target = chosen.GetValue();

			ResolvedTarget resolved;
			if (const std::optional<RpcErrorObject> failure = ResolveTarget(target, params, resolved))
				return RpcHandlerResult::FailedWith(*failure);
			Json::Document fields = FieldsOf(params);
			if (const std::optional<Error> failure = ResolveFields(context, *resolved.Descriptor, fields))
				return RpcHandlerResult::Failed(*failure);

			if (!target.IsPlay())
			{
				// One command, so the write is undoable and the inspector can undo it
				// too (10-Editor.md section 10.4.1). "Component already present" is the
				// command's answer, and checking it here as well would let the two
				// answers drift apart.
				auto command = CreateScope<AddComponentCommand>(resolved.Resolved.GetUUID(), resolved.Descriptor->Name, fields);
				// The command outlives this call: the undo stack keeps the entry, which
				// is what holds the list of fields the registry clamped.
				const AddComponentCommand* pushed = command.get();
				const Result<uint64_t> index = PushCommand(context, std::move(command), CommandSource::Rpc);
				if (index.IsError()) return RpcHandlerResult::Failed(index.GetError());

				Json::Document result = Json::Document::object();
				result["UndoIndex"] = index.GetValue();
				result["Clamped"] = Qualify(resolved.Descriptor->Name, pushed->GetClampedFields());
				return RpcHandlerResult::Ok(std::move(result));
			}

			// Section 11.3.4: a write to play mode is not undoable. An entry recorded
			// against a scene that is thrown away at Stop would undo nothing, and an
			// entry applied to the edit scene would undo a change nobody made there.
			if (resolved.Descriptor->Has != nullptr && resolved.Descriptor->Has(resolved.Resolved))
			{
				return RpcHandlerResult::Failed(
					MakeError(ErrorCode::AlreadyExists, "'{}' already has a {}", resolved.Path, resolved.Descriptor->Name));
			}
			if (resolved.Descriptor->Add == nullptr || resolved.Descriptor->Add(resolved.Resolved) == nullptr)
			{
				return RpcHandlerResult::Failed(
					MakeError(ErrorCode::Unknown, "could not add {} to '{}'", resolved.Descriptor->Name, resolved.Path));
			}

			std::vector<std::string> clamped;
			if (!fields.empty())
			{
				const Result<PatchResult> patched =
					ComponentRegistry::ApplyPatch(*resolved.Descriptor, resolved.Storage(), fields, PatchSource::Rpc);
				if (patched.IsError())
				{
					// The command in the edit path takes the component away again, so a
					// component whose values could not be written does not stay behind.
					resolved.Descriptor->Remove(resolved.Resolved);
					return RpcHandlerResult::Failed(patched.GetError());
				}
				clamped = patched.GetValue().ClampedFields;
			}

			Json::Document result = Json::Document::object();
			result["Clamped"] = Qualify(resolved.Descriptor->Name, clamped);
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult ComponentRemove(EditorContext& context, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, true);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const ResolvedSceneContext& target = chosen.GetValue();

			ResolvedTarget resolved;
			if (const std::optional<RpcErrorObject> failure = ResolveTarget(target, params, resolved))
				return RpcHandlerResult::FailedWith(*failure);
			if (!resolved.Present()) return RpcHandlerResult::FailedWith(NotFoundOn(resolved.Path, resolved.Descriptor->Name));

			if (!IsComponentRemovable(*resolved.Descriptor))
			{
				return RpcHandlerResult::Failed(
					MakeError(ErrorCode::ValidationFailed, "{} is a component every entity has", resolved.Descriptor->Name));
			}

			if (target.IsPlay())
			{
				resolved.Descriptor->Remove(resolved.Resolved);
				Json::Document result = Json::Document::object();
				return RpcHandlerResult::Ok(std::move(result));
			}

			auto command = CreateScope<RemoveComponentCommand>(resolved.Resolved.GetUUID(), resolved.Descriptor->Name);
			const Result<uint64_t> index = PushCommand(context, std::move(command), CommandSource::Rpc);
			if (index.IsError()) return RpcHandlerResult::Failed(index.GetError());

			Json::Document result = Json::Document::object();
			result["UndoIndex"] = index.GetValue();
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult ComponentSet(EditorContext& context, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, true);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const ResolvedSceneContext& target = chosen.GetValue();

			ResolvedTarget resolved;
			if (const std::optional<RpcErrorObject> failure = ResolveTarget(target, params, resolved))
				return RpcHandlerResult::FailedWith(*failure);
			if (!resolved.Present()) return RpcHandlerResult::FailedWith(NotFoundOn(resolved.Path, resolved.Descriptor->Name));

			Json::Document fields = params.at("Fields");
			if (const std::optional<Error> failure = ResolveFields(context, *resolved.Descriptor, fields))
				return RpcHandlerResult::Failed(*failure);

			if (!target.IsPlay())
			{
				auto command = CreateScope<SetComponentFieldsCommand>(resolved.Resolved.GetUUID(), resolved.Descriptor->Name, fields);
				const SetComponentFieldsCommand* pushed = command.get();
				const Result<uint64_t> index = PushCommand(context, std::move(command), CommandSource::Rpc);
				if (index.IsError()) return RpcHandlerResult::Failed(index.GetError());

				Json::Document result = Json::Document::object();
				result["Applied"] = pushed->GetAppliedFields();
				result["Clamped"] = Qualify(resolved.Descriptor->Name, pushed->GetClampedFields());
				result["UndoIndex"] = index.GetValue();
				return RpcHandlerResult::Ok(std::move(result));
			}

			const Result<PatchResult> patched =
				ComponentRegistry::ApplyPatch(*resolved.Descriptor, resolved.Storage(), fields, PatchSource::Rpc);
			if (patched.IsError()) return RpcHandlerResult::Failed(patched.GetError());

			Json::Document result = Json::Document::object();
			result["Applied"] = ReadBack(*resolved.Descriptor, resolved.Storage(), fields);
			result["Clamped"] = Qualify(resolved.Descriptor->Name, patched.GetValue().ClampedFields);
			return RpcHandlerResult::Ok(std::move(result));
		}

		// The fields section 11.4.6's `component.fitCollider` writes, as the JSON patch
		// `SetComponentFieldsCommand` takes: the collider wrapped around the mesh's
		// local bounds, with the mesh's own centre as the offset.
		Json::Document FitFields(const AABB& bounds, std::string_view collider)
		{
			const glm::vec3 centre = (bounds.Min + bounds.Max) * 0.5f;
			const glm::vec3 halfSize = (bounds.Max - bounds.Min) * 0.5f;
			const float largest = std::max({ halfSize.x, halfSize.y, halfSize.z });

			Json::Document fields = Json::Document::object();
			if (collider == "BoxCollider")
			{
				fields["HalfExtents"] = Json::Document({ halfSize.x, halfSize.y, halfSize.z });
			}
			else if (collider == "SphereCollider")
			{
				fields["Radius"] = largest;
			}
			else if (collider == "CapsuleCollider")
			{
				// The capsule stands along Y, so its radius comes from the two horizontal
				// axes and what is left of Y is the cylindrical part.
				const float radius = std::max(halfSize.x, halfSize.z);
				fields["Radius"] = radius;
				fields["HalfHeight"] = std::max(0.0f, halfSize.y - radius);
			}
			else
			{
				return fields;
			}
			fields["Offset"] = Json::Document({ centre.x, centre.y, centre.z });
			return fields;
		}

		RpcHandlerResult ComponentFitCollider(EditorContext& context, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, true);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());

			const EntityRefResult resolved = ResolveEntityRef(*chosen.GetValue().Target, params.at("Entity"));
			if (!resolved.Ok()) return RpcHandlerResult::FailedWith(resolved.Error);
			const Entity& entity = resolved.Resolved;
			const std::string path = EntityPathOf(entity);

			if (!entity.HasComponent<MeshComponent>())
			{
				RpcErrorObject error = MakeRpcError(RpcErrorCode::NotFound, fmt::format("'{}' has no Mesh component", path));
				error.Data["What"] = "Component";
				error.Data["Ref"] = "Mesh";
				return RpcHandlerResult::FailedWith(error);
			}
			const UUID meshID = entity.GetComponent<MeshComponent>().Mesh;
			EditorAssetManager* assets = context.GetAssetManager();
			Ref<Mesh> mesh;
			if (assets != nullptr && meshID.IsValid()) mesh = assets->GetAsset<Mesh>(meshID);
			if (mesh == nullptr)
			{
				RpcErrorObject error = MakeRpcError(RpcErrorCode::NotFound, fmt::format("Mesh component of '{}' has no mesh asset", path));
				error.Data["What"] = "Asset";
				return RpcHandlerResult::FailedWith(error);
			}

			// One entry for the whole call (10-Editor.md section 10.4.1): fitting three
			// colliders is one thing the user undid, not three.
			auto fit = CreateScope<CompositeCommand>(fmt::format("Fit colliders of '{}'", path));
			Json::Document fitted = Json::Document::array();
			for (const std::string_view collider : { "BoxCollider", "SphereCollider", "CapsuleCollider" })
			{
				const ComponentDescriptor* descriptor = ComponentRegistry::FindByName(collider);
				if (descriptor == nullptr || !IsComponentRemovable(*descriptor)) continue;
				if (!descriptor->Has(entity)) continue;

				const Json::Document fields = FitFields(mesh->GetBounds(), collider);
				if (fields.empty()) continue;
				fitted.push_back(std::string(collider));
				fit->Add(CreateScope<SetComponentFieldsCommand>(entity.GetUUID(), std::string(collider), fields));
			}
			if (fitted.empty())
			{
				RpcErrorObject error = MakeRpcError(RpcErrorCode::NotFound, fmt::format("'{}' has no collider to fit", path));
				error.Data["What"] = "Component";
				error.Data["Ref"] = "Collider";
				return RpcHandlerResult::FailedWith(error);
			}

			const Result<uint64_t> index = PushCommand(context, std::move(fit), CommandSource::Rpc);
			if (index.IsError()) return RpcHandlerResult::Failed(index.GetError());

			Json::Document result = Json::Document::object();
			result["Fitted"] = std::move(fitted);
			result["UndoIndex"] = index.GetValue();
			return RpcHandlerResult::Ok(std::move(result));
		}

		// The `Entity` and `Component` every command of the namespace takes.
		ParamsSchemaBuilder EntityAndComponent()
		{
			return ParamsSchemaBuilder().Entity("Entity", true).String("Component", true);
		}

		// A result of `{ "UndoIndex": n }`, or nothing when the write went to play mode
		// and so created no undo entry (section 11.3.6's U flag).
		Json::Document UndoOnlyResult()
		{
			Json::Document result = Json::Document::object();
			result["UndoIndex"] = Schema::Nullable(Schema::Integer(0, std::numeric_limits<std::int64_t>::max()));
			return result;
		}
	} // namespace

	void RegisterComponentCommands(CommandRegistry& registry)
	{
		RpcCommandInfo info;
		info.Method = "component.types";
		info.Description = "Every component the engine registers, with its fields, their types and their defaults.";
		info.Flags = RpcCommandFlags{};
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		info.ResultSchema = ResultSchemaBuilder().FreeForm("Components").Build();
		registry.Register(info, &ComponentTypes);

		info = RpcCommandInfo{};
		info.Method = "component.schema";
		info.Description = "The JSON Schema of a component's Fields object: its properties, ranges and enumerators.";
		info.ParamsSchema = ParamsSchemaBuilder().String("Component", true).Build();
		info.Example = Json::Document::object();
		info.Example["Component"] = "Camera";
		Json::Document schemaResult = Json::Document::object();
		schemaResult["type"] = "object";
		schemaResult["properties"] = Json::Document::object();
		schemaResult["properties"]["Schema"] = Schema::FreeFormObject();
		info.ResultSchema = std::move(schemaResult);
		registry.Register(info, &ComponentSchema);

		info = RpcCommandInfo{};
		info.Method = "component.get";
		info.Description = "Every field of one component of one entity, at the value it holds.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::RequiresProject);
		info.ParamsSchema = EntityAndComponent().Add("Context", ContextParamSchema()).Build();
		info.Example = Json::Document::object();
		info.Example["Entity"] = Json::Document({
			{ "Name", "Main Camera" }
        });
		info.Example["Component"] = "Camera";
		Json::Document getFields = Json::Document::object();
		getFields["type"] = "object";
		getFields["properties"] = Json::Document::object();
		getFields["properties"]["Fields"] = Schema::FreeFormObject();
		info.ResultSchema = std::move(getFields);
		registry.Register(info, &ComponentGet);

		info = RpcCommandInfo{};
		info.Method = "component.add";
		info.Description = "Adds a component to an entity, optionally with its initial field values.";
		info.Flags = static_cast<RpcCommandFlags>(
			RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject | RpcCommandFlag::AllowedInAtomicBatch);
		info.ParamsSchema = EntityAndComponent().FreeForm("Fields").Add("Context", ContextParamSchema()).Build();
		info.Example = Json::Document::object();
		info.Example["Entity"] = Json::Document({
			{ "Name", "Floor" }
        });
		info.Example["Component"] = "RigidBody";
		info.Example["Fields"] = Json::Document({
			{ "Type", "Static" }
        });
		Json::Document addResult = Json::Document::object();
		addResult["type"] = "object";
		addResult["properties"] = Json::Document::object();
		addResult["properties"]["UndoIndex"] = Schema::Nullable(Schema::Integer(0, std::numeric_limits<std::int64_t>::max()));
		addResult["properties"]["Clamped"] = Schema::List(Schema::String());
		info.ResultSchema = std::move(addResult);
		registry.Register(info, &ComponentAdd);

		info = RpcCommandInfo{};
		info.Method = "component.remove";
		info.Description = "Removes a component from an entity. Not the ones every entity has.";
		info.Flags = static_cast<RpcCommandFlags>(
			RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject | RpcCommandFlag::AllowedInAtomicBatch);
		info.ParamsSchema = EntityAndComponent().Add("Context", ContextParamSchema()).Build();
		info.Example = Json::Document::object();
		info.Example["Entity"] = Json::Document({
			{ "Name", "Floor" }
        });
		info.Example["Component"] = "RigidBody";
		info.ResultSchema = UndoOnlyResult();
		registry.Register(info, &ComponentRemove);

		info = RpcCommandInfo{};
		info.Method = "component.set";
		info.Description = "Writes the fields of one component; a partial update whose result says what was stored.";
		info.Flags = static_cast<RpcCommandFlags>(
			RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject | RpcCommandFlag::AllowedInAtomicBatch);
		info.ParamsSchema = EntityAndComponent().FreeForm("Fields", true).Add("Context", ContextParamSchema()).Build();
		info.Example = Json::Document::object();
		info.Example["Entity"] = Json::Document({
			{ "Name", "Main Camera" }
        });
		info.Example["Component"] = "Camera";
		info.Example["Fields"] = Json::Document({
			{ "Projection", "Orthographic" }
        });
		Json::Document setResult = Json::Document::object();
		setResult["type"] = "object";
		setResult["properties"] = Json::Document::object();
		setResult["properties"]["Applied"] = Schema::FreeFormObject();
		setResult["properties"]["Clamped"] = Schema::List(Schema::String());
		setResult["properties"]["UndoIndex"] = Schema::Nullable(Schema::Integer(0, std::numeric_limits<std::int64_t>::max()));
		info.ResultSchema = std::move(setResult);
		registry.Register(info, &ComponentSet);

		info = RpcCommandInfo{};
		info.Method = "component.fitCollider";
		info.Description = "Resizes an entity's colliders to the local bounds of its mesh.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject |
			RpcCommandFlag::EditOnly | RpcCommandFlag::AllowedInAtomicBatch);
		info.ParamsSchema = ParamsSchemaBuilder().Entity("Entity", true).Add("Context", ContextParamSchema()).Build();
		info.Example = Json::Document::object();
		info.Example["Entity"] = Json::Document({
			{ "Name", "Floor" }
        });
		Json::Document fitResult = Json::Document::object();
		fitResult["type"] = "object";
		fitResult["properties"] = Json::Document::object();
		fitResult["properties"]["Fitted"] = Schema::List(Schema::String());
		fitResult["properties"]["UndoIndex"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
		info.ResultSchema = std::move(fitResult);
		registry.Register(info, &ComponentFitCollider);
	}
} // namespace Basalt::Editor
