// The `Storage` module, docs/design/09-Scripting.md section 9.6.15, and the
// load of section 9.3.2 step 9.

#include "ScriptStorage.h"

#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scripting/ScriptApiBinding.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <lauxlib.h>
#include <lua.h>

#include <string>
#include <string_view>
#include <utility>

namespace Basalt::Scripting
{
	namespace
	{
		// Section 9.6.15: 1 MB of serialized store, and tables nested at most this
		// deep. A level is a table, so a scalar at the top is depth 1.
		constexpr std::size_t MaxStoreBytes = std::size_t{ 1024 } * 1024;
		constexpr int MaxTableDepth = 8;

		// One session's store: the file it came from, the copy of it in memory, and
		// whether the copy has changed. It is a copy rather than a view of the file so
		// that a script's reads never touch the disk, and it belongs to the session
		// that made it: two sessions with two storage paths must not share one, or
		// one would write another's data over its file.
		struct Store
		{
			std::filesystem::path Path;
			Json::Document Data = Json::Document::object();
			bool Dirty = false;
		};

		// The address of this object is the registry key the session's store is filed
		// under, which makes the key unique without a global counter.
		const char StoreKey = 'S';

		[[nodiscard]] Store* FetchStore(lua_State* state)
		{
			lua_rawgetp(state, LUA_REGISTRYINDEX, &StoreKey);
			Store* const store = static_cast<Store*>(lua_touserdata(state, -1));
			lua_pop(state, 1);
			return store;
		}

		// A key is 1-256 bytes of text (section 9.6.15). `lua_isstring` would answer
		// yes for a number, and a store keyed by "1" and one keyed by 1 would be two
		// keys that print the same.
		[[nodiscard]] bool ReadKey(lua_State* state, std::string_view& out)
		{
			if (lua_type(state, 1) != LUA_TSTRING)
			{
				ScriptRaise(state, "Storage: the key must be a string, got %s", ScriptTypeName(state, 1).c_str());
				return false;
			}
			std::size_t length = 0;
			const char* const text = lua_tolstring(state, 1, &length);
			if (length == 0 || length > 256)
			{
				ScriptRaise(state, "Storage: the key must be 1-256 bytes, got %zu", length);
				return false;
			}
			out = std::string_view(text, length);
			return true;
		}

		// One value of section 9.6.15's rules: a boolean, a number or a string, or a
		// table of them. Raises with the reason when it is not one of those.
		bool ConvertToStore(lua_State* state, int index, int depth, Json::Document& out)
		{
			switch (lua_type(state, index))
			{
				case LUA_TBOOLEAN:
					out = Json::Document(lua_toboolean(state, index) != 0);
					return true;
				case LUA_TNUMBER:
					// An integer stays an integer. A store that turned 7 into 7.0 would
					// come back as a different-looking number, which is the one thing
					// section 9.6.15's "exact" round trips are about.
					if (lua_isinteger(state, index))
						out = Json::Document(static_cast<std::int64_t>(lua_tointeger(state, index)));
					else
						out = Json::Document(lua_tonumber(state, index));
					return true;
				case LUA_TSTRING:
				{
					std::size_t length = 0;
					const char* const text = lua_tolstring(state, index, &length);
					out = FileSystem::FromUtf8(std::string_view(text, length));
					return true;
				}
				case LUA_TTABLE:
					break;
				default:
					ScriptRaise(state, "Storage: %s is not a storable value", ScriptTypeName(state, index).c_str());
					return false;
			}

			if (depth >= MaxTableDepth)
			{
				ScriptRaise(state, "Storage: tables nest at most %d levels deep", MaxTableDepth);
				return false;
			}

			const int table = lua_absindex(state, index);
			const auto length = static_cast<std::int64_t>(lua_rawlen(state, table));

			// `rawlen` and `rawgeti` rather than `lua_next`: an array is 1..n in
			// order, and what follows the last element is not part of it. A key that
			// is neither a string nor one of those indices is a table this store
			// cannot write, and saying so is better than dropping it.
			Json::Document array = Json::Document::array();
			Json::Document object = Json::Document::object();
			std::int64_t arrayCount = 0;
			std::int64_t namedCount = 0;

			lua_pushnil(state);
			while (lua_next(state, table) != 0)
			{
				// The key's type is read rather than asked of a conversion: `lua_tolstring`
				// gives null for anything that is not a string or a number, and a table
				// key would then be built from it.
				const int keyType = lua_type(state, -2);
				const bool isIndex = keyType == LUA_TNUMBER && lua_isinteger(state, -2) != 0;
				const std::int64_t key = isIndex ? lua_tointeger(state, -2) : 0;
				const bool inArray = isIndex && key >= 1 && key <= length;

				Json::Document value;
				const bool converted = ConvertToStore(state, -1, depth + 1, value);
				if (!converted)
				{
					lua_pop(state, 2);
					return false;
				}

				if (isIndex)
				{
					// Outside 1..n it is a hole or a stray index rather than a key of
					// another kind, and saying so is more use than "not a key".
					if (!inArray)
					{
						ScriptRaise(state, "Storage: an array must be a 1..n sequence with no holes");
						lua_pop(state, 2);
						return false;
					}
					array.push_back(std::move(value));
					++arrayCount;
				}
				else if (keyType == LUA_TSTRING)
				{
					std::size_t keyLength = 0;
					const char* const text = lua_tolstring(state, -2, &keyLength);
					object[std::string(text, keyLength)] = std::move(value);
					++namedCount;
				}
				else
				{
					ScriptRaise(
						state, "Storage: a table key must be a string or an array index, got %s", ScriptTypeName(state, -2).c_str());
					lua_pop(state, 2);
					return false;
				}
				lua_pop(state, 1); // the value; the key stays for lua_next
			}

			// A hole in the middle of an array would be a null the store has no rule
			// for, and a table that is both an array and a set of names is neither.
			if (arrayCount != length)
			{
				ScriptRaise(state, "Storage: an array must be a 1..n sequence with no holes");
				return false;
			}
			if (arrayCount != 0 && namedCount != 0)
			{
				ScriptRaise(state, "Storage: a table is either an array or named values, not both");
				return false;
			}

			out = arrayCount != 0 ? std::move(array) : std::move(object);
			return true;
		}

