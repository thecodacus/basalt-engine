// The `scene` RPC commands, Editor/Source/Editor/Rpc/Handlers/SceneCommands.h.

#include "SceneCommands.h"

#include "../../AssetPipeline/EditorAssetManager.h"
#include "../../Commands/CommandUtils.h"
#include "../../Commands/SceneCommands.h"
#include "../../EditorContext.h"
#include "../../EditorLayer.h"
#include "../CommandRegistry.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"
#include "AssetRef.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "EntityRef.h"
#include "SceneContext.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <spdlog/fmt/fmt.h>

#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// Section 11.4.4's `{ Handle, Path }` for the scene the editor holds, from the
		// asset the metadata registry names. A scene that was never saved has handle 0
		// and no path, which is what §11.4.4's nulls are for.
		Json::Document IdentityOf(EditorContext& context, AssetHandle handle)
		{
			Json::Document identity = Json::Document::object();
			identity["Handle"] = handle.IsValid() ? Json::Document(AssetHandleToString(handle)) : Json::Document();

			std::string path;
			const AssetMetadata* metadata = context.GetAssetManager() != nullptr ? context.GetAssetManager()->GetMetadata(handle) : nullptr;
			if (metadata != nullptr)
			{
				path = metadata->Path;
			}
			else if (handle == context.GetEditSceneHandle())
			{
				path = FileSystem::ToUtf8(context.GetEditScenePath());
			}
			identity["Path"] = path.empty() ? Json::Document() : Json::Document(path);
			return identity;
		}

		// Section 5.1.2's three values as section 11.4.4's `Settings` object: a null
		// means the project's value applies, so only what the scene overrides is
		// present (Scene.h's SettingsToJson says the same of the scene file).
		Json::Document SettingsJson(const Scene& scene)
		{
			const Json::Document values = SettingsToJson(scene.GetSettings());
			Json::Document settings = Json::Document::object();
			settings["Gravity"] = Json::FindMember(values, "Gravity") != nullptr ? values["Gravity"] : Json::Document();
			settings["AmbientColor"] = Json::FromVec3(scene.GetSettings().AmbientColor);
			settings["FixedDeltaTime"] = scene.GetSettings().FixedDeltaTime.has_value() ? values["FixedDeltaTime"] : Json::Document();
			return settings;
		}

		// An integer parameter, or the default the section's table gives. The schema has
		// already checked the range and the type, so this only fills in what was absent.
		std::int64_t IntParam(const Json::Document& params, const char* name, std::int64_t fallback)
		{
			const Json::Document* value = Json::FindMember(params, name);
			return value != nullptr && value->is_number_integer() ? value->get<std::int64_t>() : fallback;
		}

		// A boolean parameter, or the default.
		bool BoolParam(const Json::Document& params, const char* name, bool fallback)
		{
			const Json::Document* value = Json::FindMember(params, name);
			return value != nullptr && value->is_boolean() ? value->get<bool>() : fallback;
		}

		// A string parameter, or the empty string.
		std::string StringParam(const Json::Document& params, const char* name)
		{
			const Json::Document* value = Json::FindMember(params, name);
			return value != nullptr && value->is_string() ? value->get<std::string>() : std::string();
		}

		// --- scene.new / scene.open / scene.save ---

		RpcHandlerResult SceneNew(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			const std::string path = params.at("Path").get<std::string>();
			const bool overwrite = BoolParam(params, "Overwrite", false);
			const bool open = BoolParam(params, "Open", true);
			const bool force = BoolParam(params, "Force", false);

			const SceneTemplate sceneTemplate =
				StringParam(params, "Template") == "Empty" ? SceneTemplate::Empty : SceneTemplate::Default3D;

			const Result<AssetHandle> created = layer.NewScene(path, sceneTemplate, open, overwrite, force);
			if (created.IsError()) return RpcHandlerResult::Failed(created.GetError());

			Json::Document result = IdentityOf(context, created.GetValue());
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult SceneOpen(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const std::string reference = params.at("Scene").get<std::string>();
			const Result<AssetHandle> resolved = ResolveAssetRef(*assets, reference, "Scene");
			if (resolved.IsError()) return RpcHandlerResult::Failed(resolved.GetError());

			// Section 11.3.3: a reference of the wrong type is a ValidationFailed. The
			// layer would have opened the handle regardless of what it held.
			const AssetMetadata* metadata = assets->GetMetadata(resolved.GetValue());
			if (metadata == nullptr || metadata->Type != AssetType::Scene)
			{
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "'{}' is not a scene asset", reference));
			}

			const bool force = BoolParam(params, "Force", false);
			const Result<void> opened = layer.OpenScene(resolved.GetValue(), force);
			if (opened.IsError()) return RpcHandlerResult::Failed(opened.GetError());

			const Scene* scene = context.GetEditScene();
			Json::Document result = IdentityOf(context, context.GetEditSceneHandle());
			result["EntityCount"] = static_cast<std::int64_t>(scene != nullptr ? scene->GetEntityCount() : 0u);
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult SceneSave(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			const std::string saveAs = StringParam(params, "Path");
			const bool overwrite = BoolParam(params, "Overwrite", false);

			const Result<AssetHandle> saved = layer.SaveScene(saveAs, overwrite);
			if (saved.IsError()) return RpcHandlerResult::Failed(saved.GetError());

			return RpcHandlerResult::Ok(IdentityOf(context, saved.GetValue()));
		}

		// --- scene.info ---

		RpcHandlerResult SceneInfo(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, false);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());

			const Scene& scene = *chosen.GetValue().Target;
			Json::Document result = IdentityOf(context, context.GetEditSceneHandle());
			result["Name"] = scene.GetName();
			result["EntityCount"] = static_cast<std::int64_t>(scene.GetEntityCount());
			// The dirty flag is the undo stack's, so it describes the scene being edited
			// whichever context was asked for: the play scene is a copy and has no save
			// point of its own (10-Editor.md section 10.5.2 step 4).
			result["Dirty"] = context.GetUndoStack().IsDirty();
			result["Settings"] = SettingsJson(scene);
			return RpcHandlerResult::Ok(std::move(result));
		}

		// --- scene.setSettings ---

		RpcHandlerResult SceneSetSettings(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(context, params, true);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());

			const Json::Document& patch = params.at("Patch");
			// The merge patch applies to the scene's own overrides, so a key the patch
			// does not mention keeps the value the scene already had and a null clears
			// an override (§11.4.4).
			const Result<Json::Document> merged = Json::MergePatch(SettingsToJson(chosen.GetValue().Target->GetSettings()), patch);
			if (merged.IsError()) return RpcHandlerResult::Failed(merged.GetError());
			SceneSettings settings;
			if (Result<void> decoded = SettingsFromJson(merged.GetValue(), settings); decoded.IsError())
			{
				return RpcHandlerResult::Failed(decoded.GetError());
			}

			Json::Document result = Json::Document::object();
			result["UndoIndex"] = Schema::Nullable(Schema::Integer(0, std::numeric_limits<std::int64_t>::max()));

			if (chosen.GetValue().IsPlay())
			{
				// Section 11.3.4: a write to play mode is applied with runtime semantics
				// and is not undoable.
				chosen.GetValue().Target->SetSettings(settings);
				return RpcHandlerResult::Ok(std::move(result));
			}

			auto command = CreateScope<SetSceneSettingsCommand>(settings);
			const Result<uint64_t> index = PushCommand(context, std::move(command), CommandSource::Rpc);
			if (index.IsError()) return RpcHandlerResult::Failed(index.GetError());

			result["UndoIndex"] = static_cast<std::int64_t>(index.GetValue());
			return RpcHandlerResult::Ok(std::move(result));
		}

		// --- scene.tree / scene.query / scene.dump ---

		// The component names an entity holds, in registration order, without the
		// entries of the entity's own header (section 5.2.7): ID, Name and
		// Relationship are on every entity and Inactive is the `Active` key, so
		// listing them would say nothing the node does not already say.
		std::vector<std::string> ComponentNamesOf(Entity entity)
		{
			std::vector<std::string> names;
			for (const ComponentDescriptor& descriptor : ComponentRegistry::GetAll())
			{
				const bool internal = (descriptor.Flags & ComponentFlags::Internal) != ComponentFlags::None ||
					(descriptor.Flags & ComponentFlags::RuntimeOnly) != ComponentFlags::None;
				if (internal || SceneSerializer::IsEntityLevelComponent(descriptor.Name)) continue;
				if (descriptor.Has(entity)) names.emplace_back(descriptor.Name);
			}
			return names;
		}

		Json::Document NodeOf(Entity entity, int32_t depth, int32_t maxDepth, bool includeComponents)
		{
			Json::Document node = Json::Document::object();
			node["ID"] = entity.GetUUID().ToString();
			node["Name"] = entity.GetName();
			node["Active"] = entity.IsActiveSelf();
			node["Tag"] = entity.HasComponent<TagComponent>() ? entity.GetComponent<TagComponent>().Tag : std::string();
			if (includeComponents)
			{
				Json::Document components = Json::Document::array();
				for (const std::string& name : ComponentNamesOf(entity))
					components.push_back(name);
				node["Components"] = std::move(components);
			}

			const std::vector<Entity> children = entity.GetChildren();
			// Section 11.4.4: children beyond `Depth` are omitted and the node says how
			// many it has instead, so a truncated tree is still countable. A node with no
			// children says so with an empty array, which is what the section's example
			// shows and what "ChildCount: 0" would only restate.
			if (!children.empty() && depth >= maxDepth)
			{
				node["ChildCount"] = static_cast<std::int64_t>(children.size());
				return node;
			}

			Json::Document list = Json::Document::array();
			for (const Entity& child : children)
				list.push_back(NodeOf(child, depth + 1, maxDepth, includeComponents));
			node["Children"] = std::move(list);
			return node;
		}

		RpcHandlerResult SceneTree(EditorLayer& layer, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(layer.GetContext(), params, false);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());

			const int32_t maxDepth = static_cast<int32_t>(IntParam(params, "Depth", 64));
			const bool includeComponents = BoolParam(params, "IncludeComponents", true);

			Json::Document entities = Json::Document::array();
			if (const Json::Document* root = Json::FindMember(params, "Root"))
			{
				const EntityRefResult resolved = ResolveEntityRef(*chosen.GetValue().Target, *root);
				if (!resolved.Ok()) return RpcHandlerResult::FailedWith(resolved.Error);
				entities.push_back(NodeOf(resolved.Resolved, 1, maxDepth, includeComponents));
			}
			else
			{
				for (UUID uuid : chosen.GetValue().Target->GetRootEntities())
				{
					const Entity treeRoot = chosen.GetValue().Target->FindEntityByUUID(uuid);
					if (treeRoot.IsValid()) entities.push_back(NodeOf(treeRoot, 1, maxDepth, includeComponents));
				}
			}

			Json::Document result = Json::Document::object();
			result["Entities"] = std::move(entities);
			return RpcHandlerResult::Ok(std::move(result));
		}

		// Section 11.4.4's `NameGlob`: `*` and `?`, case-sensitive. Written here rather
		// than borrowed from the file system, because a path glob is case-insensitive on
		// some platforms and a name glob is not allowed to be.
		bool MatchGlob(std::string_view pattern, std::string_view text)
		{
			if (pattern.empty()) return text.empty();
			if (pattern[0] == '*')
			{
				// `*` matches any number of characters, so it is tried at every position.
				for (size_t index = 0; index <= text.size(); ++index)
				{
					if (MatchGlob(pattern.substr(1), text.substr(index))) return true;
				}
				return false;
			}
			if (text.empty()) return false;
			if (pattern[0] != '?' && pattern[0] != text[0]) return false;
			return MatchGlob(pattern.substr(1), text.substr(1));
		}

		RpcHandlerResult SceneQuery(EditorLayer& layer, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(layer.GetContext(), params, false);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			Scene& scene = *chosen.GetValue().Target;

			const size_t limit = static_cast<size_t>(IntParam(params, "Limit", 1000));

			// The component filters are name lookups, so an unknown name is a mistake
			// the caller can fix rather than a filter that matches nothing.
			std::vector<const ComponentDescriptor*> with;
			std::vector<const ComponentDescriptor*> without;
			for (const char* key : { "With", "Without" })
			{
				const Json::Document* list = Json::FindMember(params, key);
				if (list == nullptr) continue;
				auto& target = std::string(key) == "With" ? with : without;
				for (const Json::Document& entry : *list)
				{
					const Result<std::string> name = Json::ToString(entry, key);
					if (name.IsError()) return RpcHandlerResult::Failed(name.GetError());
					const ComponentDescriptor* descriptor = ComponentRegistry::FindByName(name.GetValue());
					if (descriptor == nullptr)
					{
						return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "'{}' is not a component", name.GetValue()));
					}
					target.push_back(descriptor);
				}
			}

			const std::string tag = StringParam(params, "Tag");
			const std::string nameGlob = StringParam(params, "NameGlob");
			const bool activeOnly = BoolParam(params, "ActiveOnly", false);

			// `Under` narrows to a subtree, descendants only: the root itself is not a
			// descendant of itself (section 5.3.1).
			std::vector<Entity> candidates;
			if (const Json::Document* under = Json::FindMember(params, "Under"))
			{
				const EntityRefResult resolved = ResolveEntityRef(scene, *under);
				if (!resolved.Ok()) return RpcHandlerResult::FailedWith(resolved.Error);
				std::vector<Entity> subtree;
				SceneSerializer::CollectSubtree(resolved.Resolved, subtree);
				for (size_t index = 1; index < subtree.size(); ++index)
					candidates.push_back(subtree[index]);
			}
			else
			{
				candidates = scene.GetEntitiesInCreationOrder();
			}

			Json::Document matches = Json::Document::array();
			size_t total = 0;
			for (Entity entity : candidates)
			{
				if (!entity.IsValid()) continue;
				bool accepted = true;
				for (const ComponentDescriptor* descriptor : with)
				{
					if (!descriptor->Has(entity))
					{
						accepted = false;
						break;
					}
				}
				if (accepted)
				{
					for (const ComponentDescriptor* descriptor : without)
					{
						if (descriptor->Has(entity))
						{
							accepted = false;
							break;
						}
					}
				}
				if (accepted && !tag.empty())
					accepted = entity.HasComponent<TagComponent>() && entity.GetComponent<TagComponent>().Tag == tag;
				if (accepted && !nameGlob.empty()) accepted = MatchGlob(nameGlob, entity.GetName());
				if (accepted && activeOnly) accepted = entity.IsActive();
				if (!accepted) continue;

				++total;
				// Total counts every match; Truncated says the list stopped early, so an
				// agent that asked for two knows there were thirty-seven.
				if (matches.size() < limit)
				{
					Json::Document entry = Json::Document::object();
					entry["ID"] = entity.GetUUID().ToString();
					entry["Name"] = entity.GetName();
					entry["Path"] = EntityPathOf(entity);
					matches.push_back(std::move(entry));
				}
			}

			Json::Document result = Json::Document::object();
			result["Entities"] = std::move(matches);
			result["Total"] = static_cast<std::int64_t>(total);
			result["Truncated"] = total > limit;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult SceneDump(EditorLayer& layer, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(layer.GetContext(), params, false);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());
			Scene& scene = *chosen.GetValue().Target;

			const bool includeChildren = BoolParam(params, "IncludeChildren", true);

			Json::Document entities = Json::Document::array();
			const Json::Document* requested = Json::FindMember(params, "Entities");
			if (requested == nullptr)
			{
				for (UUID uuid : scene.GetRootEntities())
				{
					const Entity root = scene.FindEntityByUUID(uuid);
					if (!root.IsValid()) continue;
					if (includeChildren)
					{
						for (Json::Document& entry : SceneSerializer::SerializeEntities(scene, root))
							entities.push_back(entry);
					}
					else
					{
						entities.push_back(SceneSerializer::SerializeEntity(scene, root));
					}
				}
			}
			else
			{
				for (const Json::Document& reference : *requested)
				{
					const EntityRefResult resolved = ResolveEntityRef(scene, reference);
					if (!resolved.Ok()) return RpcHandlerResult::FailedWith(resolved.Error);
					if (includeChildren)
					{
						for (Json::Document& entry : SceneSerializer::SerializeEntities(scene, resolved.Resolved))
							entities.push_back(entry);
					}
					else
					{
						entities.push_back(SceneSerializer::SerializeEntity(scene, resolved.Resolved));
					}
				}
			}

			// Section 11.4.4: the scene JSON exactly as section 5.5 describes it, with
			// only the requested entities. The header keys are the scene's, not the
			// subset's -- a dump of one entity of a scene named "Main" is still a scene
			// document of "Main".
			Json::Document document = Json::Document::object();
			document["Format"] = "Scene";
			document["Version"] = SceneSerializer::CurrentVersion;
			document["Name"] = scene.GetName();
			document["Settings"] = SettingsToJson(scene.GetSettings());
			document["Entities"] = std::move(entities);

			Json::Document result = Json::Document::object();
			result["Scene"] = std::move(document);
			return RpcHandlerResult::Ok(std::move(result));
		}

		// --- scene.raycast ---

		// Section 11.4.4's Edit branch: the triangles of every active Mesh entity, after
		// an AABB pre-test. One entity's mesh, in the entity's local space, against the
		// ray transformed into that space -- one matrix inverse per entity instead of
		// one transform per vertex.
		struct RayHit
		{
			// `Target` rather than `Entity`: a member of that name inside namespace
			// Basalt::Editor changes what the name means for everything after it.
			Entity Target;
			float Distance = 0.0f;
			glm::vec3 Point{ 0.0f };
			glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
		};

		// Where the ray meets one triangle, or -1. The barycentric form of
		// Möller-Trumbore; `epsilon` keeps a ray that grazes a surface from hitting it
		// twice at the same distance.
		float RayTriangle(const glm::vec3& origin, const glm::vec3& direction, const glm::vec3& a, const glm::vec3& b, const glm::vec3& c)
		{
			const glm::vec3 edge1 = b - a;
			const glm::vec3 edge2 = c - a;
			const glm::vec3 perp = glm::cross(direction, edge2);
			const float determinant = glm::dot(edge1, perp);
			if (std::abs(determinant) < 1e-8f) return -1.0f; // parallel

			const glm::vec3 offset = origin - a;
			const float u = glm::dot(offset, perp) / determinant;
			if (u < 0.0f || u > 1.0f) return -1.0f;

			const glm::vec3 cross = glm::cross(offset, edge1);
			const float v = glm::dot(direction, cross) / determinant;
			if (v < 0.0f || u + v > 1.0f) return -1.0f;

			const float distance = glm::dot(edge2, cross) / determinant;
			return distance > 1e-6f ? distance : -1.0f;
		}

		RpcHandlerResult SceneRaycast(EditorLayer& layer, const Json::Document& params)
		{
			const Result<ResolvedSceneContext> chosen = ResolveSceneContext(layer.GetContext(), params, false);
			if (chosen.IsError()) return RpcHandlerResult::Failed(chosen.GetError());

			const Result<glm::vec3> originValue = Json::ToVec3(params.at("Origin"), "Origin");
			const Result<glm::vec3> directionValue = Json::ToVec3(params.at("Direction"), "Direction");
			if (originValue.IsError() || directionValue.IsError())
			{
				return RpcHandlerResult::Failed(originValue.IsError() ? originValue.GetError() : directionValue.GetError());
			}
			const glm::vec3 origin = originValue.GetValue();
			// Section 11.4.4: a non-zero direction and a positive distance. Both are
			// read before any normalisation, because a zero direction normalises to
			// noise and 0 is inside a `minimum: 0` range the dialect cannot exclude.
			const float rawLength = glm::length(directionValue.GetValue());
			if (rawLength <= 0.0f) return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "Direction must not be zero"));
			const float maxDistance = params.contains("MaxDistance") ? params.at("MaxDistance").get<float>() : 1000.0f;
			if (maxDistance <= 0.0f)
			{
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "MaxDistance must be greater than zero"));
			}
			const glm::vec3 direction = directionValue.GetValue() / rawLength;

			Json::Document result = Json::Document::object();
			result["Hit"] = false;

			if (chosen.GetValue().IsPlay())
			{
				// Section 11.4.4's Play branch goes through the physics subsystem's
				// raycast, which asks the colliders. That subsystem does not exist yet,
				// and answering with the meshes instead would tell an agent about surfaces
				// a body would pass straight through.
				return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState,
					"scene.raycast in Play needs the physics subsystem, which this build does not have; use Context Edit"));
			}

			EditorAssetManager* assets = layer.GetContext().GetAssetManager();
			Scene& scene = *chosen.GetValue().Target;

			RayHit best;
			bool found = false;
			for (Entity entity : scene.GetEntitiesInCreationOrder())
			{
				if (!entity.IsValid() || !entity.IsActive() || !entity.HasComponent<MeshComponent>()) continue;
				const UUID meshID = entity.GetComponent<MeshComponent>().Mesh;
				if (assets == nullptr || !meshID.IsValid()) continue;
				const Ref<Mesh> mesh = assets->GetAsset<Mesh>(meshID);
				if (mesh == nullptr) continue;

				const glm::mat4 world = scene.GetWorldTransform(entity);
				const glm::mat4 local = glm::inverse(world);
				const glm::vec3 localOrigin = glm::vec3(local * glm::vec4(origin, 1.0f));
				const glm::vec3 localDirection = glm::normalize(glm::vec3(local * glm::vec4(direction, 0.0f)));

				// The AABB pre-test, in the entity's own space: a mesh whose box the ray
				// misses has no triangle to test.
				const AABB& bounds = mesh->GetBounds();
				const glm::vec3 low = glm::min(bounds.Min, bounds.Max);
				const glm::vec3 high = glm::max(bounds.Min, bounds.Max);
				glm::vec3 entry{ -std::numeric_limits<float>::max() };
				glm::vec3 exit{ std::numeric_limits<float>::max() };
				bool inside = true;
				// An `int` axis, because a glm vector is indexed by a signed type.
				for (int axis = 0; axis < 3; ++axis)
				{
					if (std::abs(localDirection[axis]) < 1e-8f)
					{
						inside = inside && localOrigin[axis] >= low[axis] && localOrigin[axis] <= high[axis];
						continue;
					}
					const float first = (low[axis] - localOrigin[axis]) / localDirection[axis];
					const float second = (high[axis] - localOrigin[axis]) / localDirection[axis];
					entry[axis] = std::min(first, second);
					exit[axis] = std::max(first, second);
				}
				const float nearHit = std::max({ entry.x, entry.y, entry.z });
				const float farHit = std::min({ exit.x, exit.y, exit.z });
				if (!inside && (nearHit > farHit || farHit < 0.0f || nearHit > maxDistance)) continue;

				const std::vector<glm::vec3>& positions = mesh->GetPositions();
				const std::vector<uint32_t>& indices = mesh->GetIndices();
				for (const Submesh& submesh : mesh->GetSubmeshes())
				{
					for (uint32_t index = submesh.IndexOffset; index + 2 < submesh.IndexOffset + submesh.IndexCount; index += 3)
					{
						const glm::vec3 a = positions[indices[index]];
						const glm::vec3 b = positions[indices[index + 1]];
						const glm::vec3 c = positions[indices[index + 2]];
						const float distance = RayTriangle(localOrigin, localDirection, a, b, c);
						if (distance < 0.0f || distance > maxDistance) continue;
						if (found && distance >= best.Distance) continue;

						// The normal comes from the mesh's own attribute stream when it
						// has one, and from the triangle otherwise.
						glm::vec3 normal = glm::normalize(glm::cross(b - a, c - a));
						if (index < indices.size())
						{
							const std::vector<VertexAttributes>& attributes = mesh->GetAttributes();
							if (!attributes.empty() && indices[index] < attributes.size())
							{
								const glm::vec3 localNormal = glm::normalize(glm::mat3(local) * attributes[indices[index]].Normal);
								if (glm::length(localNormal) > 0.5f) normal = localNormal;
							}
						}

						found = true;
						best.Target = entity;
						best.Distance = distance;
						best.Normal = glm::normalize(glm::mat3(world) * normal);
						best.Point = origin + direction * distance;
					}
				}
			}

			if (found)
			{
				result["Hit"] = true;
				result["Entity"] = best.Target.GetUUID().ToString();
				result["Point"] = Json::FromVec3(best.Point);
				result["Normal"] = Json::FromVec3(best.Normal);
				result["Distance"] = Json::FromFloat(best.Distance);
			}
			else
			{
				result["Entity"] = Json::Document();
				result["Point"] = Json::Document();
				result["Normal"] = Json::Document();
				result["Distance"] = Json::Document();
			}
			return RpcHandlerResult::Ok(std::move(result));
		}

		// --- scene.recoverAutosave ---

		RpcHandlerResult SceneRecoverAutosave(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			const std::string reference = params.at("Scene").get<std::string>();
			const bool discard = BoolParam(params, "Discard", false);
			const bool force = BoolParam(params, "Force", false);

			// Section 11.4.4: one of project.info.RecoverableAutosaves, which are keyed
			// by assets-relative scene path or "untitled" for a scene never saved.
			std::string scenePath = reference;
			if (reference != "untitled")
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (assets == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));
				const Result<AssetHandle> resolved = ResolveAssetRef(*assets, reference, "Scene");
				if (resolved.IsError()) return RpcHandlerResult::Failed(resolved.GetError());
				const AssetMetadata* metadata = assets->GetMetadata(resolved.GetValue());
				if (metadata == nullptr)
				{
					return RpcHandlerResult::Failed(MakeError(ErrorCode::NotFound, "'{}' is not in the project", reference));
				}
				scenePath = metadata->Path;
			}

			bool recoverable = false;
			for (const AutosaveRecord& record : layer.RecoverableAutosaves())
			{
				if (record.ScenePath == scenePath)
				{
					recoverable = true;
					break;
				}
			}
			if (!recoverable)
			{
				return RpcHandlerResult::Failed(MakeError(ErrorCode::NotFound, "'{}' has no autosave from an earlier session", scenePath));
			}

			// Section 10.6.2's windowed prompt has no agent to ask, so Force is the
			// answer and the RPC says so rather than quietly discarding work.
			if (context.GetUndoStack().IsDirty() && !force)
			{
				return RpcHandlerResult::Failed(
					MakeError(ErrorCode::InvalidState, "the open scene has unsaved changes; pass Force to discard them"));
			}

			if (discard)
			{
				layer.DiscardAutosave(scenePath);
				Json::Document result = Json::Document::object();
				result["Recovered"] = false;
				result["Path"] = Json::Document();
				return RpcHandlerResult::Ok(std::move(result));
			}

			const Result<void> recovered = layer.RecoverAutosave(scenePath);
			if (recovered.IsError()) return RpcHandlerResult::Failed(recovered.GetError());

			Json::Document result = Json::Document::object();
			result["Recovered"] = true;
			result["Path"] = scenePath == "untitled" ? Json::Document() : Json::Document(scenePath);
			return RpcHandlerResult::Ok(std::move(result));
		}
	} // namespace

	void RegisterSceneCommands(CommandRegistry& registry, EditorLayer& layer)
	{
		RpcCommandInfo info;
		info.Method = "scene.new";
		info.Description = "Writes a new scene file from a template and optionally opens it.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::Mutating | RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder()
								.AssetsPath("Path", true)
								.Enum("Template", { "Empty", "Default3D" })
								.Boolean("Open")
								.Boolean("Overwrite")
								.Boolean("Force")
								.Build();
		info.Example = Json::Document::object();
		info.Example["Path"] = "Scenes/GameOver.scene";
		info.Example["Template"] = "Empty";
		info.Example["Open"] = false;
		info.ResultSchema = ResultSchemaBuilder().String("Handle").String("Path").Build();
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return SceneNew(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "scene.open";
		info.Description = "Opens a scene, clearing the selection and the undo stack.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::Mutating | RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder().Asset("Scene", true).Boolean("Force").Build();
		info.Example = Json::Document::object();
		info.Example["Scene"] = "Scenes/Main.scene";
		info.ResultSchema = ResultSchemaBuilder().String("Handle").String("Path").Integer("EntityCount").Build();
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return SceneOpen(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "scene.save";
		info.Description = "Writes the open scene, or saves it under a new path.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::Mutating | RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder().AssetsPath("Path").Boolean("Overwrite").Build();
		info.Example = Json::Document::object();
		info.ResultSchema = ResultSchemaBuilder().String("Handle").String("Path").Build();
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return SceneSave(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "scene.info";
		info.Description = "The open scene: its file, its entity count, whether it is dirty and its settings.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder().Add("Context", ContextParamSchema()).Build();
		info.Example = Json::Document::object();
		Json::Document settingsResult = Json::Document::object();
		settingsResult["properties"] = Json::Document::object();
		settingsResult["properties"]["Gravity"] = Schema::Nullable(Schema::Vector(3));
		settingsResult["properties"]["AmbientColor"] = Schema::Color();
		settingsResult["properties"]["FixedDeltaTime"] = Schema::Nullable(Schema::Number(0.0, 1.0));
		Json::Document settingsObject = Json::Document::object();
		settingsObject["type"] = "object";
		settingsObject["properties"] = std::move(settingsResult["properties"]);
		Json::Document infoResult = Json::Document::object();
		infoResult["type"] = "object";
		infoResult["properties"] = Json::Document::object();
		infoResult["properties"]["Handle"] = Schema::Nullable(Schema::Uuid());
		infoResult["properties"]["Path"] = Schema::Nullable(Schema::String());
		infoResult["properties"]["Name"] = Schema::String();
		infoResult["properties"]["EntityCount"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
		infoResult["properties"]["Dirty"] = Schema::Boolean();
		infoResult["properties"]["Settings"] = std::move(settingsObject);
		info.ResultSchema = std::move(infoResult);
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return SceneInfo(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "scene.setSettings";
		info.Description = "Merge-patches the scene's settings: gravity, ambient colour and fixed step.";
		info.Flags = static_cast<RpcCommandFlags>(
			RpcCommandFlag::Mutating | RpcCommandFlag::Undoable | RpcCommandFlag::RequiresProject | RpcCommandFlag::AllowedInAtomicBatch);
		info.ParamsSchema = ParamsSchemaBuilder().FreeForm("Patch", true).Add("Context", ContextParamSchema()).Build();
		info.Example = Json::Document::object();
		Json::Document patchExample = Json::Document::object();
		patchExample["Gravity"] = Json::Document({ 0.0, -20.0, 0.0 });
		info.Example["Patch"] = std::move(patchExample);
		info.ResultSchema =
			ResultSchemaBuilder().Add("UndoIndex", Schema::Nullable(Schema::Integer(0, std::numeric_limits<std::int64_t>::max()))).Build();
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return SceneSetSettings(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "scene.tree";
		info.Description = "The scene's entity hierarchy, down to a depth, with component names.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder()
								.Entity("Root")
								.Integer("Depth", 1, 64)
								.Boolean("IncludeComponents")
								.Add("Context", ContextParamSchema())
								.Build();
		info.Example = Json::Document::object();
		info.Example["Depth"] = 2;
		Json::Document treeResult = Json::Document::object();
		treeResult["type"] = "object";
		treeResult["properties"] = Json::Document::object();
		treeResult["properties"]["Entities"] = Schema::List(Schema::FreeFormObject());
		info.ResultSchema = std::move(treeResult);
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return SceneTree(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "scene.query";
		info.Description = "The entities of a scene that match a filter, in pre-order.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder()
								.Add("With", Schema::List(Schema::String()))
								.Add("Without", Schema::List(Schema::String()))
								.String("Tag")
								.String("NameGlob")
								.Entity("Under")
								.Boolean("ActiveOnly")
								.Integer("Limit", 1, 100000)
								.Add("Context", ContextParamSchema())
								.Build();
		info.Example = Json::Document::object();
		info.Example["Tag"] = "Block";
		info.Example["Limit"] = 2;
		Json::Document queryResult = Json::Document::object();
		queryResult["type"] = "object";
		queryResult["properties"] = Json::Document::object();
		queryResult["properties"]["Entities"] = Schema::List(Schema::FreeFormObject());
		queryResult["properties"]["Total"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
		queryResult["properties"]["Truncated"] = Schema::Boolean();
		info.ResultSchema = std::move(queryResult);
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return SceneQuery(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "scene.dump";
		info.Description = "The scene document as the file holds it, for some entities or all of them.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder()
								.Add("Entities", Schema::List(Schema::EntityRef()))
								.Boolean("IncludeChildren")
								.Add("Context", ContextParamSchema())
								.Build();
		info.Example = Json::Document::object();
		Json::Document dumpEntity = Json::Document::object();
		dumpEntity["Name"] = "Main Camera";
		info.Example["Entities"] = Json::Document::array({ dumpEntity });
		Json::Document dumpResult = Json::Document::object();
		dumpResult["type"] = "object";
		dumpResult["properties"] = Json::Document::object();
		dumpResult["properties"]["Scene"] = Schema::FreeFormObject();
		info.ResultSchema = std::move(dumpResult);
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return SceneDump(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "scene.raycast";
		info.Description = "A ray against the meshes of a scene, from the origin along a direction.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder()
								.Vector("Origin", 3, true)
								.Vector("Direction", 3, true)
								.Number("MaxDistance", 0.0, 100000.0)
								.Add("Context", ContextParamSchema())
								.Build();
		info.Example = Json::Document::object();
		info.Example["Origin"] = Json::Document({ 0.0, 10.0, 0.0 });
		info.Example["Direction"] = Json::Document({ 0.0, -1.0, 0.0 });
		Json::Document raycastResult = Json::Document::object();
		raycastResult["type"] = "object";
		raycastResult["properties"] = Json::Document::object();
		raycastResult["properties"]["Hit"] = Schema::Boolean();
		raycastResult["properties"]["Entity"] = Schema::Nullable(Schema::Uuid());
		raycastResult["properties"]["Point"] = Schema::Nullable(Schema::Vector(3));
		raycastResult["properties"]["Normal"] = Schema::Nullable(Schema::Vector(3));
		raycastResult["properties"]["Distance"] = Schema::Nullable(Schema::Number(0.0, 100000.0));
		info.ResultSchema = std::move(raycastResult);
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return SceneRaycast(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "scene.recoverAutosave";
		info.Description = "Recovers an autosave from an earlier session, or deletes it.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::Mutating | RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder().String("Scene", true).Boolean("Discard").Boolean("Force").Build();
		info.Example = Json::Document::object();
		info.Example["Scene"] = "Scenes/Main.scene";
		Json::Document recoverResult = Json::Document::object();
		recoverResult["type"] = "object";
		recoverResult["properties"] = Json::Document::object();
		recoverResult["properties"]["Recovered"] = Schema::Boolean();
		recoverResult["properties"]["Path"] = Schema::Nullable(Schema::String());
		info.ResultSchema = std::move(recoverResult);
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return SceneRecoverAutosave(layer, params); });
	}
} // namespace Basalt::Editor
