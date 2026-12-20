// The `Storage` module, docs/design/09-Scripting.md section 9.6.15.
//
// The store is the session's own copy of one file: a script reads and writes it
// in memory and `Storage.Save` is what puts it back, because a game that wrote
// the whole store on every `Set` would rewrite it ten thousand times a second.
// Section 9.3.2 step 9 loads it when a session starts and section 9.6.15 has the
// end of the session save it.
//
// A session with no storage path has no `Storage` at all rather than one that
// silently saves nowhere: reading the global then raises as an undeclared name,
// which says what happened, where a module that threw its writes away would not.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"

#include <filesystem>

struct lua_State;

namespace Basalt::Scripting
{
	// Describes the five functions of section 9.6.15 for the reference.
	void DescribeScriptStorage(ScriptApiRegistry& registry);

	// Installs the `Storage` global, loading the store from `storagePath` first:
	// a missing file is an empty store, and a file that does not parse is renamed
	// to `<path>.corrupt` and the store starts empty with one warning (section
	// 9.3.2 step 9). Does nothing at all when `storagePath` is empty.
	void BindScriptStorage(lua_State* state, const ScriptApiRegistry* registry, const std::filesystem::path& storagePath);

	// Writes the store of `state`'s session when it changed, as section 9.6.15 says
	// the end of a session does, and releases it. Nothing happens for a state that
	// never bound a store.
	void SaveScriptStorage(lua_State* state);
} // namespace Basalt::Scripting
