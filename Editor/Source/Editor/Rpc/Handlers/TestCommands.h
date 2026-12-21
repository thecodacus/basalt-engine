#pragma once

// The `test` RPC commands, section 11.4.19 of 11-AgentControl.md.
//
// A test file is a Lua file in the project's `Tests` directory rather than an asset,
// so nothing here goes through the asset manager: the files are read and written
// directly, and what runs them is the batch of
// `Editor/Source/Editor/Testing/ScriptTestBatch.h`, which is what `--run-tests` runs.
// `test.run` is a job because a batch takes longer than a frame.

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	class EditorLayer;

	// Registers the `test` commands. Call once, at start-up, before the server starts.
	void RegisterTestCommands(CommandRegistry& registry, EditorLayer& layer);
} // namespace Basalt::Editor
