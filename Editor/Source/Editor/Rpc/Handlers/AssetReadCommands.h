#pragma once

// The read half of the `asset` namespace, section 11.4.7 of 11-AgentControl.md:
// `asset.list`, `asset.info`, `asset.getData` and `asset.thumbnail`.
//
// None of the four mutates anything, so none carries the Mutating flag and all four
// need only a project (flag P). The commands that do change something -- `asset.import`,
// `asset.refresh`, `asset.reimport`, `asset.create`, `asset.setData`, `asset.move` and
// `asset.delete` -- arrive with the rest of M10.5 and live in their own file, because
// they are file operations and this half is not.

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	// Registers `asset.list`, `asset.info`, `asset.getData` and `asset.thumbnail`.
	// Call once, at start-up, before the server starts.
	void RegisterAssetReadCommands(CommandRegistry& registry);
} // namespace Basalt::Editor
