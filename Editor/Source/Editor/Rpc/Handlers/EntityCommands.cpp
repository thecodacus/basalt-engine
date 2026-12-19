// The `entity` RPC commands, Editor/Source/Editor/Rpc/Handlers/EntityCommands.h.

#include "EntityCommands.h"

#include "../../Commands/CommandUtils.h"
#include "../../Commands/ComponentCommands.h"
#include "../../Commands/CompositeCommand.h"
#include "../../Commands/HierarchyCommands.h"
#include "../../EditorContext.h"
#include "../CommandRegistry.h"
#include "../SchemaBuilder.h"
#include "Basalt/Scene/EulerAngles.h"
#include "Basalt/Scene/NameRules.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "ComponentReflection.h"
#include "EntityRef.h"
#include "SceneContext.h"

#include <glm/gtx/matrix_decompose.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// --- the create-params of entity.create and entity.createMany ---

		// One component of a create request, validated and with `EulerAngles` folded
		// into the `Rotation` it stands for.
		struct ComponentSpec
		{
			std::string Name;
			Json::Document Fields = Json::Document::object();
			// Required components are already on an entity the moment it exists, so
			// asking for a Transform is a request to write its fields rather than to
			// add a second Transform.
			bool Required = false;
		};

		// One entity of a create request. `Where` is the parameter path the entries are
		// reported at, which is what section 11.4.5's `data.Errors[].Path` holds.
		struct EntitySpec
		{
			std::string Name;
			// Invalid means the root. A default-constructed UUID here would be a fresh
			// random one, which the create path would then look for in the scene.
			UUID Parent = UUID::Invalid();
			int32_t SiblingIndex = -1;
			std::string Tag;
			bool Active = true;
			std::vector<ComponentSpec> Components;
			std::string Where;
			// The Key this entry's Parent named, when it named one. The UUIDs of a
			// batch's entities do not exist until the commands run, so a key parent is
			// carried as a key and resolved against the entities as they are created.
			std::string ParentKey;
		};

		// Section 11.4.5's `Name`: the Name rules of 05-ECS-Scene.md section 5.2.2, so
		// an entity asked for as "a/b" is called "a_b" and the `Path` the reply reports
		// is the name the entity actually has.
		std::string NormalizedName(const Json::Document& params)
		{
			const Json::Document* found = Json::FindMember(params, "Name");
			if (found == nullptr || !found->is_string()) return SanitizeName("Entity");
			return SanitizeName(found->get<std::string>());
		}

		bool BoolParam(const Json::Document& params, const char* key, bool fallback)
		{
			const Json::Document* found = Json::FindMember(params, key);
			if (found == nullptr || !found->is_boolean()) return fallback;
			return found->get<bool>();
		}

		int32_t IntParam(const Json::Document& params, const char* key, int32_t fallback)
		{
			const Json::Document* found = Json::FindMember(params, key);
			if (found == nullptr || !found->is_number_integer()) return fallback;
			return found->get<int32_t>();
		}

		// The `Components` object of one create request, or an empty vector. `assets`
		// resolves the asset references of section 11.3.3 inside each `Fields` object;
		// it is null only when no project is open, and then a reference that is not
		// already a handle is the registry's error to report.
		Result<std::vector<ComponentSpec>> ReadComponents(
			const Json::Document& params, const std::string& where, EditorAssetManager* assets)
		{
			std::vector<ComponentSpec> specs;
			const Json::Document* components = Json::FindMember(params, "Components");
			if (components == nullptr) return specs;
			if (!components->is_object()) return MakeError(ErrorCode::ValidationFailed, "{}/Components: must be an object", where);

			for (const auto& [name, fields] : components->items())
			{
				const ComponentDescriptor* descriptor = ComponentRegistry::FindByName(name);
				if (descriptor == nullptr)
				{
					return MakeError(ErrorCode::ValidationFailed, "{}/Components/{}: no such component", where, name);
				}
				if (!fields.is_object())
				{
					return MakeError(ErrorCode::ValidationFailed, "{}/Components/{}: must be an object", where, name);
				}

				ComponentSpec spec;
				spec.Name = name;
				spec.Fields = fields;
				spec.Required = (descriptor->Flags & ComponentFlags::Required) != ComponentFlags::None;

				// `EulerAngles` is a computed property (05-ECS-Scene.md section 5.3.1),
				// not a field the registry knows, so it becomes the rotation it describes
				// before anything is written.
				if (Json::FindMember(spec.Fields, "EulerAngles") != nullptr)
				{
					if (Json::FindMember(spec.Fields, "Rotation") != nullptr)
					{
						return MakeError(
							ErrorCode::ValidationFailed, "{}/Components/Transform: Rotation and EulerAngles are exclusive", where);
					}
					const Result<glm::vec3> degrees = Json::ToVec3(spec.Fields.at("EulerAngles"), "EulerAngles");
					if (degrees.IsError()) return MakeError(degrees.GetError().Code, "{}", degrees.GetError().Message);

					Json::Document rotated = spec.Fields;
					rotated.erase("EulerAngles");
					rotated["Rotation"] = Json::FromQuat(QuatFromEulerDegrees(degrees.GetValue()));
					spec.Fields = std::move(rotated);
				}

				if (assets != nullptr)
				{
					// Section 11.3.3: `"Mesh": "engine://Meshes/Cube"` is a Mesh field
					// like any other, so it is resolved here rather than refused.
					if (const std::optional<Error> failure = ResolveAssetRefsInFields(*assets, *descriptor, spec.Fields, name))
					{
						return MakeError(failure->Code, "{}/Components/{}: {}", where, name, failure->Message);
					}
				}

				// Every field name has to exist before anything is written: a typo in one
				// of a hundred components would otherwise be an error nine entities deep.
				for (const auto& [field, value] : spec.Fields.items())
				{
					(void)value;
					if (descriptor->FindField(field) == nullptr)
					{
						return MakeError(ErrorCode::ValidationFailed, "{}/Components/{}/{}: no such field", where, name, field);
					}
				}

				specs.push_back(std::move(spec));
			}
			return specs;
		}

		// One entry of a create request: name, tag, active flag and components checked,
		// and the parent turned into a UUID. `keys` is what a `{"Key": ...}` parent may
		// name -- the entities this batch has already accounted for.
		Result<EntitySpec> ReadEntitySpec(const Json::Document& params, Scene& scene, const std::map<std::string, UUID>& keys,
			const std::string& where, EditorAssetManager* assets)
		{
			const Result<std::vector<ComponentSpec>> components = ReadComponents(params, where, assets);
			if (components.IsError()) return MakeError(components.GetError().Code, "{}", components.GetError().Message);

			bool hasRigidBody = false;
			bool hasCharacterController = false;
			for (const ComponentSpec& spec : components.GetValue())
			{
				if (spec.Name == "RigidBody") hasRigidBody = true;
				if (spec.Name == "CharacterController") hasCharacterController = true;
			}
			if (hasRigidBody && hasCharacterController)
			{
				return MakeError(ErrorCode::ValidationFailed,
					"{}/Components: a RigidBody and a CharacterController cannot be on the same entity", where);
			}

			EntitySpec spec;
			spec.Where = where;
			spec.Name = NormalizedName(params);
			spec.Active = BoolParam(params, "Active", true);
			spec.SiblingIndex = IntParam(params, "SiblingIndex", -1);
			// No std::move: GetValue() on a const Result yields a const value.
			spec.Components = components.GetValue();

			if (const Json::Document* tag = Json::FindMember(params, "Tag"))
			{
				const Result<std::string> text = Json::ToString(*tag, "Tag");
				if (text.IsError()) return MakeError(text.GetError().Code, "{}/Tag: {}", where, text.GetError().Message);
				if (text.GetValue().size() > 64)
				{
					return MakeError(ErrorCode::ValidationFailed, "{}/Tag: must be 0-64 characters", where);
				}
				spec.Tag = text.GetValue();
			}

			const Json::Document* parent = Json::FindMember(params, "Parent");
			if (parent == nullptr || parent->is_null()) return spec;

			if (parent->is_object() && parent->contains("Key"))
			{
				const Result<std::string> key = Json::ToString(parent->at("Key"), "Parent");
				if (key.IsError()) return MakeError(key.GetError().Code, "{}/Parent: {}", where, key.GetError().Message);
				const auto found = keys.find(key.GetValue());
				if (found == keys.end())
				{
					// Either a key of a later entry of the same batch, which the caller
					// resolves once it has read them all, or a key of nothing at all,
					// which it reports. `entity.create` has no batch, so it refuses.
					spec.ParentKey = key.GetValue();
					return spec;
				}
				spec.Parent = found->second;
				return spec;
			}

			const EntityRefResult resolved = ResolveEntityRef(scene, *parent);
			if (!resolved.Ok())
			{
				// The resolver says what was missing; this says which entry asked.
				return MakeError(ErrorCode::NotFound, "{}/Parent: {}", where, resolved.Error.Message);
			}
			spec.Parent = resolved.Resolved.GetUUID();
			return spec;
		}

		// Section 11.4.5's `Clamped`: "<Component>.<Field>" for every field the registry
		// moved into range, in the order the components were added.
		Json::Document ClampedOf(const CompositeCommand& composite)
		{
			Json::Document list = Json::Document::array();
			for (const Scope<EditorCommand>& command : composite.GetCommands())
			{
				const auto* add = dynamic_cast<const AddComponentCommand*>(command.get());
				if (add == nullptr) continue;
				for (const std::string& field : add->GetClampedFields())
				{
					list.push_back(fmt::format("{}.{}", add->GetComponentName(), field));
				}
			}
			return list;
		}

		Json::Document ClampedOf(const std::vector<std::pair<std::string, std::vector<std::string>>>& perComponent)
		{
			Json::Document list = Json::Document::array();
			for (const auto& [component, fields] : perComponent)
			{
				for (const std::string& field : fields)
					list.push_back(fmt::format("{}.{}", component, field));
			}
			return list;
		}

		// --- writing a create straight into a scene (11.3.4: not undoable) ---

		// Adds one component with its fields. Returns an error when the registry has no
		// Add for it, which the caller turns into "nothing was created".
		Result<std::vector<std::string>> ApplyComponent(Entity entity, const ComponentSpec& spec)
		{
			const ComponentDescriptor* descriptor = ComponentRegistry::FindByName(spec.Name);
			if (descriptor == nullptr || descriptor->Add == nullptr || descriptor->TryGet == nullptr)
			{
				return MakeError(ErrorCode::Unknown, "could not add {} to an entity", spec.Name);
			}
			// A Required component is already on the entity, so this writes into the one
			// there instead of putting a second one beside it.
			void* storage = descriptor->Has(entity) ? descriptor->TryGet(entity) : descriptor->Add(entity);
			if (storage == nullptr) return MakeError(ErrorCode::Unknown, "could not add {} to an entity", spec.Name);

			if (spec.Fields.empty()) return std::vector<std::string>{};
			const Result<PatchResult> patched = ComponentRegistry::ApplyPatch(*descriptor, storage, spec.Fields, PatchSource::Rpc);
			if (patched.IsError())
			{
				// A component whose values could not be written does not stay behind.
				if (descriptor->Remove != nullptr) descriptor->Remove(entity);
				return patched.GetError();
			}
			return patched.GetValue().ClampedFields;
		}

		// The whole of `entity.create`, applied to a scene directly: the entity, its
		// components, its tag and its active flag, and finally its parent, which has to
		// come last because a child is created at the end of its parent's children.
		Result<Entity> CreateInScene(
			Scene& scene, const EntitySpec& spec, std::vector<std::pair<std::string, std::vector<std::string>>>* clampedOut)
		{
			Entity created = scene.CreateEntity(spec.Name);
			if (!created.IsValid()) return MakeError(ErrorCode::Unknown, "the scene refused to create '{}'", spec.Name);

			std::vector<std::pair<std::string, std::vector<std::string>>> clamped;
			for (const ComponentSpec& component : spec.Components)
			{
				const Result<std::vector<std::string>> fields = ApplyComponent(created, component);
				if (fields.IsError())
				{
					scene.DestroyEntity(created);
					return MakeError(fields.GetError().Code, "{}", fields.GetError().Message);
				}
				clamped.emplace_back(component.Name, fields.GetValue());
			}

			if (!spec.Tag.empty()) created.GetComponent<TagComponent>().Tag = spec.Tag;
			if (!spec.Active) created.SetActive(false);
			if (spec.Parent.IsValid())
			{
				const Result<void> parented = scene.SetParent(created, scene.FindEntityByUUID(spec.Parent));
				if (parented.IsError())
				{
					scene.DestroyEntity(created);
					return MakeError(parented.GetError().Code, "{}", parented.GetError().Message);
				}
			}
			if (clampedOut != nullptr) *clampedOut = std::move(clamped);
			return created;
		}

		// `entity.duplicate` in a scene: the subtree, component by component, through
		// the registry's own copy. The header (ID, name, activity, parent) is the
		// entity's, and everything else is a component.
		Entity CopyInScene(Scene& scene, Entity source, const glm::vec3& offset)
		{
			Entity copy = scene.CreateEntity(source.GetName());
			if (!copy.IsValid()) return copy;

			for (const ComponentDescriptor& descriptor : ComponentRegistry::GetAll())
			{
				if (descriptor.Has != nullptr && !descriptor.Has(source)) continue;
				if (descriptor.TryGet == nullptr || descriptor.Add == nullptr) continue;
				if (descriptor.TryGet(source) == nullptr) continue;
				if (descriptor.Add(copy) == nullptr) continue;
				if (descriptor.CopyTo != nullptr) descriptor.CopyTo(source, copy);
			}

			// Transform is Required, so the copy has one at its defaults; the offset
			// belongs to the local translation (10-Editor.md section 10.4.2).
			if (glm::any(glm::notEqual(offset, glm::vec3{ 0.0f })))
			{
				copy.GetComponent<TransformComponent>().Translation += offset;
			}
			if (!source.IsActiveSelf()) copy.SetActive(false);

			const Entity parent = source.GetParent();
			if (parent.IsValid())
			{
				(void)scene.SetParent(copy, parent, false);
			}
			return copy;
		}

		// --- entity.get ---

		// Every field of every component the entity has, defaults included, with the
		// `EulerAngles` section 11.4.5 adds for `Transform`.
		Json::Document ComponentsOf(Entity entity, const Json::Document& filter)
		{
			Json::Document result = Json::Document::object();
			const bool filtered = filter.is_array();

			for (const ComponentDescriptor& descriptor : ComponentRegistry::GetAll())
			{
				// The header is not a component: ID, Name, Relationship and Inactive are
				// the entity's own fields, and section 11.4.5 returns them beside
				// `Components` rather than inside it.
				if ((descriptor.Flags & ComponentFlags::HeaderField) != ComponentFlags::None) continue;
				if (filtered)
				{
					bool wanted = false;
					for (const Json::Document& name : filter)
					{
						if (name.is_string() && std::string_view(name.get<std::string>()) == descriptor.Name) wanted = true;
					}
					if (!wanted) continue;
				}

				void* storage = descriptor.TryGet != nullptr ? descriptor.TryGet(entity) : nullptr;
				if (storage == nullptr) continue;

				Json::Document fields = ComponentRegistry::Serialize(descriptor, storage, false);
				if (std::string_view(descriptor.Name) == "Transform")
				{
					if (const Json::Document* rotation = Json::FindMember(fields, "Rotation"))
					{
						const Result<glm::quat> quaternion = Json::ToQuat(*rotation, "Rotation");
						if (quaternion.IsOk()) fields["EulerAngles"] = Json::FromVec3(EulerDegreesFromQuat(quaternion.GetValue()));
					}
				}
				result[descriptor.Name] = std::move(fields);
			}
			return result;
		}

		// The world pose section 11.4.5's `World` asks for, taken apart the same way the
		// renderer takes the world matrix apart.
		Json::Document WorldOf(Scene& scene, Entity entity)
		{
			const glm::mat4 world = scene.GetWorldTransform(entity);
			glm::vec3 scale{ 1.0f };
			glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
			glm::vec3 position{ 0.0f };
			glm::vec3 skew{ 0.0f };
			glm::vec4 perspective{ 0.0f, 0.0f, 0.0f, 1.0f };
			glm::decompose(world, scale, rotation, position, skew, perspective);

			Json::Document result = Json::Document::object();
			result["Position"] = Json::FromVec3(position);
			result["Rotation"] = Json::FromQuat(rotation);
			result["Scale"] = Json::FromVec3(scale);
			return result;
		}

		// The number of entities a destroy takes with it, counted before the destroy.
		int32_t SubtreeSize(Entity entity)
		{
			int32_t count = 1;
			std::vector<Entity> pending = entity.GetChildren();
			while (!pending.empty())
			{
				// Not const: GetChildren is not, because the registry hands out an
				// entity handle whose component pool it owns.
				Entity child = pending.back();
				pending.pop_back();
				++count;
				const std::vector<Entity> grandchildren = child.GetChildren();
				pending.insert(pending.end(), grandchildren.begin(), grandchildren.end());
			}
			return count;
		}

		// --- the handlers ---

		RpcHandlerResult EntityCreate(EditorContext& context, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, true);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const ResolvedSceneContext& target = chosen.GetValue();

			const Result<EntitySpec> spec = ReadEntitySpec(params, *target.Target, {}, "", context.GetAssetManager());
			if (spec.IsError()) return RpcHandlerResult::Failed(spec.GetError());
			if (!spec.GetValue().ParentKey.empty())
			{
				// A Key names an entry of the same batch, and this call has one entity.
				return RpcHandlerResult::Failed(MakeError(
					ErrorCode::ValidationFailed, "Parent.Key is only valid in entity.createMany, not for '{}'", spec.GetValue().ParentKey));
			}

			Json::Document result = Json::Document::object();

			if (target.IsPlay())
			{
				std::vector<std::pair<std::string, std::vector<std::string>>> clamped;
				const Result<Entity> created = CreateInScene(*target.Target, spec.GetValue(), &clamped);
				if (created.IsError()) return RpcHandlerResult::Failed(created.GetError());
				result["ID"] = created.GetValue().GetUUID().ToString();
				result["Path"] = EntityPathOf(created.GetValue());
				result["Clamped"] = ClampedOf(clamped);
				return RpcHandlerResult::Ok(std::move(result));
			}

			// One undo entry for the whole create. An entity with four components that
			// needed four undos would leave an agent with a scene it cannot reason about.
			auto composite = CreateScope<CompositeCommand>(fmt::format("Create '{}'", spec.GetValue().Name));
			// Section 10.4.1 rule 7 fixes the entity's ID before it exists, and every
			// command in the composite has to name it now rather than after the fact:
			// the composite runs as one unit and cannot grow once it is pushed.
			const UUID createdID = UUID{};
			Json::Document entityData = Json::Document::object();
			entityData["ID"] = createdID.ToString();
			entityData["Name"] = spec.GetValue().Name;
			composite->Add(CreateScope<CreateEntityCommand>(std::move(entityData), spec.GetValue().Parent, spec.GetValue().SiblingIndex));

			for (const ComponentSpec& component : spec.GetValue().Components)
			{
				if (component.Required)
				{
					// The create already put it on the entity, so this writes into it.
					composite->Add(CreateScope<SetComponentFieldsCommand>(createdID, component.Name, component.Fields));
				}
				else
				{
					composite->Add(CreateScope<AddComponentCommand>(createdID, component.Name, component.Fields));
				}
			}
			if (!spec.GetValue().Tag.empty())
			{
				composite->Add(CreateScope<SetTagCommand>(createdID, spec.GetValue().Tag));
			}
			if (!spec.GetValue().Active) composite->Add(CreateScope<SetActiveCommand>(createdID, false));

			const CompositeCommand* pushed = composite.get();
			const Result<uint64_t> index = PushCommand(context, std::move(composite), CommandSource::Rpc);
			if (index.IsError()) return RpcHandlerResult::Failed(index.GetError());

			const Entity entity = target.Target->FindEntityByUUID(createdID);
			result["ID"] = createdID.ToString();
			result["Path"] = entity.IsValid() ? EntityPathOf(entity) : spec.GetValue().Name;
			result["UndoIndex"] = index.GetValue();
			result["Clamped"] = ClampedOf(*pushed);
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EntityCreateMany(EditorContext& context, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, true);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const ResolvedSceneContext& target = chosen.GetValue();

			const Json::Document* entries = Json::FindMember(params, "Entities");
			if (entries == nullptr || !entries->is_array() || entries->empty())
			{
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "Entities is a non-empty array"));
			}

			// Every entry is read before anything is written: section 11.4.5 says nothing
			// is created on error, and a batch that stopped halfway would leave an agent
			// to work out which half landed.
			std::vector<EntitySpec> specs;
			std::map<std::string, size_t> keySlots;
			// Section 10.4.1 rule 7 lets a batch fix every ID up front, which is what a
			// `{"Key": ...}` parent needs: entry 3 can name entry 1 before anything
			// exists, because the UUIDs are already chosen.
			std::vector<UUID> entryIDs;
			entryIDs.reserve(entries->size());
			specs.reserve(entries->size());
			for (size_t index = 0; index < entries->size(); ++index)
			{
				const std::string where = fmt::format("Entities[{}]", index);
				const Result<EntitySpec> spec = ReadEntitySpec(entries->at(index), *target.Target, {}, where, context.GetAssetManager());
				if (spec.IsError())
				{
					// The keys are resolved in a second pass below, so a `{"Key": ...}`
					// parent is checked against the entries that came before it here.
					RpcErrorObject error = FromEngineError(spec.GetError());
					Json::Document errors = Json::Document::array();
					Json::Document entry = Json::Document::object();
					entry["Path"] = where;
					entry["Message"] = spec.GetError().Message;
					errors.push_back(std::move(entry));
					error.Data["Errors"] = std::move(errors);
					return RpcHandlerResult::FailedWith(std::move(error));
				}

				const Json::Document* key = Json::FindMember(entries->at(index), "Key");
				if (key != nullptr && key->is_string())
				{
					const std::string name = key->get<std::string>();
					if (keySlots.contains(name))
					{
						return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "{}/Key: duplicate Key '{}'", where, name));
					}
					keySlots[name] = index;
				}
				entryIDs.emplace_back();
				specs.push_back(spec.GetValue());
			}

			// A `{"Key": ...}` parent names an entry of this batch, so it is resolved
			// now that every key is known.
			for (size_t index = 0; index < specs.size(); ++index)
			{
				const Json::Document& entry = entries->at(index);
				const Json::Document* parent = Json::FindMember(entry, "Parent");
				if (parent == nullptr || !parent->is_object() || !parent->contains("Key")) continue;

				const Result<std::string> key = Json::ToString(parent->at("Key"), "Parent");
				if (key.IsError()) return RpcHandlerResult::Failed(key.GetError());
				const auto found = keySlots.find(key.GetValue());
				if (found == keySlots.end() || found->second >= index)
				{
					return RpcHandlerResult::Failed(MakeError(
						ErrorCode::NotFound, "Entities[{}]/Parent: no entity earlier in this call with Key '{}'", index, key.GetValue()));
				}
				specs[index].Parent = entryIDs[found->second];
				specs[index].ParentKey = key.GetValue();
			}

			Json::Document ids = Json::Document::array();
			Json::Document keyMap = Json::Document::object();

			if (target.IsPlay())
			{
				std::map<std::string, std::string> created;
				for (size_t index = 0; index < specs.size(); ++index)
				{
					if (!specs[index].ParentKey.empty())
					{
						const auto found = created.find(specs[index].ParentKey);
						if (found == created.end())
						{
							return RpcHandlerResult::Failed(
								MakeError(ErrorCode::NotFound, "no entity with Key '{}'", specs[index].ParentKey));
						}
						const Result<UUID> parsed = UUID::FromString(found->second);
						specs[index].Parent = parsed.IsOk() ? parsed.GetValue() : UUID::Invalid();
					}
					const Result<Entity> entity = CreateInScene(*target.Target, specs[index], nullptr);
					if (entity.IsError()) return RpcHandlerResult::Failed(entity.GetError());

					const std::string id = entity.GetValue().GetUUID().ToString();
					ids.push_back(id);
					for (const auto& [name, slot] : keySlots)
					{
						if (slot == index)
						{
							keyMap[name] = id;
							created[name] = id;
						}
					}
				}
				Json::Document result = Json::Document::object();
				result["IDs"] = std::move(ids);
				result["Keys"] = std::move(keyMap);
				return RpcHandlerResult::Ok(std::move(result));
			}

			// One undo entry for the whole batch: a composite that fails partway undoes
			// the entries that already ran, which is section 11.4.5's "nothing is
			// created on error" for the failures validation cannot see.
			auto composite = CreateScope<CompositeCommand>(fmt::format("Create {} entities", specs.size()));
			std::vector<UUID> createdIDs = std::move(entryIDs);
			for (size_t slot = 0; slot < specs.size(); ++slot)
			{
				const EntitySpec& spec = specs[slot];
				const UUID& createdID = createdIDs[slot];
				Json::Document entityData = Json::Document::object();
				entityData["ID"] = createdID.ToString();
				entityData["Name"] = spec.Name;
				composite->Add(CreateScope<CreateEntityCommand>(std::move(entityData), spec.Parent, spec.SiblingIndex));
				for (const ComponentSpec& component : spec.Components)
				{
					if (component.Required)
					{
						composite->Add(CreateScope<SetComponentFieldsCommand>(createdID, component.Name, component.Fields));
					}
					else
					{
						composite->Add(CreateScope<AddComponentCommand>(createdID, component.Name, component.Fields));
					}
				}
				if (!spec.Tag.empty()) composite->Add(CreateScope<SetTagCommand>(createdID, spec.Tag));
				if (!spec.Active) composite->Add(CreateScope<SetActiveCommand>(createdID, false));
			}

			const Result<uint64_t> index = PushCommand(context, std::move(composite), CommandSource::Rpc);
			if (index.IsError()) return RpcHandlerResult::Failed(index.GetError());

			for (const UUID& created : createdIDs)
				ids.push_back(created.ToString());
			// The keys name the entities this call created, so a later batch can parent
			// to one without knowing its ID.
			for (const auto& [name, slot] : keySlots)
				keyMap[name] = createdIDs[slot].ToString();

			Json::Document result = Json::Document::object();
			result["IDs"] = std::move(ids);
			result["Keys"] = std::move(keyMap);
			result["UndoIndex"] = index.GetValue();
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EntityDestroy(EditorContext& context, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, true);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const ResolvedSceneContext& target = chosen.GetValue();

			EntityRefResult resolved = ResolveEntityRef(*target.Target, params.at("Entity"));
			if (!resolved.Ok()) return RpcHandlerResult::FailedWith(resolved.Error);

			// Counted first: after the destroy there is nothing left to count.
			const int32_t destroyed = SubtreeSize(resolved.Resolved);

			Json::Document result = Json::Document::object();
			if (target.IsPlay())
			{
				target.Target->DestroyEntity(resolved.Resolved);
				result["Destroyed"] = destroyed;
				return RpcHandlerResult::Ok(std::move(result));
			}

			auto command = CreateScope<DestroyEntityCommand>(resolved.Resolved.GetUUID());
			const Result<uint64_t> undoIndex = PushCommand(context, std::move(command), CommandSource::Rpc);
			if (undoIndex.IsError()) return RpcHandlerResult::Failed(undoIndex.GetError());

			result["Destroyed"] = destroyed;
			result["UndoIndex"] = undoIndex.GetValue();
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EntityDuplicate(EditorContext& context, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, true);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const ResolvedSceneContext& target = chosen.GetValue();

			EntityRefResult resolved = ResolveEntityRef(*target.Target, params.at("Entity"));
			if (!resolved.Ok()) return RpcHandlerResult::FailedWith(resolved.Error);

			const int32_t count = IntParam(params, "Count", 1);
			glm::vec3 offset{ 0.0f };
			if (const Json::Document* value = Json::FindMember(params, "Offset"))
			{
				const Result<glm::vec3> read = Json::ToVec3(*value, "Offset");
				if (read.IsError()) return RpcHandlerResult::Failed(read.GetError());
				offset = read.GetValue();
			}

			Json::Document ids = Json::Document::array();
			Json::Document result = Json::Document::object();

			if (target.IsPlay())
			{
				for (int32_t index = 0; index < count; ++index)
				{
					// Section 10.4.2: copy i sits (i + 1) x Offset away, so the first
					// copy is not stacked on top of the source.
					const Entity copy = CopyInScene(*target.Target, resolved.Resolved, offset * static_cast<float>(index + 1));
					if (!copy.IsValid()) break;
					ids.push_back(copy.GetUUID().ToString());
				}
				result["IDs"] = std::move(ids);
				return RpcHandlerResult::Ok(std::move(result));
			}

			auto command = CreateScope<DuplicateEntityCommand>(resolved.Resolved.GetUUID(), static_cast<uint32_t>(count), offset);
			const DuplicateEntityCommand* pushed = command.get();
			const Result<uint64_t> undoIndex = PushCommand(context, std::move(command), CommandSource::Rpc);
			if (undoIndex.IsError()) return RpcHandlerResult::Failed(undoIndex.GetError());

			// One entry per copy, each the root of that copy's subtree.
			for (const std::vector<UUID>& copy : pushed->GetCreatedIDs())
			{
				if (!copy.empty()) ids.push_back(copy.front().ToString());
			}
			result["IDs"] = std::move(ids);
			result["UndoIndex"] = undoIndex.GetValue();
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EntityGet(EditorContext& context, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, false);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const ResolvedSceneContext& target = chosen.GetValue();

			EntityRefResult resolved = ResolveEntityRef(*target.Target, params.at("Entity"));
			if (!resolved.Ok()) return RpcHandlerResult::FailedWith(resolved.Error);
			Entity entity = resolved.Resolved;

			Json::Document result = Json::Document::object();
			result["ID"] = entity.GetUUID().ToString();
			result["Name"] = entity.GetName();
			result["Path"] = EntityPathOf(entity);

			const TagComponent* tag = entity.TryGetComponent<TagComponent>();
			result["Tag"] = tag != nullptr ? Json::Document(tag->Tag) : Json::Document(std::string{});
			result["Active"] = entity.IsActiveSelf();
			result["ActiveInHierarchy"] = entity.IsActive();

			Entity parent = entity.GetParent();
			result["Parent"] = parent.IsValid() ? Json::Document(parent.GetUUID().ToString()) : Json::Document();

			Json::Document children = Json::Document::array();
			for (Entity child : entity.GetChildren())
				children.push_back(child.GetUUID().ToString());
			result["Children"] = std::move(children);

			static const Json::Document NoFilter = Json::Document();
			const Json::Document* filter = Json::FindMember(params, "Components");
			result["Components"] = ComponentsOf(entity, filter != nullptr ? *filter : NoFilter);

			if (BoolParam(params, "IncludeWorld", false)) result["World"] = WorldOf(*target.Target, entity);
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EntityRename(EditorContext& context, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, true);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const ResolvedSceneContext& target = chosen.GetValue();

			EntityRefResult resolved = ResolveEntityRef(*target.Target, params.at("Entity"));
			if (!resolved.Ok()) return RpcHandlerResult::FailedWith(resolved.Error);

			const Result<std::string> name = Json::ToString(params.at("Name"), "Name");
			if (name.IsError()) return RpcHandlerResult::Failed(name.GetError());
			const std::string normalised = SanitizeName(name.GetValue());

			Json::Document result = Json::Document::object();
			if (target.IsPlay())
			{
				resolved.Resolved.GetComponent<NameComponent>().Name = normalised;
				result["Path"] = EntityPathOf(resolved.Resolved);
				return RpcHandlerResult::Ok(std::move(result));
			}

			auto command = CreateScope<RenameEntityCommand>(resolved.Resolved.GetUUID(), normalised);
			const Result<uint64_t> undoIndex = PushCommand(context, std::move(command), CommandSource::Rpc);
			if (undoIndex.IsError()) return RpcHandlerResult::Failed(undoIndex.GetError());

			result["Path"] = EntityPathOf(resolved.Resolved);
			result["UndoIndex"] = undoIndex.GetValue();
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EntitySetParent(EditorContext& context, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, true);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const ResolvedSceneContext& target = chosen.GetValue();

			EntityRefResult resolved = ResolveEntityRef(*target.Target, params.at("Entity"));
			if (!resolved.Ok()) return RpcHandlerResult::FailedWith(resolved.Error);

			const Json::Document* parentParam = Json::FindMember(params, "Parent");
			if (parentParam == nullptr)
			{
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "Parent is required; null makes the entity a root"));
			}

			// Invalid means "no parent". A default-constructed UUID is a fresh random
			// one, which the command would then look for in the scene.
			UUID newParent = UUID::Invalid();
			if (!parentParam->is_null())
			{
				const EntityRefResult parent = ResolveEntityRef(*target.Target, *parentParam);
				if (!parent.Ok()) return RpcHandlerResult::FailedWith(parent.Error);
				if (parent.Resolved.GetUUID() == resolved.Resolved.GetUUID())
				{
					return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "an entity cannot be its own parent"));
				}
				newParent = parent.Resolved.GetUUID();
			}

			const bool keepWorld = BoolParam(params, "KeepWorld", true);
			const int32_t siblingIndex = IntParam(params, "SiblingIndex", -1);

			Json::Document result = Json::Document::object();
			if (target.IsPlay())
			{
				const Result<void> parented = target.Target->SetParent(
					resolved.Resolved, newParent.IsValid() ? target.Target->FindEntityByUUID(newParent) : Entity{}, keepWorld);
				if (parented.IsError()) return RpcHandlerResult::Failed(parented.GetError());
				result["Path"] = EntityPathOf(resolved.Resolved);
				return RpcHandlerResult::Ok(std::move(result));
			}

			auto command = CreateScope<SetParentCommand>(resolved.Resolved.GetUUID(), newParent, keepWorld, siblingIndex);
			const Result<uint64_t> undoIndex = PushCommand(context, std::move(command), CommandSource::Rpc);
			if (undoIndex.IsError()) return RpcHandlerResult::Failed(undoIndex.GetError());

			result["Path"] = EntityPathOf(resolved.Resolved);
			result["UndoIndex"] = undoIndex.GetValue();
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EntitySetActive(EditorContext& context, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, true);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const ResolvedSceneContext& target = chosen.GetValue();

			EntityRefResult resolved = ResolveEntityRef(*target.Target, params.at("Entity"));
			if (!resolved.Ok()) return RpcHandlerResult::FailedWith(resolved.Error);
			const bool active = params.at("Active").get<bool>();

			Json::Document result = Json::Document::object();
			if (target.IsPlay())
			{
				resolved.Resolved.SetActive(active);
				return RpcHandlerResult::Ok(std::move(result));
			}

			auto command = CreateScope<SetActiveCommand>(resolved.Resolved.GetUUID(), active);
			const Result<uint64_t> undoIndex = PushCommand(context, std::move(command), CommandSource::Rpc);
			if (undoIndex.IsError()) return RpcHandlerResult::Failed(undoIndex.GetError());

			result["UndoIndex"] = undoIndex.GetValue();
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EntitySetTag(EditorContext& context, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, true);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			const ResolvedSceneContext& target = chosen.GetValue();

			EntityRefResult resolved = ResolveEntityRef(*target.Target, params.at("Entity"));
			if (!resolved.Ok()) return RpcHandlerResult::FailedWith(resolved.Error);

			const Result<std::string> tag = Json::ToString(params.at("Tag"), "Tag");
			if (tag.IsError()) return RpcHandlerResult::Failed(tag.GetError());

			Json::Document result = Json::Document::object();
			if (target.IsPlay())
			{
				resolved.Resolved.GetComponent<TagComponent>().Tag = tag.GetValue();
				return RpcHandlerResult::Ok(std::move(result));
			}

			auto command = CreateScope<SetTagCommand>(resolved.Resolved.GetUUID(), tag.GetValue());
			const Result<uint64_t> undoIndex = PushCommand(context, std::move(command), CommandSource::Rpc);
			if (undoIndex.IsError()) return RpcHandlerResult::Failed(undoIndex.GetError());

			result["UndoIndex"] = undoIndex.GetValue();
			return RpcHandlerResult::Ok(std::move(result));
		}
	} // namespace

	void RegisterEntityCommands(CommandRegistry& registry, EditorLayer& layer)
	{
		(void)layer;
		RpcCommandInfo info;

		info.Method = "entity.create";
		info.Description = "Creates an entity with its components in one undoable step.";
		info.Flags = static_cast<RpcCommandFlags>(
			RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject | RpcCommandFlag::AllowedInAtomicBatch);
		info.ParamsSchema = ParamsSchemaBuilder()
								.String("Name")
								.Add("Parent", Schema::Nullable(Schema::EntityRef()))
								.Integer("SiblingIndex", -1, 100000)
								.String("Tag")
								.Boolean("Active")
								.FreeForm("Components")
								.Add("Context", ContextParamSchema())
								.Build();
		info.Example = Json::Document::object();
		Json::Document components = Json::Document::object();
		Json::Document transform = Json::Document::object();
		transform["Translation"] = Json::Document::array({ 0.0, -0.5, 0.0 });
		components["Transform"] = std::move(transform);
		info.Example["Name"] = "Ground";
		info.Example["Components"] = std::move(components);
		info.ResultSchema = ResultSchemaBuilder()
								.String("ID")
								.String("Path")
								.Add("UndoIndex", Schema::Nullable(Schema::Integer(0, std::numeric_limits<std::int64_t>::max())))
								.Add("Clamped", Schema::List(Schema::String()))
								.Build();
		registry.Register(info, &EntityCreate);

		info = RpcCommandInfo{};
		info.Method = "entity.createMany";
		info.Description = "Creates up to ten thousand entities in one undo entry.";
		info.Flags = static_cast<RpcCommandFlags>(
			RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject | RpcCommandFlag::AllowedInAtomicBatch);
		info.ParamsSchema = ParamsSchemaBuilder()
								.Add("Entities", Schema::ArrayRange(1, 10000, Schema::FreeFormObject()), true)
								.Add("Context", ContextParamSchema())
								.Build();
		info.Example = Json::Document::object();
		info.Example["Entities"] = Json::Document::array();
		info.ResultSchema = ResultSchemaBuilder()
								.Add("IDs", Schema::ArrayRange(0, 10000, Schema::Uuid()))
								.Add("Keys", Schema::FreeFormObject())
								.Add("UndoIndex", Schema::Nullable(Schema::Integer(0, std::numeric_limits<std::int64_t>::max())))
								.Build();
		registry.Register(info, &EntityCreateMany);

		info = RpcCommandInfo{};
		info.Method = "entity.destroy";
		info.Description = "Destroys an entity and its subtree.";
		info.Flags = static_cast<RpcCommandFlags>(
			RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject | RpcCommandFlag::AllowedInAtomicBatch);
		info.ParamsSchema = ParamsSchemaBuilder().Entity("Entity", true).Add("Context", ContextParamSchema()).Build();
		info.Example = Json::Document::object();
		info.Example["Entity"] = Json::Document("Block");
		info.ResultSchema = ResultSchemaBuilder()
								.Integer("Destroyed")
								.Add("UndoIndex", Schema::Nullable(Schema::Integer(0, std::numeric_limits<std::int64_t>::max())))
								.Build();
		registry.Register(info, &EntityDestroy);

		info = RpcCommandInfo{};
		info.Method = "entity.duplicate";
		info.Description = "Copies an entity's subtree Count times.";
		info.Flags = static_cast<RpcCommandFlags>(
			RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject | RpcCommandFlag::AllowedInAtomicBatch);
		info.ParamsSchema = ParamsSchemaBuilder()
								.Entity("Entity", true)
								.Integer("Count", 1, 1000)
								.Vector("Offset", 3)
								.Add("Context", ContextParamSchema())
								.Build();
		info.Example = Json::Document::object();
		info.Example["Entity"] = "c0c0c0c0c0c0c0c2";
		info.Example["Count"] = 2;
		info.ResultSchema = ResultSchemaBuilder()
								.Add("IDs", Schema::ArrayRange(0, 1000, Schema::Uuid()))
								.Add("UndoIndex", Schema::Nullable(Schema::Integer(0, std::numeric_limits<std::int64_t>::max())))
								.Build();
		registry.Register(info, &EntityDuplicate);

		info = RpcCommandInfo{};
		info.Method = "entity.get";
		info.Description = "Reads an entity: its header, its children and every component field.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder()
								.Entity("Entity", true)
								.Add("Components", Schema::List(Schema::String()))
								.Boolean("IncludeWorld")
								.Add("Context", ContextParamSchema())
								.Build();
		info.Example = Json::Document::object();
		info.Example["Entity"] = Json::Document({
			{ "Name", "Board" }
        });
		info.Example["IncludeWorld"] = true;
		// The whole result is one object whose properties come from reflection at run
		// time, so the schema says what every reading of it has in common.
		Json::Document getResult = Json::Document::object();
		getResult["type"] = "object";
		info.ResultSchema = std::move(getResult);
		registry.Register(info, &EntityGet);

		info = RpcCommandInfo{};
		info.Method = "entity.rename";
		info.Description = "Renames an entity, normalised by the Name rules.";
		info.Flags = static_cast<RpcCommandFlags>(
			RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject | RpcCommandFlag::AllowedInAtomicBatch);
		info.ParamsSchema = ParamsSchemaBuilder().Entity("Entity", true).String("Name", true).Add("Context", ContextParamSchema()).Build();
		info.Example = Json::Document::object();
		info.Example["Entity"] = "4f0c2a9b8d7e6f51";
		info.Example["Name"] = "Floor";
		info.ResultSchema = ResultSchemaBuilder()
								.String("Path")
								.Add("UndoIndex", Schema::Nullable(Schema::Integer(0, std::numeric_limits<std::int64_t>::max())))
								.Build();
		registry.Register(info, &EntityRename);

		info = RpcCommandInfo{};
		info.Method = "entity.setParent";
		info.Description = "Reparents an entity, keeping its world pose by default.";
		info.Flags = static_cast<RpcCommandFlags>(
			RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject | RpcCommandFlag::AllowedInAtomicBatch);
		info.ParamsSchema = ParamsSchemaBuilder()
								.Entity("Entity", true)
								.Add("Parent", Schema::Nullable(Schema::EntityRef()), true)
								.Boolean("KeepWorld")
								.Integer("SiblingIndex", -1, 100000)
								.Add("Context", ContextParamSchema())
								.Build();
		info.Example = Json::Document::object();
		info.ResultSchema = ResultSchemaBuilder()
								.String("Path")
								.Add("UndoIndex", Schema::Nullable(Schema::Integer(0, std::numeric_limits<std::int64_t>::max())))
								.Build();
		registry.Register(info, &EntitySetParent);

		info = RpcCommandInfo{};
		info.Method = "entity.setActive";
		info.Description = "Adds or removes an entity's Inactive tag.";
		info.Flags = static_cast<RpcCommandFlags>(
			RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject | RpcCommandFlag::AllowedInAtomicBatch);
		info.ParamsSchema =
			ParamsSchemaBuilder().Entity("Entity", true).Boolean("Active", true).Add("Context", ContextParamSchema()).Build();
		info.Example = Json::Document::object();
		info.Example["Entity"] = "4f0c2a9b8d7e6f51";
		info.Example["Active"] = false;
		info.ResultSchema =
			ResultSchemaBuilder().Add("UndoIndex", Schema::Nullable(Schema::Integer(0, std::numeric_limits<std::int64_t>::max()))).Build();
		registry.Register(info, &EntitySetActive);

		info = RpcCommandInfo{};
		info.Method = "entity.setTag";
		info.Description = "Sets an entity's tag.";
		info.Flags = static_cast<RpcCommandFlags>(
			RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject | RpcCommandFlag::AllowedInAtomicBatch);
		info.ParamsSchema = ParamsSchemaBuilder().Entity("Entity", true).String("Tag", true).Add("Context", ContextParamSchema()).Build();
		info.Example = Json::Document::object();
		info.Example["Entity"] = "4f0c2a9b8d7e6f51";
		info.Example["Tag"] = "Static";
		info.ResultSchema =
			ResultSchemaBuilder().Add("UndoIndex", Schema::Nullable(Schema::Integer(0, std::numeric_limits<std::int64_t>::max()))).Build();
		registry.Register(info, &EntitySetTag);
	}
} // namespace Basalt::Editor