		// The stored value back into Lua. A fresh table every time, which is what
		// section 9.6.15's "a deep copy" asks for: a script that mutates what it got
		// must not be able to change the store without going through `Set`.
		void PushFromStore(lua_State* state, const Json::Document& value)
		{
			if (value.is_boolean())
			{
				lua_pushboolean(state, value.get<bool>() ? 1 : 0);
				return;
			}
			if (value.is_number_integer())
			{
				lua_pushinteger(state, value.get<std::int64_t>());
				return;
			}
			if (value.is_number_unsigned())
			{
				lua_pushinteger(state, static_cast<std::int64_t>(value.get<std::uint64_t>()));
				return;
			}
			if (value.is_number_float())
			{
				lua_pushnumber(state, value.get<double>());
				return;
			}
			if (value.is_string())
			{
				const std::string& text = value.get_ref<const std::string&>();
				lua_pushlstring(state, text.data(), text.size());
				return;
			}
			if (value.is_object())
			{
				lua_createtable(state, 0, static_cast<int>(value.size()));
				const int table = lua_absindex(state, -1);
				for (const auto& member : value.items())
				{
					PushFromStore(state, member.value());
					lua_setfield(state, table, member.key().c_str());
				}
				return;
			}
			if (value.is_array())
			{
				lua_createtable(state, static_cast<int>(value.size()), 0);
				const int table = lua_absindex(state, -1);
				for (std::size_t index = 0; index < value.size(); ++index)
				{
					PushFromStore(state, value[index]);
					lua_rawseti(state, table, static_cast<int>(index + 1));
				}
				return;
			}
			// A null has no Lua form the store could have written: `Set` refuses one,
			// so this is a hand-edited file.
			lua_pushnil(state);
		}

		int LuaSet(lua_State* state)
		{
			Store* const store = FetchStore(state);
			if (store == nullptr)
			{
				ScriptRaise(state, "Storage: this session has no store");
				return 0;
			}

			std::string_view key;
			if (!ReadKey(state, key)) return 0;
			if (lua_isnoneornil(state, 2))
			{
				ScriptRaise(state, "Storage.Set: there is no value to store");
				return 0;
			}

			Json::Document value;
			if (!ConvertToStore(state, 2, 0, value)) return 0;

			// The limit is on the serialized store, so it is measured with the new
			// value in place and the store is only changed if it fits.
			Json::Document candidate = store->Data;
			candidate[std::string(key)] = std::move(value);
			if (Json::DumpCompact(candidate).size() > MaxStoreBytes)
			{
				ScriptRaise(state, "Storage.Set: the store would be larger than 1 MB");
				return 0;
			}

			store->Data = std::move(candidate);
			store->Dirty = true;
			return 0;
		}

