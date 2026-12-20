// `require` through the VFS, docs/design/09-Scripting.md section 9.3.2 step 3
// and section 9.2.1's rule that a dotted module name is a folder path.
//
// A module is an ordinary Lua chunk that the engine reads and compiles, so it
// gets the same sandbox, allocator and watchdog as a script asset: the only
// thing that makes it different is where its bytes come from, which is why the
// read goes through the VFS and not through the file system. That is what lets
// the same `require` work from a project's Assets folder and from a cooked pak.

#pragma once

#include "Basalt/Core/Base.h"

struct lua_State;

namespace Basalt
{
	class VirtualFileSystem;
}

namespace Basalt::Scripting
{
	// Replaces `package.searchers` with the two searchers of section 9.3.2: the
	// preload one, which reads `package.preload`, and the VFS one, which maps
	// `"Utils.Math"` to `assets://Scripts/Utils/Math.lua`. `package` keeps
	// `loaded` and `preload` and loses `path`, `cpath`, `loadlib` and
	// `searchpath`, so a module can only come from a mounted scheme.
	//
	// The standard `require` is left alone. It reads `package.searchers` and
	// caches in `package.loaded`, which is what makes the second call of a module
	// return the first call's table (section 9.2.1).
	//
	// `vfs` may be null: a session with nothing mounted then answers every module
	// with "no script", which is the honest answer rather than a crash, and it is
	// what a session started without one gets.
	void InstallScriptRequire(lua_State* state, const VirtualFileSystem* vfs);
} // namespace Basalt::Scripting
