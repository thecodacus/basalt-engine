// The `Assets` module and the `Asset` value, docs/design/09-Scripting.md
// section 9.6.9.

#include "ScriptAssets.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Scene/RuntimeContext.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptApiBinding.h"
#include "ScriptEngine.h"

#include <lauxlib.h>
#include <lua.h>

#include <cstring>
#include <string>
#include <string_view>
#include <unordered_set>

namespace Basalt::Scripting
{
	namespace
	{
		// The session this file's callables serve. One at a time, which is the shape
		// the rest of this folder uses: the manager and the scene behind it belong to
		// the engine, and an `Asset` value only means something while a session runs.
		const ScriptApiRegistry* g_Registry = nullptr;
		ScriptEngine* g_Engine = nullptr;

		// Section 9.6.9: `Assets.Get` warns once per missing path. The manager
		// reports once per handle, and a path the registry does not know has no
		// handle, so the saying is ours. Per session, like the manager's.
		std::unordered_set<std::string> g_MissingPaths;

		// The asset manager of the scene being driven, or nullptr before
		// `OnSceneStart` and after `OnSceneStop`.
		[[nodiscard]] AssetManagerBase* AssetManagerOf()
		{
			if (g_Engine == nullptr) return nullptr;
			Scene* const scene = g_Engine->GetActiveScene();
			return scene != nullptr ? scene->GetRuntimeContext().Assets : nullptr;
		}

		// The handle behind the `Asset` at `index`, or nullptr for anything else.
		[[nodiscard]] AssetHandle* AssetAt(lua_State* state, int index)
		{
			if (lua_getmetatable(state, index) == 0) return nullptr;
			lua_getfield(state, -1, "__name");
			const bool match = lua_isstring(state, -1) != 0 && std::string_view{ lua_tostring(state, -1) } == AssetMetatableName();
			lua_pop(state, 2);
			if (!match) return nullptr;
			return static_cast<AssetHandle*>(lua_touserdata(state, index));
		}

		// The three fields of section 9.6.9, in the order the table lists them.
		struct AssetField
		{
			std::string_view Name;
			ScriptFunction Function;
		};

		int ReadID(lua_State* state);
		int ReadType(lua_State* state);
		int ReadPath(lua_State* state);

		constexpr AssetField AssetFields[] = {
			{ "ID",   &ReadID   },
            { "Type", &ReadType },
            { "Path", &ReadPath }
		};

		int AssetIndex(lua_State* state)
		{
			if (AssetAt(state, 1) == nullptr) return 0;
			const std::string_view key = luaL_checkstring(state, 2);
			for (const AssetField& field : AssetFields)
			{
				if (field.Name != key) continue;
				// The read is counted here rather than by handing out a callable:
				// `asset.ID` is a value, and section 9.5.6 counts a property read where
				// it happens. A callable would make `asset.ID` a function a script has to
				// call, which section 9.6.9 does not say.
				if (g_Registry != nullptr) g_Registry->Hit(g_Registry->FindID("Asset", field.Name, ScriptApiKind::PropertyRead));
				return field.Function(state);
			}
			// A field the type does not have reads nil, which is what a value type
			// answers too (ScriptValueTypes.cpp).
			lua_pushnil(state);
			return 1;
		}

		int AssetNewIndex(lua_State* state)
		{
			const std::string_view key = luaL_checkstring(state, 2);
			ScriptRaise(state, "Asset.%.*s is read-only", static_cast<int>(key.size()), key.data());
			return 0;
		}

		int AssetEquals(lua_State* state)
		{
			const AssetHandle* const left = AssetAt(state, 1);
			const AssetHandle* const right = AssetAt(state, 2);
			lua_pushboolean(state, left != nullptr && right != nullptr && *left == *right ? 1 : 0);
			return 1;
		}

		int AssetToString(lua_State* state)
		{
			const AssetHandle* const asset = AssetAt(state, 1);
			if (asset == nullptr)
			{
				lua_pushliteral(state, "Asset");
				return 1;
			}
			const std::string text = "Asset(" + AssetHandleToString(*asset) + ")";
			lua_pushstring(state, text.c_str());
			return 1;
		}

