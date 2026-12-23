// 03-CoreSystems.md section 3.6.4's input-action decoder, which both readers of the
// same section share: the editor decodes `<Game>.bsproj`'s `Settings.Input` when a
// project opens, and the runtime decodes the exported manifest's `Input` when a game
// starts (12-Export.md section 12.4). One decoder is why an action a project defines
// means the same thing in the editor's play mode and in the exported game.
//
// The validation is the section's, exactly: the first problem is refused with the
// JSON path and the value that was refused, and nothing is clamped silently.

#pragma once

#include "Basalt/Core/Input.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <string_view>
#include <vector>

namespace Basalt
{
	// Decodes an `Input` section -- an object with an optional `Actions` array -- into
	// the actions `Input::SetActions` takes. `pathPrefix` is what the errors call the
	// section ("Settings.Input" for a project file, "Input" for a manifest). A section
	// with no `Actions` yields no actions and no error, which is what a project that
	// never opened the input editor looks like.
	[[nodiscard]] Result<std::vector<InputAction>> ParseInputActions(const Json::Document& inputSection, std::string_view pathPrefix);
} // namespace Basalt
