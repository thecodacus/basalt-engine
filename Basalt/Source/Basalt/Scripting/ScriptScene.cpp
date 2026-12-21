// The `Scene` module, docs/design/09-Scripting.md section 9.6.8.

#include "ScriptScene.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/EulerAngles.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptApiBinding.h"
#include "ScriptAssets.h"
#include "ScriptEngine.h"
#include "ScriptEntity.h"
#include "ScriptValueTypes.h"

#include <glm/glm.hpp>
#include <lauxlib.h>
#include <lua.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Scripting
{
	namespace
	{
		// The session this file's callables serve (ScriptAssets.cpp).
		const ScriptApiRegistry* g_Registry = nullptr;
		ScriptEngine* g_Engine = nullptr;

		// The scene being driven, or null before `OnSceneStart` and after
		// `OnSceneStop`.
		[[nodiscard]] Scene* SceneOf()
		{
			return g_Engine != nullptr ? g_Engine->GetActiveScene() : nullptr;
		}

		// Every function here needs one, so the check is in one place. Callers still
		// test the result: `ScriptRaise` unwinds the Lua stack, and neither compiler
		// nor static analyser knows that.
		[[nodiscard]] Scene* RequireScene(lua_State* state)
		{
			Scene* const scene = SceneOf();
			if (scene == nullptr) ScriptRaise(state, "Scene: there is no scene running");
			return scene;
		}

		[[nodiscard]] bool ReadTextArgument(lua_State* state, int index, const char* function, std::string_view& out)
		{
			if (lua_type(state, index) != LUA_TSTRING)
			{
				ScriptRaise(state, "%s: argument %d must be a string, got %s", function, index, ScriptTypeName(state, index).c_str());
			}
			std::size_t length = 0;
			const char* const text = lua_tolstring(state, index, &length);
			out = std::string_view(text, length);
			return true;
		}

		void PushEntityResult(lua_State* state, const Entity& entity)
		{
			if (!entity.IsValid())
			{
				lua_pushnil(state);
				return;
			}
			// Section 9.5.3: an `Entity` names the entity by UUID, so the value carries
			// the live lookup rather than the handle a script could hold past a
			// destroy.
			PushEntity(state, entity.GetScene(), entity.GetHandle(), entity.GetUUID(), entity.GetName());
		}

		int LuaCreateEntity(lua_State* state)
		{
			Scene* const scene = RequireScene(state);
			if (scene == nullptr) return 0;

			std::string name = "Entity";
			if (!lua_isnoneornil(state, 1))
			{
				std::string_view given;
				if (!ReadTextArgument(state, 1, "Scene.CreateEntity", given)) return 0;
				name = std::string(given);
			}

			Entity parent;
			if (!lua_isnoneornil(state, 2))
			{
				parent = ReadEntity(state, 2, "Scene.CreateEntity");
				// A parent from another scene would put the entity where the frame
				// does not look for it (5.7.1 asserts this from the C++ side).
				if (!parent.IsValid())
				{
					ScriptRaise(state, "Scene.CreateEntity: the parent is not a live entity");
				}
			}

			// Section 9.6.8: a `Transform` at the identity, local to `parent`.
			PushEntityResult(state, scene->CreateEntity(name, parent));
			return 1;
		}

		// Section 9.6.8's `position` and `rotation` are world space, while
		// Scene::PrefabSpawnParams is local to the new parent, so a caller that names a
		// parent gets the world pose converted rather than silently mis-placed.
		void ReadWorldVec3(lua_State* state, int index, const char* function, glm::vec3& out)
		{
			std::string name;
			std::vector<float> components;
			if (!ReadScriptValue(state, index, name, components) || name != "Vec3" || components.size() != 3)
			{
				ScriptRaise(state, "%s: expects a Vec3, got %s", function, ScriptTypeName(state, index).c_str());
			}
			out = glm::vec3{ components[0], components[1], components[2] };
		}

		void ReadWorldQuat(lua_State* state, int index, const char* function, glm::quat& out)
		{
			std::string name;
			std::vector<float> components;
			if (!ReadScriptValue(state, index, name, components) || name != "Quat" || components.size() != 4)
			{
				ScriptRaise(state, "%s: expects a Quat, got %s", function, ScriptTypeName(state, index).c_str());
			}
			// The declaration order is x, y, z, w; `glm::quat` is w, x, y, z.
			out = glm::quat{ components[3], components[0], components[1], components[2] };
		}

		int LuaInstantiate(lua_State* state)
		{
			Scene* const scene = RequireScene(state);
			if (scene == nullptr) return 0;

			// The same two forms `Scene.Load` takes: an Asset the script already holds,
			// or a project-relative path.
			AssetHandle handle = AssetHandle::Invalid();
			std::string asked;
			if (ReadScriptAsset(state, 1, handle))
			{
				asked = handle.ToString();
			}
			else if (lua_type(state, 1) == LUA_TSTRING)
			{
				std::string_view path;
				if (!ReadTextArgument(state, 1, "Scene.Instantiate", path)) return 0;
				const AssetManagerBase* const assets = scene->GetRuntimeContext().Assets;
				handle = assets != nullptr ? assets->FindAssetByPath(path) : AssetHandle::Invalid();
				asked = std::string(path);
				if (!handle.IsValid() && assets != nullptr) BS_CORE_WARN_TAG("Script", "no asset at '{}'", asked);
			}
			else
			{
				ScriptRaise(state, "Scene.Instantiate: expected an Asset or a path, got %s", ScriptTypeName(state, 1).c_str());
			}

			const AssetManagerBase* const assets = scene->GetRuntimeContext().Assets;
			const AssetMetadata* const metadata = assets != nullptr ? assets->GetMetadata(handle) : nullptr;
			if (metadata == nullptr || metadata->Type != AssetType::Prefab)
			{
				ScriptRaise(state, "Scene.Instantiate: '%s' is not a prefab asset", asked.c_str());
			}

			Scene::PrefabSpawnParams params;
			Entity parent;
			if (!lua_isnoneornil(state, 4))
			{
				parent = ReadEntity(state, 4, "Scene.Instantiate");
				if (!parent.IsValid()) ScriptRaise(state, "Scene.Instantiate: the parent is not a live entity");
			}

			const bool hasPosition = !lua_isnoneornil(state, 2);
			const bool hasRotation = !lua_isnoneornil(state, 3);
			if (hasPosition || hasRotation)
			{
				glm::vec3 worldPosition = glm::vec3{ 0.0f, 0.0f, 0.0f };
				glm::quat worldRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
				if (hasPosition) ReadWorldVec3(state, 2, "Scene.Instantiate", worldPosition);
				if (hasRotation) ReadWorldQuat(state, 3, "Scene.Instantiate", worldRotation);

				if (parent.IsValid())
				{
					// World to local under the new parent, which is already in the scene
					// by the time the params are applied.
					const glm::mat4 parentWorld = scene->GetWorldTransform(parent);
					const glm::vec3 parentPosition = glm::vec3(parentWorld[3]);
					const glm::quat parentRotation = glm::quat_cast(glm::mat3(parentWorld));
					worldPosition -= parentPosition;
					worldRotation = glm::conjugate(parentRotation) * worldRotation;
				}
				params.Translation = worldPosition;
				params.Rotation = worldRotation;
			}
			params.Parent = parent;

			const Entity created = scene->InstantiatePrefab(handle, params);
			if (!created.IsValid())
			{
				// InstantiatePrefab logs why; a script that asked for a prefab that did
				// not clone gets nil rather than an entity that is not one.
				lua_pushnil(state);
				return 1;
			}
			PushEntityResult(state, created);
			return 1;
		}

		int LuaDestroy(lua_State* state)
		{
			Scene* const scene = RequireScene(state);
			if (scene == nullptr) return 0;

			const Entity entity = ReadEntity(state, 1, "Scene.Destroy");
			if (!entity.IsValid())
			{
				// Section 9.5.3: a script may still hold a destroyed entity, and asking
				// to destroy it twice is not a mistake worth an error.
				lua_pushboolean(state, 0);
				return 1;
			}

			// Marks and defers to the end of the frame (5.7.2), which is what
			// `entity:Destroy()` does; `false` says nothing was queued.
			scene->DestroyEntity(entity);
			lua_pushboolean(state, 1);
			return 1;
		}

		int LuaFindByID(lua_State* state)
		{
			Scene* const scene = RequireScene(state);
			if (scene == nullptr) return 0;

			std::string_view id;
			if (!ReadTextArgument(state, 1, "Scene.FindByID", id)) return 0;

			const Result<UUID> parsed = UUID::FromString(id);
			if (parsed.IsError())
			{
				ScriptRaise(state, "Scene.FindByID: '%.*s' is not a 16-digit handle", static_cast<int>(id.size()), id.data());
			}

			PushEntityResult(state, scene->FindEntityByUUID(parsed.GetValue()));
			return 1;
		}

		int LuaFindByName(lua_State* state)
		{
			Scene* const scene = RequireScene(state);
			if (scene == nullptr) return 0;

			std::string_view name;
			if (!ReadTextArgument(state, 1, "Scene.FindByName", name)) return 0;

			PushEntityResult(state, scene->FindEntityByName(name));
			return 1;
		}

		// Section 9.6.8 answers the two "all of them" queries in creation order, not
		// the hierarchy order `Scene::FindEntitiesByName` uses: creation order is the
		// order the frame iterates in (5.8.2), and it is the one a script that spawns
		// a hundred enemies expects back.
		template<typename Match>
		int FindAll(lua_State* state, Match match)
		{
			Scene* const scene = RequireScene(state);
			if (scene == nullptr) return 0;

			lua_createtable(state, 0, 8);
			const int table = lua_absindex(state, -1);
			int count = 0;
			for (const Entity& entity : scene->GetEntitiesInCreationOrder())
			{
				if (!match(entity)) continue;
				PushEntityResult(state, entity);
				lua_rawseti(state, table, ++count);
			}
			return 1;
		}

		int LuaFindAllByName(lua_State* state)
		{
			std::string_view name;
			if (!ReadTextArgument(state, 1, "Scene.FindAllByName", name)) return 0;
			return FindAll(state, [name](const Entity& entity) { return entity.GetName() == name; });
		}

		int LuaFindAllByTag(lua_State* state)
		{
			std::string_view tag;
			if (!ReadTextArgument(state, 1, "Scene.FindAllByTag", tag)) return 0;
			return FindAll(state, [tag](const Entity& entity) { return entity.GetTag() == tag; });
		}

		int LuaFindAllWith(lua_State* state)
		{
			Scene* const scene = RequireScene(state);
			if (scene == nullptr) return 0;

			const int argc = lua_gettop(state);
			std::vector<const ComponentDescriptor*> wanted;
			wanted.reserve(static_cast<std::size_t>(argc));
			for (int index = 1; index <= argc; ++index)
			{
				std::string_view name;
				if (!ReadTextArgument(state, index, "Scene.FindAllWith", name)) return 0;

				const ComponentDescriptor* const descriptor = ComponentRegistry::FindByName(name);
				if (descriptor == nullptr)
				{
					// Section 9.6.8: an unknown name is a typo in the script, and a
					// query that silently answers with nothing is the worst way to
					// deliver that.
					ScriptRaise(state, "Scene.FindAllWith: unknown component '%.*s'", static_cast<int>(name.size()), name.data());
				}
				wanted.push_back(descriptor);
			}

			lua_createtable(state, 0, 8);
			const int table = lua_absindex(state, -1);
			int count = 0;
			for (const Entity& entity : scene->GetEntitiesInCreationOrder())
			{
				bool hasAll = true;
				for (const ComponentDescriptor* const descriptor : wanted)
				{
					if (descriptor->Has == nullptr || !descriptor->Has(entity))
					{
						hasAll = false;
						break;
					}
				}
				if (!hasAll) continue;
				PushEntityResult(state, entity);
				lua_rawseti(state, table, ++count);
			}
			return 1;
		}

		int LuaGetPrimaryCamera(lua_State* state)
		{
			Scene* const scene = RequireScene(state);
			if (scene == nullptr) return 0;
			PushEntityResult(state, scene->FindPrimaryCamera());
			return 1;
		}

		int LuaLoad(lua_State* state)
		{
			Scene* const scene = RequireScene(state);
			if (scene == nullptr) return 0;

			// Section 9.6.8 takes either spelling, and the message quotes whichever
			// the script used: a handle is not something a script can look up in a
			// content browser.
			AssetHandle handle;
			std::string asked;
			if (ReadScriptAsset(state, 1, handle))
			{
				asked = handle.ToString();
			}
			else if (lua_type(state, 1) == LUA_TSTRING)
			{
				std::string_view path;
				if (!ReadTextArgument(state, 1, "Scene.Load", path)) return 0;
				const AssetManagerBase* const assets = scene->GetRuntimeContext().Assets;
				handle = assets != nullptr ? assets->FindAssetByPath(path) : AssetHandle{};
				asked = std::string(path);
				if (!handle.IsValid() && assets != nullptr) BS_CORE_WARN_TAG("Script", "no asset at '{}'", asked);
			}
			else
			{
				ScriptRaise(state, "Scene.Load: expected an Asset or a path, got %s", ScriptTypeName(state, 1).c_str());
			}

			// Refused here rather than at the end of the frame: a request that cannot
			// be honoured should not cost a frame to say so.
			const AssetManagerBase* const assets = scene->GetRuntimeContext().Assets;
			const AssetMetadata* const metadata = assets != nullptr ? assets->GetMetadata(handle) : nullptr;
			if (metadata == nullptr || metadata->Type != AssetType::Scene)
			{
				ScriptRaise(state, "Scene.Load: '%s' is not a scene asset", asked.c_str());
			}

			// Section 5.8.1: recorded, and performed after the current frame. A second
			// call in the same frame replaces the first.
			scene->RequestLoadScene(handle);
			return 0;
		}

		int LuaGetName(lua_State* state)
		{
			Scene* const scene = RequireScene(state);
			if (scene == nullptr) return 0;
			lua_pushstring(state, scene->GetName().c_str());
			return 1;
		}

		int LuaSetPaused(lua_State* state)
		{
			Scene* const scene = RequireScene(state);
			if (scene == nullptr) return 0;
			// Any value is a truth value here, so `Scene.SetPaused(nil)` unpauses and
			// `Scene.SetPaused(0)` does too.
			scene->SetPaused(lua_toboolean(state, 1) != 0);
			return 0;
		}

		int LuaIsPaused(lua_State* state)
		{
			Scene* const scene = RequireScene(state);
			if (scene == nullptr) return 0;
			lua_pushboolean(state, scene->GetState() == SceneState::Paused);
			return 1;
		}
	} // namespace

	void DescribeScriptScene(ScriptApiRegistry& registry)
	{
		registry.Register({ .ID = 0,
			.Module = "Scene",
			.Name = "CreateEntity",
			.Kind = ScriptApiKind::Function,
			.Signature = "Scene.CreateEntity([name], [parent]) -> Entity",
			.Description =
				"A new entity with a `Transform` at the identity, under `parent` when it is given and a root otherwise. Names are sanitised by "
				"section 5.4.2.",
			.Example = "local enemy = Scene.CreateEntity(\"Enemy\", self.Entity)",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Scene",
			.Name = "Instantiate",
			.Kind = ScriptApiKind::Function,
			.Signature = "Scene.Instantiate(prefab, [position], [rotation], [parent]) -> Entity|nil",
			.Description =
				"Clones a prefab. `prefab` is an `Asset` or a project-relative path; `position` and `rotation` are **world space** and are converted to "
				"local under `parent`, so leaving them out keeps the prefab root's own transform. Scripts in the new subtree get `OnCreate` and "
				"`OnEnable` before this returns. Raises for a missing or non-prefab asset.",
			.Example = "local coin = Scene.Instantiate(\"Prefabs/Coin.prefab\", Vec3(0, 2, 0))",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Scene",
			.Name = "Destroy",
			.Kind = ScriptApiKind::Function,
			.Signature = "Scene.Destroy(entity) -> boolean",
			.Description =
				"Queues an entity and its descendants for destruction at the end of the frame, which is the same thing `entity:Destroy()` does. "
				"`false` when nothing was queued.",
			.Example = "Scene.Destroy(other)",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Scene",
			.Name = "FindByID",
			.Kind = ScriptApiKind::Function,
			.Signature = "Scene.FindByID(id) -> Entity|nil",
			.Description = "The entity whose UUID is `id`, 16 hex digits. Raises when `id` is not 16 hex digits.",
			.Example = "local target = Scene.FindByID(\"0000000000000001\")",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Scene",
			.Name = "FindByName",
			.Kind = ScriptApiKind::Function,
			.Signature = "Scene.FindByName(name) -> Entity|nil",
			.Description = "The first entity with that name in depth-first order from the roots, nil when there is none.",
			.Example = "local floor = Scene.FindByName(\"Floor\")",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Scene",
			.Name = "FindAllByName",
			.Kind = ScriptApiKind::Function,
			.Signature = "Scene.FindAllByName(name) -> {Entity}",
			.Description = "Every entity with that name, in creation order.",
			.Example = "for _, coin in ipairs(Scene.FindAllByName(\"Coin\")) do",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Scene",
			.Name = "FindAllByTag",
			.Kind = ScriptApiKind::Function,
			.Signature = "Scene.FindAllByTag(tag) -> {Entity}",
			.Description = "Every entity carrying that tag, in creation order.",
			.Example = "for _, enemy in ipairs(Scene.FindAllByTag(\"Enemy\")) do",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Scene",
			.Name = "FindAllWith",
			.Kind = ScriptApiKind::Function,
			.Signature = "Scene.FindAllWith(componentName, ...) -> {Entity}",
			.Description =
				"Every entity having **all** the named components, in creation order. Raises for a name the reflection registry does not know.",
			.Example = "for _, door in ipairs(Scene.FindAllWith(\"RigidBody\", \"BoxCollider\")) do",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Scene",
			.Name = "GetPrimaryCamera",
			.Kind = ScriptApiKind::Function,
			.Signature = "Scene.GetPrimaryCamera() -> Entity|nil",
			.Description = "The camera the game renders through: the first active entity in creation order marked `Primary`.",
			.Example = "self.Camera = Scene.GetPrimaryCamera()",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Scene",
			.Name = "Load",
			.Kind = ScriptApiKind::Function,
			.Signature = "Scene.Load(scene) -> nil",
			.Description =
				"Records a request to load a scene asset, performed after the current frame; a second call in the same frame replaces the first. "
				"`scene` is an `Asset` or a path. Raises for a missing or non-scene asset.",
			.Example = "Scene.Load(\"Scenes/Level2.scene\")",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Scene",
			.Name = "GetName",
			.Kind = ScriptApiKind::Function,
			.Signature = "Scene.GetName() -> string",
			.Description = "The name the scene was created with.",
			.Example = "print(Scene.GetName())",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Scene",
			.Name = "SetPaused",
			.Kind = ScriptApiKind::Function,
			.Signature = "Scene.SetPaused(paused) -> nil",
			.Description =
				"Pauses the scene: no fixed updates, no physics, no `OnUpdate` or `OnLateUpdate` except a class with `PausedUpdate = true`, and "
				"no audio. `Time.DeltaTime` is 0 while paused.",
			.Example = "Scene.SetPaused(true)",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Scene",
			.Name = "IsPaused",
			.Kind = ScriptApiKind::Function,
			.Signature = "Scene.IsPaused() -> boolean",
			.Description = "Whether the scene is paused. False when it is running, and false before it has started.",
			.Example = "if not Scene.IsPaused() then",
			.CallCount = 0 });
	}

	void BindScriptScene(lua_State* state, const ScriptApiRegistry* registry, ScriptEngine* engine)
	{
		g_Registry = registry;
		g_Engine = engine;

		// A module table rather than a metatable: `Scene` has no state of its own,
		// everything it answers comes from the scene the engine is driving.
		lua_createtable(state, 0, 13);
		const int table = lua_absindex(state, -1);
		BS_SCRIPT_FUNCTION(*registry, table, "Scene", "CreateEntity", &LuaCreateEntity);
		BS_SCRIPT_FUNCTION(*registry, table, "Scene", "Instantiate", &LuaInstantiate);
		BS_SCRIPT_FUNCTION(*registry, table, "Scene", "Destroy", &LuaDestroy);
		BS_SCRIPT_FUNCTION(*registry, table, "Scene", "FindByID", &LuaFindByID);
		BS_SCRIPT_FUNCTION(*registry, table, "Scene", "FindByName", &LuaFindByName);
		BS_SCRIPT_FUNCTION(*registry, table, "Scene", "FindAllByName", &LuaFindAllByName);
		BS_SCRIPT_FUNCTION(*registry, table, "Scene", "FindAllByTag", &LuaFindAllByTag);
		BS_SCRIPT_FUNCTION(*registry, table, "Scene", "FindAllWith", &LuaFindAllWith);
		BS_SCRIPT_FUNCTION(*registry, table, "Scene", "GetPrimaryCamera", &LuaGetPrimaryCamera);
		BS_SCRIPT_FUNCTION(*registry, table, "Scene", "Load", &LuaLoad);
		BS_SCRIPT_FUNCTION(*registry, table, "Scene", "GetName", &LuaGetName);
		BS_SCRIPT_FUNCTION(*registry, table, "Scene", "SetPaused", &LuaSetPaused);
		BS_SCRIPT_FUNCTION(*registry, table, "Scene", "IsPaused", &LuaIsPaused);
		lua_setglobal(state, "Scene");
	}
} // namespace Basalt::Scripting