		// Section 9.6.9: the handle as 16 hex digits, the form the logs and the
		// .meta files use.
		int ReadID(lua_State* state)
		{
			const AssetHandle* const asset = AssetAt(state, 1);
			if (asset == nullptr) return 0;
			const std::string text = AssetHandleToString(*asset);
			lua_pushstring(state, text.c_str());
			return 1;
		}

		// "Texture2D", "Mesh" and the rest of section 9.6.9's list, spelled the way
		// the engine spells them everywhere else.
		int ReadType(lua_State* state)
		{
			const AssetHandle* const asset = AssetAt(state, 1);
			if (asset == nullptr) return 0;
			AssetManagerBase* const assets = AssetManagerOf();
			const AssetMetadata* const metadata = assets != nullptr ? assets->GetMetadata(*asset) : nullptr;
			lua_pushstring(state, AssetTypeToString(metadata != nullptr ? metadata->Type : AssetType::None));
			return 1;
		}

		int ReadPath(lua_State* state)
		{
			const AssetHandle* const asset = AssetAt(state, 1);
			if (asset == nullptr) return 0;
			AssetManagerBase* const assets = AssetManagerOf();
			const AssetMetadata* const metadata = assets != nullptr ? assets->GetMetadata(*asset) : nullptr;
			const std::string path = metadata != nullptr ? metadata->Path : std::string{};
			lua_pushstring(state, path.c_str());
			return 1;
		}

		// The path argument of `Assets.Get` and `Assets.GetByID`: a string, or the
		// raise that says what arrived instead. `lua_isstring` would answer yes for a
		// number, and a lookup keyed by "12" and one keyed by 12 are two different
		// questions.
		[[nodiscard]] bool ReadPathArgument(lua_State* state, const char* function, std::string_view& out)
		{
			if (lua_type(state, 1) != LUA_TSTRING)
			{
				ScriptRaise(state, "%s: the argument must be a string, got %s", function, ScriptTypeName(state, 1).c_str());
				return false;
			}
			std::size_t length = 0;
			const char* const text = lua_tolstring(state, 1, &length);
			out = std::string_view(text, length);
			return true;
		}

		int LuaGet(lua_State* state)
		{
			std::string_view path;
			if (!ReadPathArgument(state, "Assets.Get", path)) return 0;

			AssetManagerBase* const assets = AssetManagerOf();
			if (assets == nullptr)
			{
				ScriptRaise(state, "Assets.Get: there is no scene to look assets up in");
				return 0;
			}

			const AssetHandle handle = assets->FindAssetByPath(path);
			if (!handle.IsValid())
			{
				if (g_MissingPaths.insert(std::string(path)).second) BS_CORE_WARN_TAG("Script", "no asset at '{}'", path);
				lua_pushnil(state);
				return 1;
			}

			// A handle the registry knows but cannot load serves the type's error
			// asset with one Warn (04 section 4.3), which is what a script wants to
			// be handed rather than nothing.
			PushScriptAsset(state, handle);
			return 1;
		}

		int LuaGetByID(lua_State* state)
		{
			std::string_view id;
			if (!ReadPathArgument(state, "Assets.GetByID", id)) return 0;

			const Result<UUID> parsed = UUID::FromString(id);
			if (parsed.IsError())
			{
				ScriptRaise(state, "Assets.GetByID: '%.*s' is not a 16-digit handle", static_cast<int>(id.size()), id.data());
				return 0;
			}

			AssetManagerBase* const assets = AssetManagerOf();
			if (assets == nullptr)
			{
				ScriptRaise(state, "Assets.GetByID: there is no scene to look assets up in");
				return 0;
			}

			PushScriptAsset(state, assets->GetMetadata(parsed.GetValue()) != nullptr ? parsed.GetValue() : AssetHandle(0));
			return 1;
		}
	} // namespace