		int LuaGet(lua_State* state)
		{
			Store* const store = FetchStore(state);
			if (store == nullptr)
			{
				ScriptRaise(state, "Storage: this session has no store");
				return 0;
			}

			std::string_view key;
			if (!ReadKey(state, key)) return 0;

			const Json::Document* const found = Json::FindMember(store->Data, key);
			if (found == nullptr)
			{
				// Section 9.6.15: `default` or nil. Whatever the caller passed is
				// pushed as it is, which is what makes `Storage.Get(k, {})` a way to
				// ask for an empty table without allocating one in Lua.
				if (lua_gettop(state) >= 2)
					lua_pushvalue(state, 2);
				else
					lua_pushnil(state);
				return 1;
			}

			PushFromStore(state, *found);
			return 1;
		}

		int LuaHas(lua_State* state)
		{
			Store* const store = FetchStore(state);
			if (store == nullptr)
			{
				ScriptRaise(state, "Storage: this session has no store");
				return 0;
			}
			std::string_view key;
			if (!ReadKey(state, key)) return 0;
			lua_pushboolean(state, Json::FindMember(store->Data, key) != nullptr ? 1 : 0);
			return 1;
		}

		int LuaDelete(lua_State* state)
		{
			Store* const store = FetchStore(state);
			if (store == nullptr)
			{
				ScriptRaise(state, "Storage: this session has no store");
				return 0;
			}
			std::string_view key;
			if (!ReadKey(state, key)) return 0;
			const std::size_t removed = store->Data.erase(std::string(key));
			if (removed != 0) store->Dirty = true;
			lua_pushboolean(state, removed != 0 ? 1 : 0);
			return 1;
		}

		// Section 9.6.15: false and one Error log when the file could not be
		// written, and never a raise -- a script saves so that its data survives,
		// and losing the run because the disk did not answer would be the worse
		// outcome of the two.
		bool SaveStore(const Store& store)
		{
			const Result<void> written = Json::WriteFile(store.Path, store.Data);
			if (written.IsError())
			{
				BS_CORE_ERROR_TAG(
					"Script", "Storage.Save could not write '{}': {}", FileSystem::ToUtf8(store.Path), written.GetError().Message);
				return false;
			}
			return true;
		}

		int LuaSave(lua_State* state)
		{
			Store* const store = FetchStore(state);
			if (store == nullptr)
			{
				ScriptRaise(state, "Storage: this session has no store");
				return 0;
			}
			const bool saved = SaveStore(*store);
			if (saved) store->Dirty = false;
			lua_pushboolean(state, saved ? 1 : 0);
			return 1;
		}

		// Section 9.3.2 step 9. A missing file is an empty store and nothing is
		// said; one that does not parse is renamed aside, so the next session
		// starts clean and the file is still there to look at.
		void LoadStore(Store& store, const std::filesystem::path& path)
		{
			store.Path = path;
			store.Data = Json::Document::object();
			store.Dirty = false;

			const auto parsed = Json::ParseFile(path);
			if (parsed.IsOk())
			{
				if (parsed.GetValue().is_object())
				{
					store.Data = parsed.GetValue();
					return;
				}
				BS_CORE_WARN_TAG("Script", "'{}' is not a Storage object; starting with an empty store", FileSystem::ToUtf8(path));
			}
			else if (parsed.GetError().Code == ErrorCode::NotFound)
			{
				return; // the first run
			}
			else
			{
				BS_CORE_WARN_TAG("Script", "'{}' could not be read: {}; starting with an empty store", FileSystem::ToUtf8(path),
					parsed.GetError().Message);
			}

			// Whatever the reason, the unreadable file is out of the way, and a second
			// corrupt file replaces the first: the newest one is the one worth looking
			// at. Remove is idempotent, so a first run has nothing to clear.
			const std::string name = FileSystem::ToUtf8(path);
			const std::filesystem::path corrupt = FileSystem::FromUtf8(name + ".corrupt");
			const Result<void> cleared = FileSystem::Remove(corrupt);
			if (cleared.IsError()) BS_CORE_WARN_TAG("Script", "could not clear '{}.corrupt': {}", name, cleared.GetError().Message);
			const Result<void> moved = FileSystem::Move(path, corrupt);
			if (moved.IsError())
				BS_CORE_WARN_TAG("Script", "could not rename '{}' to '{}.corrupt': {}", name, name, moved.GetError().Message);
		}
	} // namespace

