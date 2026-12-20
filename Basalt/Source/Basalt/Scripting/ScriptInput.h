// The `Input`, `Key`, `Mouse` and `Gamepad` modules, docs/design/09-Scripting.md
// section 9.6.12.
//
// Four globals because the reference names four: `Input` is the queries and
// `Key`, `Mouse` and `Gamepad` are the values they take. Everything here reads
// `Basalt::Input`, which is static and main thread only, so a binding has no
// engine to hold and takes no session.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"

struct lua_State;

namespace Basalt::Scripting
{
	// Describes `Input`, so that the reference carries it without a session
	// (section 9.5.1). The `Key`, `Mouse` and `Gamepad` values are not entries:
	// see the note in section 9.6.12.
	void DescribeScriptInput(ScriptApiRegistry& registry);

	// Installs the `Input`, `Key`, `Mouse` and `Gamepad` globals on `state`,
	// counting every call against `registry`. A null `registry` installs the same
	// callables uncounted.
	void BindScriptInput(lua_State* state, const ScriptApiRegistry* registry);
} // namespace Basalt::Scripting
