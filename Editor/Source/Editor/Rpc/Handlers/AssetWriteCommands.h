#pragma once

// The commands of section 11.4.7 of 11-AgentControl.md that change the project's
// asset pipeline: `asset.refresh`, `asset.import` and `asset.reimport`. The read-only
// half is `AssetReadCommands.h`.
//
// All three are file operations, so none is undoable (section 11.4.7 says so for
// `asset.create` and the import commands are not marked U either), and all three are
// edit-only: an import into a running game changes files the runtime is reading.
//
// `asset.import` and `asset.reimport` are jobs (flag J). The job is a `JobManager`
// job whose one step per frame reads the asset's registry entry: the asset manager
// owns the import and has no completion callback, and its state already says what
// section 11.4.7's job result asks for.

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	// Registers `asset.refresh`, `asset.import` and `asset.reimport`. Call once, at
	// start-up, before the server starts.
	void RegisterAssetWriteCommands(CommandRegistry& registry);
} // namespace Basalt::Editor
