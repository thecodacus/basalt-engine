// The `Log` module and the attribution every line a script writes shares,
// docs/design/09-Scripting.md section 9.6.5.
//
// A line a script logs is attributed to the chunk and the line that logged it,
// which is the whole difference between this and the engine's own macros: a
// warning in a game's log has to say where in the game it came from, or the
// agent reading it cannot act on it.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"

#include <string>

struct lua_State;

namespace Basalt::Scripting
{
	// Writes one line a script produced, attributed to the chunk and line that
	// produced it (section 9.6.5).
	//
	// `print` is documented as `Log.Info` of the tab-joined `tostring` values, so
	// both go through here: they are one thing, and the attribution belongs to it
	// rather than to either binding. The caller's level is the sandbox's to choose
	// -- `ScriptSandboxSettings::PrintLevel` -- which is the only reason this is
	// not simply `Log.Info`.
	void WriteScriptLog(LogLevel level, lua_State* state, std::string message);

	// Describes `Log.Trace`, `Log.Info`, `Log.Warn` and `Log.Error`, so that the
	// reference carries them without a session (section 9.5.1).
	void DescribeScriptLog(ScriptApiRegistry& registry);

	// Installs the `Log` global on `state`, counting every call against
	// `registry`. A null `registry` installs the same callables uncounted, which
	// is what the scratch state of ScriptScratch.h wants.
	void BindScriptLog(lua_State* state, const ScriptApiRegistry* registry);
} // namespace Basalt::Scripting
