// The `Debug` module, docs/design/09-Scripting.md section 9.6.17.
//
// Four draw calls, each of which may be given a colour and a duration in
// unscaled seconds (0 = this frame only). Every call is a no-op when no scene
// renderer has registered a debug renderer, which is what makes the module safe
// in a headless test session and in a Dist build.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"

struct lua_State;

namespace Basalt::Scripting
{
	// Describes `Debug` for the reference and the LuaLS stubs (section 9.5.1).
	void DescribeScriptDebug(ScriptApiRegistry& registry);

	// Installs the `Debug` global on `state`, counting every call against
	// `registry`. A null `registry` installs the same callables uncounted.
	void BindScriptDebug(lua_State* state, const ScriptApiRegistry* registry);
} // namespace Basalt::Scripting
