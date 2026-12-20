// The two module searchers of docs/design/09-Scripting.md section 9.3.2 step 3,
// and the `package` table they need.

#include "ScriptRequire.h"

#include "Basalt/Core/Assert.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"

#include <lauxlib.h>
#include <lua.h>

#include <string>
#include <string_view>

namespace Basalt::Scripting
{
	namespace
	{
		// Section 9.2.1: a module is a file under the project's Assets directory,
		// so every module is read from this one scheme and from no other.
		constexpr std::string_view ModuleScheme = "assets";

		// The upvalue of the VFS searcher: the file system it reads through.
		constexpr int VfsUpvalue = 1;

		// A searcher reports what it did not find by returning a message as its
		// first result and nothing as its second: `findloader` reads the first, pops
		// the second and puts its own "\n\t" in front of the message (loadlib.c).
		// Pushing both is what keeps the searcher's stack clean, either way.
		void PushSearcherMessage(lua_State* state, std::string_view message)
		{
			lua_pushlstring(state, message.data(), message.size());
			lua_pushnil(state);
		}

		// `"Utils.Math"` -> `"Scripts/Utils/Math.lua"`. An empty segment, a "." and
		// a ".." are left to the VFS, which rejects all three (03 section 3.8.3),
		// so a malformed name reports the same "no script" as a missing file rather
		// than an error of its own.
		std::string ModulePath(std::string_view name)
		{
			std::string path = "Scripts/";
			path.reserve(path.size() + name.size() + 4);
			for (const char character : name)
			{
				if (character == '.')
					path += '/';
				else
					path += character;
			}
			path += ".lua";
			return path;
		}

		// `package.preload[name]`: the searcher that lets a loader be installed from
		// Lua before it is required.
		int LuaPreloadSearcher(lua_State* state)
		{
			const char* const name = luaL_checkstring(state, 1);
			lua_getfield(state, LUA_REGISTRYINDEX, LUA_PRELOAD_TABLE);
			const int found = lua_getfield(state, -1, name);
			lua_remove(state, -2); // the preload table; the field it holds stays

			if (found == LUA_TNIL)
			{
				lua_pop(state, 1); // the nil
				PushSearcherMessage(state, "no field package.preload['" + std::string(name) + "']");
				return 2;
			}
			// A preload loader is called with one argument extra, naming where it
			// came from; this is the chunk name Lua's own searchers use for a
			// preloaded module.
			lua_pushliteral(state, ":preload:");
			return 2;
		}

		int LuaVfsSearcher(lua_State* state)
		{
			const auto* const vfs = static_cast<const VirtualFileSystem*>(lua_touserdata(state, lua_upvalueindex(VfsUpvalue)));
			const std::string relative = ModulePath(luaL_checkstring(state, 1));
			if (vfs == nullptr)
			{
				PushSearcherMessage(state, "no script '" + relative + "'");
				return 2;
			}

			const Result<std::string> source = vfs->ReadText(std::string(ModuleScheme) + "://" + relative);
			if (source.IsError())
			{
				PushSearcherMessage(state, "no script '" + relative + "'");
				return 2;
			}

			const std::string& text = source.GetValue();
			// The chunk is named after the module rather than after the module's own
			// name, so a syntax error inside it points at the file that has it.
			if (luaL_loadbufferx(state, text.data(), text.size(), ("@" + relative).c_str(), "t") != LUA_OK)
			{
				// A chunk that does not compile leaves its own message on the stack,
				// and that message is what this searcher reports.
				lua_pushnil(state);
				return 2;
			}
			// The compiled chunk is the loader, and it takes no arguments.
			lua_pushnil(state);
			return 2;
		}

		void SetPackageFieldToNil(lua_State* state, int packageIndex, std::string_view name)
		{
			lua_pushnil(state);
			lua_setfield(state, packageIndex, std::string(name).c_str());
		}
	} // namespace

	void InstallScriptRequire(lua_State* state, const VirtualFileSystem* vfs)
	{
		lua_getglobal(state, "package");
		if (!lua_istable(state, -1))
		{
			// `luaL_openlibs` always makes one, so anything else means the sandbox
			// ran before the libraries were open. That is a bug in the caller and no
			// script can cause it.
			BS_CORE_VERIFY(false, "the VM has no `package` table to install the module searchers in");
			return;
		}
		const int packageIndex = lua_absindex(state, -1);

		// The four the sandbox removes (section 9.3.2 step 3): with a path a script
		// could aim a searcher at, a module would come from wherever it asked rather
		// than from a mount.
		for (const std::string_view name :
			{ std::string_view("path"), std::string_view("cpath"), std::string_view("loadlib"), std::string_view("searchpath") })
			SetPackageFieldToNil(state, packageIndex, name);

		// `package.searchers` is replaced rather than extended, and this is the only
		// place the two searchers are put anywhere: `require` reads them from here
		// and nothing else in the engine does.
		lua_createtable(state, 2, 0);

		lua_pushcclosure(state, &LuaPreloadSearcher, 0);
		lua_rawseti(state, -2, 1);

		lua_pushlightuserdata(state, const_cast<void*>(static_cast<const void*>(vfs)));
		lua_pushcclosure(state, &LuaVfsSearcher, 1);
		lua_rawseti(state, -2, 2);

		lua_setfield(state, packageIndex, "searchers");
		lua_pop(state, 1); // `package`
	}
} // namespace Basalt::Scripting
