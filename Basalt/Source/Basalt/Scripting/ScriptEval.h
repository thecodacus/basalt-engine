// What a failed evaluation of a chunk reports, docs/design/09-Scripting.md
// section 9.7.3 step 4 and 11-AgentControl.md section 11.3.5's `ScriptError`.
//
// A separate header because the caller that turns this into an RPC error is the
// editor, which may not include `ScriptEngine.h` (10-Editor.md section 10.2.3
// keeps sol2 out of it), while `ScriptEngine::Evaluate` is where the failure is
// still next to the VM that produced it.

#pragma once

#include <cstdint>
#include <string>

namespace Basalt::Scripting
{
	struct ScriptEvalFailure
	{
		// The line Lua blamed, 0 when it did not say.
		uint32_t Line = 0;
		// The message Lua raised, without the chunk name it prefixes.
		std::string Message;
		// `luaL_traceback`'s rendering of the call stack at the failure, which is
		// what section 11.3.5's `Traceback` asks for. Empty when there was no
		// stack -- a chunk that failed to compile has none.
		std::string Traceback;
	};
} // namespace Basalt::Scripting