	void DescribeScriptStorage(ScriptApiRegistry& registry)
	{
		registry.Register({ .ID = 0,
			.Module = "Storage",
			.Name = "Set",
			.Kind = ScriptApiKind::Function,
			.Signature = "Storage.Set(key, value)",
			.Description =
				"Stores `value` under `key`, a string of 1-256 bytes. A boolean, a number, a string, or a table of those nested at most "
				"8 levels deep; a table's keys are strings or a 1..n array. Raises on anything else, and when the store would pass 1 MB.",
			.Example = "Storage.Set(\"BestTime\", 12.5)",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Storage",
			.Name = "Get",
			.Kind = ScriptApiKind::Function,
			.Signature = "Storage.Get(key, [default]) -> any",
			.Description = "A copy of the stored value, or `default`, or nil. The copy is the script's to change.",
			.Example = "local name = Storage.Get(\"PlayerName\", \"Guest\")",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Storage",
			.Name = "Has",
			.Kind = ScriptApiKind::Function,
			.Signature = "Storage.Has(key) -> boolean",
			.Description = "Whether `key` is in the store. Distinguishes a stored nil from a key nobody wrote.",
			.Example = "if Storage.Has(\"BestTime\") then",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Storage",
			.Name = "Delete",
			.Kind = ScriptApiKind::Function,
			.Signature = "Storage.Delete(key) -> boolean",
			.Description = "Removes `key`; true when it was there.",
			.Example = "Storage.Delete(\"BestTime\")",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Storage",
			.Name = "Save",
			.Kind = ScriptApiKind::Function,
			.Signature = "Storage.Save() -> boolean",
			.Description = "Writes the store atomically and returns whether it could. The end of a session saves it too, and so does "
						   "`Application.Quit`.",
			.Example = "if not Storage.Save() then Log.Error(\"settings not saved\") end",
			.CallCount = 0 });
	}

	void BindScriptStorage(lua_State* state, const ScriptApiRegistry* registry, const std::filesystem::path& storagePath)
	{
		if (storagePath.empty()) return; // section 9.6.15's note in this header

		// The store travels with the session that made it, filed in the registry under
		// a key that is the address of a nameless object. A light userdata rather than a
		// full one: nothing in Lua should be able to reach it, and `SaveScriptStorage`
		// owns it from here on.
		Store* const store = new Store();
		LoadStore(*store, storagePath);
		lua_pushlightuserdata(state, store);
		lua_rawsetp(state, LUA_REGISTRYINDEX, &StoreKey);

		lua_createtable(state, 0, 5);
		const int table = lua_absindex(state, -1);
		BS_SCRIPT_FUNCTION(*registry, table, "Storage", "Set", &LuaSet);
		BS_SCRIPT_FUNCTION(*registry, table, "Storage", "Get", &LuaGet);
		BS_SCRIPT_FUNCTION(*registry, table, "Storage", "Has", &LuaHas);
		BS_SCRIPT_FUNCTION(*registry, table, "Storage", "Delete", &LuaDelete);
		BS_SCRIPT_FUNCTION(*registry, table, "Storage", "Save", &LuaSave);
		lua_setglobal(state, "Storage");
	}

	void SaveScriptStorage(lua_State* state)
	{
		if (state == nullptr) return;
		Store* const store = FetchStore(state);
		if (store == nullptr) return;

		// Section 9.6.15: the end of a session saves the store, whether or not the
		// script asked.
		if (store->Dirty && !SaveStore(*store)) BS_CORE_WARN_TAG("Script", "'{}' was not saved", FileSystem::ToUtf8(store->Path));

		// The slot goes with the VM: leaving it would be a pointer to memory this
		// session no longer owns.
		lua_pushnil(state);
		lua_rawsetp(state, LUA_REGISTRYINDEX, &StoreKey);
		delete store;
	}
} // namespace Basalt::Scripting
