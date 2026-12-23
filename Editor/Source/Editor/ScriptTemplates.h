// The script file skeletons of 09-Scripting.md section 9.7.2, in the file layout of
// section 9.2.1: tab indentation, LF line endings, one trailing newline.
//
// There is one copy because two things write new scripts -- the content browser's
// "New Lua script" (10-Editor.md section 10.3.5) and the RPC `script.create`
// (11-AgentControl.md section 11.4.9) -- and a game author who right-clicks in the
// browser and an agent that calls the command must be handed the same file. A
// skeleton that differs between them teaches a style the engine does not use.

#pragma once

#include <string>
#include <string_view>

namespace Basalt::Editor
{
	// Section 11.4.9's `Behaviour`: a local table whose only field is an empty
	// `Properties`, the two callbacks of 09-Scripting.md section 9.3.4 in order, and
	// the return.
	[[nodiscard]] std::string BehaviourTemplate(std::string_view className);

	// The class name a file's stem makes: a Lua identifier, because the skeleton names
	// the class after the file and a chunk that does not parse is no use to anybody.
	// Every character outside `[A-Za-z0-9_]` becomes `_`, and a name that would start
	// with a digit gains a leading `_`.
	[[nodiscard]] std::string LuaIdentifierOf(std::string_view stem);

	// Section 11.4.9's `Empty`: `local {C} = {}`, a blank line, `return {C}`.
	[[nodiscard]] std::string EmptyTemplate(std::string_view className);
} // namespace Basalt::Editor