	void DescribeScriptAssets(ScriptApiRegistry& registry)
	{
		registry.Register({ .ID = 0,
			.Module = "Assets",
			.Name = "Get",
			.Kind = ScriptApiKind::Function,
			.Signature = "Assets.Get(path) -> Asset|nil",
			.Description =
				"The asset at an assets-relative or `engine://` path, or nil. A missing path warns once, and a handle the registry knows but "
				"cannot load serves the error asset of its type.",
			.Example = "local texture = Assets.Get(\"Textures/Helmet.png\")",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Assets",
			.Name = "GetByID",
			.Kind = ScriptApiKind::Function,
			.Signature = "Assets.GetByID(id) -> Asset|nil",
			.Description = "The asset whose handle is 16 hex digits, or nil. Raises when `id` is not 16 hex digits.",
			.Example = "local mesh = Assets.GetByID(\"0000000000000004\")",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Asset",
			.Name = "ID",
			.Kind = ScriptApiKind::PropertyRead,
			.Signature = "asset.ID -> string",
			.Description = "The handle as 16 lowercase hex digits, the form the logs and the `.meta` files use.",
			.Example = "print(asset.ID)",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Asset",
			.Name = "Type",
			.Kind = ScriptApiKind::PropertyRead,
			.Signature = "asset.Type -> string",
			.Description = "\"Texture2D\", \"EnvironmentMap\", \"Mesh\", \"Material\", \"AudioClip\", \"Font\", \"Script\", \"Prefab\" or "
						   "\"Scene\".",
			.Example = "if asset.Type == \"Mesh\" then",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Asset",
			.Name = "Path",
			.Kind = ScriptApiKind::PropertyRead,
			.Signature = "asset.Path -> string",
			.Description = "The assets-relative path, `\"<parent>#<key>\"` for a sub-asset and `\"engine://...\"` for a built-in.",
			.Example = "print(asset.Path)",
			.CallCount = 0 });
	}

	void BindScriptAssets(lua_State* state, const ScriptApiRegistry* registry, ScriptEngine* engine)
	{
		g_Registry = registry;
		g_Engine = engine;
		g_MissingPaths.clear();

		// Section 9.5.3 gives an `Asset` metamethods rather than a prototype table:
		// three read-only fields, comparison by handle, and nothing else.
		if (luaL_newmetatable(state, AssetMetatableName()) == 1)
		{
			lua_pushstring(state, AssetMetatableName());
			lua_setfield(state, -2, "__name");
			lua_pushcfunction(state, &AssetToString);
			lua_setfield(state, -2, "__tostring");
			lua_pushcfunction(state, &AssetEquals);
			lua_setfield(state, -2, "__eq");
			lua_pushcfunction(state, &AssetIndex);
			lua_setfield(state, -2, "__index");
			lua_pushcfunction(state, &AssetNewIndex);
			lua_setfield(state, -2, "__newindex");
		}
		lua_pop(state, 1);

		lua_createtable(state, 0, 2);
		const int table = lua_absindex(state, -1);
		BS_SCRIPT_FUNCTION(*registry, table, "Assets", "Get", &LuaGet);
		BS_SCRIPT_FUNCTION(*registry, table, "Assets", "GetByID", &LuaGetByID);
		lua_setglobal(state, "Assets");
	}

	void PushScriptAsset(lua_State* state, AssetHandle handle)
	{
		if (!handle.IsValid())
		{
			lua_pushnil(state);
			return;
		}

		// `UUID` is trivially copyable, so the value lives in the userdata and the
		// garbage collector owns its lifetime: a script that keeps an `Asset` for a
		// hundred frames holds 16 bytes and nothing else.
		AssetHandle* const asset = static_cast<AssetHandle*>(lua_newuserdata(state, sizeof(AssetHandle)));
		std::memcpy(asset, &handle, sizeof(AssetHandle));
		luaL_setmetatable(state, AssetMetatableName());
	}

	bool ReadScriptAsset(lua_State* state, int index, AssetHandle& handle)
	{
		AssetHandle* const asset = AssetAt(state, index);
		if (asset == nullptr) return false;
		handle = *asset;
		return true;
	}
} // namespace Basalt::Scripting
